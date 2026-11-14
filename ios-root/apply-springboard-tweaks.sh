#!/bin/bash
# Apply caiman-springboard-tweaks.py to an existing iOS root sparseimage, in place.
#   sudo bash apply-springboard-tweaks.sh IMAGE.sparseimage
# Root only to keep owners inside the image. Touches nothing outside the image.
set -euo pipefail
[[ $EUID -eq 0 ]] || { echo "run with sudo" >&2; exit 2; }
img=$1
here=$(cd "$(dirname "$0")" && pwd)
mnt=$(mktemp -d /tmp/caiman-tweak.XXXXXX)
hdiutil attach -nobrowse -noverify -noautofsck -owners on -mountpoint "$mnt" "$img" >/dev/null
trap 'hdiutil detach -force "$mnt" >/dev/null 2>&1 || true; rmdir "$mnt" 2>/dev/null || true' EXIT
mdutil -i off "$mnt" >/dev/null 2>&1 || true
/usr/bin/python3 -I "$here/caiman-springboard-tweaks.py" "$mnt"
rm -rf "$mnt/.fseventsd" "$mnt/.Spotlight-V100" "$mnt/.Trashes" "$mnt/.TemporaryItems" 2>/dev/null || true
sync
hdiutil detach "$mnt" >/dev/null
trap - EXIT
rmdir "$mnt" 2>/dev/null || true
dev=$(hdiutil attach -nomount -noverify "$img" | awk 'NR==1{print $1}')
fsck_hfs -fn "$dev" | tail -1
hdiutil detach "$dev" >/dev/null
echo "DONE: tweaks applied to $img"
