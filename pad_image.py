#!/usr/bin/env python3
"""Pad a raw shim Image to the ELF's _end so .bss and the stack exist as zeroed
bytes (portable replacement for the GNU awk/stat/truncate step).
usage: pad_image.py NM ELF IMAGE"""
import subprocess, sys

nm, elf, img = sys.argv[1:4]
out = subprocess.check_output([nm, elf]).decode()
end = [int(l.split()[0], 16) for l in out.splitlines() if l.split()[-1] == "_end"][0]
with open(img, "r+b") as f:
    f.truncate(end)
print(f"OK -> {img} (image_size {end})")
