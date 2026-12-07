# iOS root for caiman (built on macOS)

Source: Apple iPhone X (iPhone10,3/10,6, d22ap) iOS 16.7.16 20H392 restore image. **Not included here.**
`ipsw_get.py` downloads only the three images it needs from Apple's CDN (HTTP ranges, CRC-checked):
OS `087-86698-044.dmg`, Cryptex1,SystemOS `087-86593-047.dmg`, Cryptex1,AppOS `087-86715-047.dmg` (BuildManifest d22ap Erase).

Build on Linux / WSL2 (2026-12-07, no Mac needed): `build-ios-root-linux.sh` does the same with
apfs-fuse + hfsprogs + an hfsplus kernel module (WSL2 has none: build `fs/hfsplus` from
microsoft/WSL2-Linux-Kernel at the running tag with `/proc/config.gz`, `CONFIG_HFSPLUS_FS=m`, insmod).
Result 2026-12-07: 321,306 files, 48/48 wallpapers to PNG, fsck clean after the name repair the
script now does. Volume is not journaled (Linux hfsplus can't write journaled volumes). Then
`mksimg.py IMG OUT.simg`.

    sudo HFSPLUS_KO=~/wslk/fs/hfsplus/hfsplus.ko bash build-ios-root-linux.sh FW_DIR ios-root-20H392.img 20G

Build (macOS, built-in tools only; root just keeps file owners inside the image):

    sudo bash build-ios-root-macos.sh FW_DIR out/ios-root-20H392.sparseimage 16g

Output: a bare case-sensitive journaled HFS+ volume (`-layout NONE`, HFSX signature at byte 1024), for the start of
`userdata`. tegu bring-up tweaks applied (`tegu-root-tweaks.py`, MIT, ios-sweet lineage).

Built 2026-11-13: 321,301 files, 11 GiB used of 16 GiB, fsck_hfs clean. launchd: 7 _PanicOnCrash renamed,
2 CommCenter jobs removed. mobileactivationd data ark skipped (no container in the image, as in tegu).
`cryptex_links.py` (in-image path resolution) finds 0 cryptex files unreachable from the root.
Note: /bin/bash on macOS is 3.2, so the script guards empty-array expansions under set -u.
Not yet flashed or booted.
