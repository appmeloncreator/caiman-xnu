#!/usr/bin/env python3
"""ipsw_get.py - fetch single members of a remote IPSW (zip) with HTTP range
requests, so only the needed disk images are downloaded from Apple's CDN.

  ipsw_get.py URL --list
  ipsw_get.py URL MEMBER OUTFILE

Resumable: an existing partial OUTFILE of a stored member is continued.
Deflated members are streamed through zlib. Verifies the CRC-32 at the end.
"""
import os, struct, sys, urllib.request, zlib

def http(url, start, end=None):
    rng = f"bytes={start}-" if end is None else f"bytes={start}-{end}"
    return urllib.request.urlopen(urllib.request.Request(url, headers={"Range": rng}), timeout=60)

def members(url):
    size = int(urllib.request.urlopen(urllib.request.Request(url, method="HEAD")).headers["Content-Length"])
    tail = http(url, size - 65536, size - 1).read()
    cd_size, cd_off = struct.unpack_from("<II", tail, tail.rfind(b"PK\x05\x06") + 12)
    j = tail.rfind(b"PK\x06\x06")
    if j >= 0:
        cd_size, cd_off = struct.unpack_from("<QQ", tail, j + 40)
    cd = http(url, cd_off, cd_off + cd_size - 1).read()
    out, p = {}, 0
    while cd[p:p + 4] == b"PK\x01\x02":
        method, = struct.unpack_from("<H", cd, p + 10)
        crc, csz, usz = struct.unpack_from("<III", cd, p + 16)
        nl, xl, cl = struct.unpack_from("<HHH", cd, p + 28)
        lho, = struct.unpack_from("<I", cd, p + 42)
        name = cd[p + 46:p + 46 + nl].decode()
        extra = cd[p + 46 + nl:p + 46 + nl + xl]
        q = 0
        while q + 4 <= len(extra):
            hid, hl = struct.unpack_from("<HH", extra, q)
            if hid == 1:
                r = q + 4
                if usz == 0xFFFFFFFF: usz, = struct.unpack_from("<Q", extra, r); r += 8
                if csz == 0xFFFFFFFF: csz, = struct.unpack_from("<Q", extra, r); r += 8
                if lho == 0xFFFFFFFF: lho, = struct.unpack_from("<Q", extra, r); r += 8
            q += 4 + hl
        out[name] = dict(method=method, crc=crc, csz=csz, usz=usz, lho=lho)
        p += 46 + nl + xl + cl
    return out

def fetch(url, m, outfile):
    lh = http(url, m["lho"], m["lho"] + 29).read()
    nl, xl = struct.unpack_from("<HH", lh, 26)
    data_off = m["lho"] + 30 + nl + xl
    have = os.path.getsize(outfile) if os.path.exists(outfile) else 0
    if m["method"] == 0 and 0 < have < m["usz"]:
        print(f"resuming at {have}", flush=True)
    else:
        have = 0
    crc = 0
    if have:
        with open(outfile, "rb") as f:
            while (b := f.read(1 << 20)):
                crc = zlib.crc32(b, crc)
    dec = zlib.decompressobj(-15) if m["method"] == 8 else None
    done, step = have, 1 << 20
    with open(outfile, "ab" if have else "wb") as f, http(url, data_off + have, data_off + m["csz"] - 1) as r:
        while (b := r.read(step)):
            if dec:
                b = dec.decompress(b)
            f.write(b)
            crc = zlib.crc32(b, crc)
            done += len(b)
            if done % (256 << 20) < len(b):
                print(f"{done / 1e9:.2f} / {m['usz'] / 1e9:.2f} GB", flush=True)
        if dec:
            b = dec.flush(); f.write(b); crc = zlib.crc32(b, crc)
    ok = (crc & 0xFFFFFFFF) == m["crc"] and os.path.getsize(outfile) == m["usz"]
    print(("OK" if ok else "CRC/SIZE MISMATCH"), outfile, flush=True)
    return ok

if __name__ == "__main__":
    url = sys.argv[1]
    ms = members(url)
    if sys.argv[2] == "--list":
        for n, m in sorted(ms.items(), key=lambda kv: -kv[1]["usz"]):
            print(m["usz"], m["method"], n)
    else:
        sys.exit(0 if fetch(url, ms[sys.argv[2]], sys.argv[3]) else 1)
