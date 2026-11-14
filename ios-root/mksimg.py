#!/usr/bin/env python3
"""mksimg.py IN OUT.simg - raw volume (file or /dev/rdiskN) -> Android sparse image.

Data blocks become RAW chunks; runs of all-zero 4 KiB blocks become FILL chunks
with value 0, so fastboot writes real zeros there (DONT_CARE would leave the old,
encrypted Android bytes inside the HFS+ volume's free space and journal area).
The output covers the whole input size. Format: AOSP libsparse sparse_format.h.
"""
import os, struct, sys, zlib

BLK = 4096
MAGIC, RAW, FILL = 0xED26FF3A, 0xCAC1, 0xCAC2
src, dst = sys.argv[1], sys.argv[2]

def dev_size(f):
    """Size of a macOS disk device: seek(END) returns 0 on /dev/rdiskN."""
    import fcntl
    bs = struct.unpack('<I', fcntl.ioctl(f, 0x40046418, bytes(4)))[0]   # DKIOCGETBLOCKSIZE
    n = struct.unpack('<Q', fcntl.ioctl(f, 0x40086419, bytes(8)))[0]    # DKIOCGETBLOCKCOUNT
    return bs * n


with open(src, 'rb', buffering=0) as f:
    size = f.seek(0, os.SEEK_END)
    if size == 0 and src.startswith('/dev/'):
        size = dev_size(f)
    f.seek(0)
    assert size > 0 and size % BLK == 0, f'bad input size {size}'
    total = size // BLK
    zero = bytes(BLK)
    chunks = 0
    raw_blocks = 0
    with open(dst + '.partial', 'wb') as o:
        o.write(bytes(28))                      # header, rewritten at the end
        run_kind, run = None, []                # 'raw' (list of blocks) or 'zero' (count)
        nz = 0

        def flush():
            global chunks, raw_blocks
            nonlocal_kind = run_kind
            if nonlocal_kind == 'raw' and run:
                data = b''.join(run)
                o.write(struct.pack('<HHII', RAW, 0, len(run), 12 + len(data)))
                o.write(data)
                chunks += 1
                raw_blocks += len(run)
            elif nonlocal_kind == 'zero' and nz:
                o.write(struct.pack('<HHIII', FILL, 0, nz, 16, 0))
                chunks += 1

        done = 0
        while done < total:
            buf = f.read(min(256, total - done) * BLK)  # 1 MiB reads
            if not buf:
                raise SystemExit('short read')
            for i in range(0, len(buf), BLK):
                b = buf[i:i + BLK]
                kind = 'zero' if b == zero else 'raw'
                if kind != run_kind or (kind == 'raw' and len(run) >= 4096):  # raw chunks <= 16 MiB
                    flush()
                    run_kind, run, nz = kind, [], 0
                if kind == 'raw':
                    run.append(b)
                else:
                    nz += 1
            done += len(buf) // BLK
            if done % (1 << 18) == 0:
                print(f'{done * BLK / 2**30:.0f} / {size / 2**30:.0f} GiB, raw {raw_blocks * BLK / 2**30:.2f} GiB', flush=True)
        flush()
        o.seek(0)
        o.write(struct.pack('<IHHHHIIII', MAGIC, 1, 0, 28, 12, BLK, total, chunks, 0))
    os.replace(dst + '.partial', dst)
print(f'OK {dst}: {total} blocks ({size / 2**30:.2f} GiB), {chunks} chunks, '
      f'{raw_blocks * BLK / 2**30:.2f} GiB raw data, file {os.path.getsize(dst) / 2**30:.2f} GiB')
