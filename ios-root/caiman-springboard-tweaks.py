#!/usr/bin/env python3
"""caiman-springboard-tweaks.py MOUNTED_ROOT  (run as root)

SpringBoard fixes from PixOS (pixelios-userland tools/sweet-root-tweaks.py,
which reaches the home screen on the Tensor G1 Pixel 6a), on top of
tegu-root-tweaks.py. On caiman, SpringBoard crash-looped on the Apple logo:

  vibrancy      com.apple.springboard BSUIVibrancyEffectViewDisabled (needs a GPU)
  wallpapers    HEIC layers -> PNG twins, main.caml points at the PNGs (the CPU
                renderer reads PNG); converted with macOS sips
  feature flag  ExtensionKit enforce_xpc_cache_code_signing off (extension
                loading fails without a signing-capable xpc cache)
  stock apps    /private/var/staged_system_apps -> /Applications
  device name   "Pixel 9 Pro" in SystemConfiguration preferences

Not taken over: PixOS's /private/var/datamigrator/migrate sentinel (ios-sweet's
notes say the sentinel *forces* migration; caiman keeps tegu's LastSystemVersion).
Idempotent.
"""
import glob, os, plistlib, shutil, subprocess, sys

MOBILE = 501


def load(p):
    with open(p, 'rb') as f:
        return plistlib.load(f)


def save(p, data, uid, gid, mode, fmt=plistlib.FMT_BINARY):
    with open(p, 'wb') as f:
        plistlib.dump(data, f, fmt=fmt)
    os.chown(p, uid, gid)
    os.chmod(p, mode)


def vibrancy(R):
    p = os.path.join(R, 'private/var/mobile/Library/Preferences/com.apple.springboard.plist')
    d = load(p) if os.path.exists(p) else {}
    d['BSUIVibrancyEffectViewDisabled'] = True
    save(p, d, MOBILE, MOBILE, 0o600)
    print('springboard: BSUIVibrancyEffectViewDisabled')


def feature_flags(R):
    d = os.path.join(R, 'private/var/preferences/FeatureFlags/Domain')
    os.makedirs(d, exist_ok=True)
    save(os.path.join(d, 'ExtensionKit.plist'),
         {'enforce_xpc_cache_code_signing': {'Enabled': False}}, 0, 0, 0o644, plistlib.FMT_XML)
    print('feature flag: ExtensionKit enforce_xpc_cache_code_signing off')


def stock_apps(R):
    staged = os.path.join(R, 'private/var/staged_system_apps')
    apps = os.path.join(R, 'Applications')
    if not os.path.isdir(staged):
        print('no staged_system_apps, skipped')
        return
    os.makedirs(apps, exist_ok=True)
    moved = 0
    for name in sorted(os.listdir(staged)):
        dst = os.path.join(apps, name)
        if not os.path.exists(dst):
            shutil.move(os.path.join(staged, name), dst)
            moved += 1
    print('stock apps moved:', moved)


def wallpapers(R):
    top = os.path.join(R, 'Library/Wallpaper/Collections')
    if not os.path.isdir(top):
        print('no wallpaper collections')
        return
    heic = conv = caml = 0
    for dp, _, files in os.walk(top):
        for name in files:
            p = os.path.join(dp, name)
            if name.lower().endswith('.heic'):
                heic += 1
                png = p[:-5] + '.png'
                if not os.path.exists(png):
                    # macOS: sips. Linux: heif-convert (libheif-examples).
                    cmd = (['/usr/bin/sips', '-s', 'format', 'png', p, '--out', png]
                           if os.path.exists('/usr/bin/sips') else ['heif-convert', p, png])
                    r = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    if r.returncode == 0 and os.path.exists(png):
                        st = os.stat(p)
                        os.chown(png, st.st_uid, st.st_gid)
                        os.chmod(png, st.st_mode & 0o7777)
                        conv += 1
            elif name == 'main.caml':
                txt = open(p, 'rb').read().decode('utf-8', 'surrogateescape')
                if '.HEIC"' in txt or '.heic"' in txt:
                    st = os.stat(p)
                    txt = txt.replace('.HEIC"', '.png"').replace('.heic"', '.png"')
                    with open(p, 'wb') as f:
                        f.write(txt.encode('utf-8', 'surrogateescape'))
                    os.chown(p, st.st_uid, st.st_gid)
                    os.chmod(p, st.st_mode & 0o7777)
                    caml += 1
    print(f'wallpapers: {heic} HEIC, {conv} converted to PNG, {caml} main.caml updated')


def device_name(R):
    d = os.path.join(R, 'private/var/preferences/SystemConfiguration')
    os.makedirs(d, exist_ok=True)
    p = os.path.join(d, 'preferences.plist')
    pl = load(p) if os.path.exists(p) else {}
    s = pl.setdefault('System', {}).setdefault('System', {})
    s['ComputerName'] = 'Pixel 9 Pro'
    s['ComputerNameEncoding'] = 0x8000000
    s['HostName'] = 'Pixel-9-Pro'
    save(p, pl, 0, 0, 0o644)
    print('device name: Pixel 9 Pro')


def main():
    if len(sys.argv) != 2 or not os.path.isdir(os.path.join(sys.argv[1], 'System/Library/xpc')):
        sys.exit(__doc__)
    if os.geteuid() != 0:
        sys.exit('run as root (keeps owners inside the image)')
    R = sys.argv[1]
    vibrancy(R)
    feature_flags(R)
    stock_apps(R)
    wallpapers(R)
    device_name(R)


if __name__ == '__main__':
    main()
