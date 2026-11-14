#!/bin/bash
# Build the caiman iOS root on macOS: one case-sensitive journaled HFS+ volume
# holding the iOS 16.7.16 (iPhone X, 20H392) OS root plus its two cryptexes,
# with the tegu bring-up tweaks. macOS port of ios-sweet / ios-tegu
# tools/mkiosroot.sh (MIT, see LICENSE-ios-sweet.txt): macOS mounts Apple's
# APFS images natively, so no apfs-fuse / Linux hfsplus is needed.
#
#   sudo bash build-ios-root-macos.sh FW_DIR OUT.sparseimage [SIZE]   (SIZE default 16g)
#
# FW_DIR holds the three images from the IPSW (ipsw_get.py, BuildManifest d22ap):
#   087-86698-044.dmg  OS                (UDIF)
#   087-86593-047.dmg  Cryptex1,SystemOS (raw APFS)
#   087-86715-047.dmg  Cryptex1,AppOS    (raw APFS)
# Runs as root only to keep owners/modes (rsync --numeric-ids) and to write the
# root-owned tweaks. Everything it writes is inside OUT and its own temp dir.
set -euo pipefail

[[ $EUID -eq 0 ]] || { echo "run with sudo (needed to keep file owners inside the image)" >&2; exit 2; }
[[ $# -ge 2 ]] || { sed -n '2,16p' "$0"; exit 2; }
fw=$(cd "$1" && pwd) out=$2 size=${3:-16g}
here=$(cd "$(dirname "$0")" && pwd)
[[ ! -e $out ]] || { echo "refusing to overwrite $out" >&2; exit 1; }
for f in 087-86698-044.dmg 087-86593-047.dmg 087-86715-047.dmg; do
	[[ -f $fw/$f ]] || { echo "missing $fw/$f" >&2; exit 1; }
done

work=$(mktemp -d /tmp/caiman-iosroot.XXXXXX)
mounted=()
cleanup() {
	# macOS /bin/bash is 3.2: with set -u an empty array is "unbound", so guard it
	for m in ${mounted[@]+"${mounted[@]}"}; do hdiutil detach -force "$m" >/dev/null 2>&1 || true; done
	rmdir "$work"/* "$work" 2>/dev/null || true
}
trap cleanup EXIT

attach() {	# attach IMG MOUNTPOINT [extra hdiutil args]
	mkdir -p "$2"
	hdiutil attach -nobrowse -noverify -noautofsck -owners on -mountpoint "$2" "${@:3}" "$1" >/dev/null
	mounted=("$2" ${mounted[@]+"${mounted[@]}"})
}
attach "$fw/087-86698-044.dmg" "$work/os" -readonly
attach "$fw/087-86593-047.dmg" "$work/sysos" -readonly -imagekey diskimage-class=CRawDiskImage
attach "$fw/087-86715-047.dmg" "$work/appos" -readonly -imagekey diskimage-class=CRawDiskImage
for d in os sysos appos; do
	[[ -d $work/$d/System ]] || { echo "unexpected layout in $d (no System/)" >&2; ls "$work/$d" >&2; exit 1; }
done

echo "creating $out ($size, case-sensitive journaled HFS+)"
# -layout NONE: a bare HFSX volume (signature at byte 1024), no partition table,
# because the kernel mounts it straight from the start of userdata.
hdiutil create -size "$size" -type SPARSE -layout NONE -fs "Case-sensitive Journaled HFS+" -volname iOSRoot "$out" >/dev/null
[[ -f $out ]] || out=$out.sparseimage
attach "$out" "$work/root"
mdutil -i off "$work/root" >/dev/null 2>&1 || true
R=$work/root

copy() {
	echo "copying $1 -> /${2#"$R"/}"
	mkdir -p "$2"
	rsync -aH --numeric-ids "$1/" "$2/"
}
copy "$work/os" "$R"
copy "$work/sysos" "$R/private/preboot/Cryptexes/OS"
copy "$work/appos" "$R/private/preboot/Cryptexes/App"

# dyld shared cache where dyld looks at ignition level 1: hard links.
dsc=private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld
mkdir -p "$R/System/Library/Caches/com.apple.dyld"
for f in "$R/$dsc"/*; do
	t="$R/System/Library/Caches/com.apple.dyld/${f##*/}"
	[[ -e $t ]] || ln "$f" "$t"
done

# Hard-link every cryptex file with no counterpart in the OS root to its root path.
links=0
for c in OS App; do
	while IFS= read -r f; do
		f=${f#./}
		if [[ ! -e $R/$f && ! -L $R/$f ]]; then
			mkdir -p "$R/$(dirname "$f")"
			src="$R/private/preboot/Cryptexes/$c/$f"
			if [[ -L $src ]]; then cp -P "$src" "$R/$f"; else ln "$src" "$R/$f"; fi
			links=$((links + 1))
		fi
	done < <(cd "$R/private/preboot/Cryptexes/$c" && find . ! -type d ! -path './System/Library/Caches/com.apple.dyld/*')
done
echo "cryptex files linked into the root: $links"

# logd stores (owner _logd 272, .migrated markers).
db=$R/private/var/db
install -d -o 272 -g 272 -m 0751 "$db/diagnostics"
install -d -o 272 -g 272 -m 0755 "$db/uuidtext" "$db/diagnostics/timesync"
for d in diagnostics uuidtext diagnostics/timesync; do
	install -o 272 -g 272 -m 0644 /dev/null "$db/$d/.migrated"
done

# System keybag for the built-in AppleKeyStore (no passcode).
install -d -m 0700 -o 0 -g 0 "$R/private/var/keybags"
kb=$work/systembag.kb
printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' \
	'<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
	'<plist version="1.0"><dict><key>KeyBagKeys</key><data>U1dFRVQ=</data></dict></plist>' > "$kb"
install -m 0600 -o 0 -g 0 "$kb" "$R/private/var/keybags/systembag.kb"
rm -f "$kb"

# tegu bring-up tweaks (launchd, containers, activation, audio, Setup skipped).
/usr/bin/python3 -I "$here/tegu-root-tweaks.py" "$R"

# macOS volume litter that iOS should not see.
rm -rf "$R/.fseventsd" "$R/.Spotlight-V100" "$R/.Trashes" "$R/.TemporaryItems" 2>/dev/null || true

df -h "$R" | tail -1
echo "files: $(find "$R" -xdev | wc -l | tr -d ' ')"
for k in System/Library/xpc/launchd.plist System/Library/Caches/com.apple.dyld private/var/keybags/systembag.kb sbin/launchd; do
	[[ -e $R/$k ]] && echo "ok   /$k" || { echo "MISSING /$k" >&2; exit 1; }
done
sync
hdiutil detach "$R" >/dev/null
mounted=("${mounted[@]:1}")
echo "verifying the volume (fsck_hfs)"
dev=$(hdiutil attach -nomount -noverify "$out" | awk 'NR==1{print $1}')
fsck_hfs -fn "$dev" || { hdiutil detach "$dev" >/dev/null; echo "fsck reported problems" >&2; exit 1; }
hdiutil detach "$dev" >/dev/null
echo "DONE: $out"
