#!/usr/bin/env python3
"""cryptex_links.py ROOT [--apply]

List (or, with --apply, create) the cryptex files that have no counterpart in
the iOS root, resolving every path INSIDE the image: absolute symlinks are
taken relative to ROOT, never to the host. The shell loop in the build script
used `test -e`, which follows the root's absolute symlinks (e.g. into
/System/Cryptexes/OS) on the HOST, where macOS has its own /System/Cryptexes,
so it skipped files (PixOS ios-root-plan.py documents the same trap on Linux).
Regular files are hard-linked, symlinks copied.
"""
import os, sys

ROOT = os.path.abspath(sys.argv[1])
APPLY = '--apply' in sys.argv


def resolve(rel, depth=0):
    """Resolve rel (path inside the image) following symlinks within ROOT.
    Returns the final in-image path, or None if a component is missing."""
    if depth > 40:
        return None
    parts = [p for p in rel.split('/') if p and p != '.']
    cur = ''
    for i, p in enumerate(parts):
        if p == '..':
            cur = os.path.dirname(cur)
            continue
        nxt = f'{cur}/{p}' if cur else p
        host = os.path.join(ROOT, nxt)
        if os.path.islink(host):
            tgt = os.readlink(host)
            base = '' if tgt.startswith('/') else cur
            rest = '/'.join(parts[i + 1:])
            joined = (f'{base}/{tgt}' if base else tgt).lstrip('/')
            return resolve(f'{joined}/{rest}' if rest else joined, depth + 1)
        if not os.path.lexists(host):
            return None
        cur = nxt
    return cur


def exists_in_image(rel):
    host = os.path.join(ROOT, rel)
    if os.path.islink(host):          # a symlink entry itself counts as present
        return True
    return resolve(rel) is not None


todo = []
for c in ('OS', 'App'):
    base = os.path.join(ROOT, 'private/preboot/Cryptexes', c)
    for d, dirs, files in os.walk(base):
        for n in files + [x for x in dirs if os.path.islink(os.path.join(d, x))]:
            src = os.path.join(d, n)
            rel = os.path.relpath(src, base)
            if rel.startswith('System/Library/Caches/com.apple.dyld/'):
                continue
            if not exists_in_image(rel):
                todo.append((c, rel, src))
print(f'missing in root (in-image resolution): {len(todo)}')
for c, rel, _ in todo[:15]:
    print(f'  {c}: /{rel}')
if APPLY:
    for c, rel, src in todo:
        dst_rel = resolve(os.path.dirname(rel)) if os.path.dirname(rel) else ''
        if dst_rel is None:               # parent dir missing in root: create it
            os.makedirs(os.path.join(ROOT, os.path.dirname(rel)), exist_ok=True)
            dst_rel = os.path.dirname(rel)
        dst = os.path.join(ROOT, dst_rel, os.path.basename(rel))
        if os.path.islink(src):
            os.symlink(os.readlink(src), dst)
            st = os.lstat(src)
            os.lchown(dst, st.st_uid, st.st_gid)
        else:
            os.link(src, dst)
    print(f'applied: {len(todo)}')
