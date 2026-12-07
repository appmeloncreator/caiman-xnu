#!/bin/bash
# Build the caiman iOS root on Linux (tested under WSL2): the same volume as
# build-ios-root-macos.sh, a bare case-sensitive HFS+ (HFSX) volume holding the
# iOS 16.7.16 (iPhone X, 20H392) OS root plus its two cryptexes, with the tegu
# bring-up and SpringBoard tweaks. Apple's images stay on this machine.
#
#   sudo bash build-ios-root-linux.sh FW_DIR OUT.img [SIZE]   (SIZE default 20G)
#
# Needs: apfs-fuse (reads the UDIF OS image and the raw cryptexes), hfsprogs
# (mkfs.hfsplus, fsck.hfsplus), rsync, python3, heif-convert (libheif-examples
# AND libheif-plugin-libde265: without the HEVC plugin no wallpaper converts),
# and a kernel with hfsplus (WSL2 has none: build it as a module from
# microsoft/WSL2-Linux-Kernel at the running tag and insmod it, or pass
# HFSPLUS_KO=path/hfsplus.ko).
# Differences from the macOS build: no journal (Linux hfsplus writes only
# non-journaled volumes; xnu mounts either), and files decompressed by
# apfs-fuse are stored uncompressed.
set -euo pipefail

[[ $EUID -eq 0 ]] || { echo "run as root (needed to keep file owners inside the image)" >&2; exit 2; }
[[ $# -ge 2 ]] || { sed -n '2,17p' "$0"; exit 2; }
fw=$(cd "$1" && pwd) out=$2 size=${3:-20G}
here=$(cd "$(dirname "$0")" && pwd)
[[ ! -e $out ]] || { echo "refusing to overwrite $out" >&2; exit 1; }
for f in 087-86698-044.dmg 087-86593-047.dmg 087-86715-047.dmg; do
	[[ -f $fw/$f ]] || { echo "missing $fw/$f" >&2; exit 1; }
done
if ! grep -qw hfsplus /proc/filesystems; then
	modprobe hfsplus 2>/dev/null || insmod "${HFSPLUS_KO:?no hfsplus in this kernel: set HFSPLUS_KO}"
fi

work=$(mktemp -d /tmp/caiman-iosroot.XXXXXX)
mounted=()
cleanup() {
	for m in "${mounted[@]}"; do umount "$m" 2>/dev/null || fusermount -u "$m" 2>/dev/null || true; done
	rmdir "$work"/* "$work" 2>/dev/null || true
}
trap cleanup EXIT

apfs() {	# apfs IMG MOUNTPOINT: the System content (apfs-fuse puts it under root/)
	mkdir -p "$2.fuse"
	apfs-fuse -o allow_other "$1" "$2.fuse"
	mounted=("$2.fuse" "${mounted[@]}")
	ln -s "$2.fuse/root" "$2"
}
apfs "$fw/087-86698-044.dmg" "$work/os"
apfs "$fw/087-86593-047.dmg" "$work/sysos"
apfs "$fw/087-86715-047.dmg" "$work/appos"
heif-convert --list-decoders 2>/dev/null | grep -qi hevc ||
	{ echo "heif-convert has no HEVC decoder (install libheif-plugin-libde265)" >&2; exit 1; }
for d in os sysos appos; do
	[[ -d $work/$d/System ]] || { echo "unexpected layout in $d (no System/)" >&2; ls "$work/$d" >&2; exit 1; }
done

echo "creating $out ($size, case-sensitive HFS+)"
truncate -s "$size" "$out"
mkfs.hfsplus -s -v iOSRoot "$out" >/dev/null
mkdir -p "$work/root"
mount -t hfsplus -o loop "$out" "$work/root"
mounted=("$work/root" "${mounted[@]}")
R=$work/root

copy() {
	echo "copying $1 -> /${2#"$R"/}"
	mkdir -p "$2"
	rsync -aH --numeric-ids "$1/" "$2/"
}
copy "$work/os" "$R"
copy "$work/sysos" "$R/private/preboot/Cryptexes/OS"
copy "$work/appos" "$R/private/preboot/Cryptexes/App"

dsc=private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld
mkdir -p "$R/System/Library/Caches/com.apple.dyld"
for f in "$R/$dsc"/*; do
	t="$R/System/Library/Caches/com.apple.dyld/${f##*/}"
	[[ -e $t ]] || ln "$f" "$t"
done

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

db=$R/private/var/db
install -d -o 272 -g 272 -m 0751 "$db/diagnostics"
install -d -o 272 -g 272 -m 0755 "$db/uuidtext" "$db/diagnostics/timesync"
for d in diagnostics uuidtext diagnostics/timesync; do
	install -o 272 -g 272 -m 0644 /dev/null "$db/$d/.migrated"
done

install -d -m 0700 -o 0 -g 0 "$R/private/var/keybags"
kb=$work/systembag.kb
printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' \
	'<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
	'<plist version="1.0"><dict><key>KeyBagKeys</key><data>U1dFRVQ=</data></dict></plist>' > "$kb"
install -m 0600 -o 0 -g 0 "$kb" "$R/private/var/keybags/systembag.kb"
rm -f "$kb"

python3 -I "$here/tegu-root-tweaks.py" "$R"
python3 -I "$here/caiman-springboard-tweaks.py" "$R"

df -h "$R" | tail -1
echo "files: $(find "$R" -xdev | wc -l)"
for k in System/Library/xpc/launchd.plist System/Library/Caches/com.apple.dyld private/var/keybags/systembag.kb sbin/launchd; do
	[[ -e $R/$k ]] && echo "ok   /$k" || { echo "MISSING /$k" >&2; exit 1; }
done
sync
umount "$R"
mounted=("${mounted[@]:1}")
# Linux hfsplus does not decompose some names the way macOS does (2026-12-07:
# 32 WorkflowKit ar.lproj shortcuts with hamza letters, U+0623/0625/0622).
# fsck_hfs rewrites them to Apple's decomposed form; contents are untouched.
echo "normalizing names (fsck.hfsplus -fy)"
fsck.hfsplus -fy "$out" >/dev/null 2>&1 || true
echo "verifying the volume (fsck.hfsplus)"
fsck.hfsplus -fn "$out" || { echo "fsck reported problems" >&2; exit 1; }
echo "DONE: $out"
