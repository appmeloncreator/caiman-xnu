#!/usr/bin/env python3
"""mkavbvariants.py: build caiman "does ABL run our code?" images without a
stock boot.img (we have no root to dump one).

Gate 0 run 1 (2026-11-13): plain v4 image with no AVB footer -> fastboot said
"Booting OKAY" but the phone stayed in fastboot. komodo saw the same, and its
fix was an AVB footer plus a stock-like Image header (MZ code0, flags 0xa).

  a_fmt_avbnone   MZ/flags header, AVB hash footer, algorithm NONE (unsigned)
  b_fmt_avbkey    same, footer signed with a locally generated RSA-4096 key
  c_orig_avbnone  original shim header (control), unsigned AVB footer

usage: mkavbvariants.py SHIM_IMAGE OUTDIR [--key KEY.pem] [--payload KOMOXNU.bin]
  --payload embeds the XNU payload (mkpayload.py) into the kernel image.
  ABL-accepted format (Gate 0, 2026-11-13): a_fmt_avbnone.
"""
import os, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mk_bootimg as mb  # noqa: E402

AVBTOOL = os.path.join(HERE, "tools", "third_party", "avbtool.py")
PART_SIZE = 0x4000000        # fastboot getvar partition-size:boot_b on caiman
MZ_CODE0 = bytes.fromhex("4d5a40fa")
CMDLINE = "debug=0xc serial=3 cpus=1 keepsyms=1 -enable_kprintf_spam -noprogress wdt=-1"


def b_to(frm, to):
    imm = (to - frm) // 4
    return 0x14000000 | (imm & 0x3ffffff)


def branch_target(img):
    ins = struct.unpack_from("<I", img, 0)[0]
    assert ins >> 26 == 0b000101, "shim code0 is not a `b`"
    imm = ins & 0x3ffffff
    if imm & (1 << 25):
        imm -= 1 << 26
    return imm * 4


def fix_header(img):
    k = bytearray(img)
    tgt = branch_target(img)
    k[0:4] = MZ_CODE0
    k[4:8] = struct.pack("<I", b_to(4, tgt))
    struct.pack_into("<Q", k, 24, 0xA)
    return bytes(k)


def bootimg(kernel, out):
    tmpk = out + ".kernel"
    open(tmpk, "wb").write(kernel)
    sys.argv = ["mk_bootimg", tmpk, out, "--cmdline", CMDLINE,
                "--os_version", "15.0.0", "--os_patch", "2025-05"]
    mb.main()
    os.remove(tmpk)


def footer(path, key=None):
    cmd = [sys.executable, "-I", AVBTOOL, "add_hash_footer", "--image", path,
           "--partition_name", "boot", "--partition_size", str(PART_SIZE)]
    if key:
        cmd += ["--algorithm", "SHA256_RSA4096", "--key", key]
    subprocess.run(cmd, check=True)


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        sys.exit(__doc__)
    shim = open(a[0], "rb").read()
    outdir = a[1]
    key = a[a.index("--key") + 1] if "--key" in a else None
    assert shim[56:60] == b"ARMd"
    if "--payload" in a:
        # embed the KOMOXNU payload right after the shim (loader.c looks at
        # (_end + 7) & ~7 first), as komodo's mkxnuboot.combine does.
        pay = open(a[a.index("--payload") + 1], "rb").read()
        assert pay[:8] == b"KOMOXNU\0", "payload magic"
        k = bytearray(shim)
        k += b"\0" * (-len(k) & 7)
        k += pay
        k += b"\0" * (-len(k) & 0xffff)
        struct.pack_into("<Q", k, 16, len(k))
        shim = bytes(k)
    os.makedirs(outdir, exist_ok=True)
    fixed = fix_header(shim)
    plan = [("a_fmt_avbnone", fixed, None), ("c_orig_avbnone", shim, None)]
    if key:
        plan.insert(1, ("b_fmt_avbkey", fixed, key))
    for name, kern, k in plan:
        p = os.path.join(outdir, name + ".img")
        bootimg(kern, p)
        footer(p, k)
        print(f"{p}: {os.path.getsize(p)} bytes")


if __name__ == "__main__":
    main()
