#!/usr/bin/env python3
"""Read-only verification of a quiescent Client root and its mapped Server root.

Run on Windows for exact creation and last-write times. Every directory,
including the root, participates. No paths are silently filtered or followed.
Exit 0 for a match, 1 for a mismatch and 2 for an incomplete comparison.
"""
import argparse
import hashlib
import os
from pathlib import Path
import stat
import sys


def reject_link(path, info):
    if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
        raise ValueError(f"refuse link or junction {path}")


def stamp(info, mtime_only):
    if mtime_only:
        return (info.st_mtime_ns,)
    # Windows Python <3.12 exposes the FILETIME creation value as st_ctime_ns.
    return getattr(info, "st_birthtime_ns", info.st_ctime_ns), info.st_mtime_ns


def signature(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


def digest(path, original):
    hashed = hashlib.sha256()
    with path.open("rb") as stream:
        if signature(os.fstat(stream.fileno())) != signature(original):
            raise ValueError(f"file changed before reading {path}")
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            hashed.update(chunk)
        if signature(os.fstat(stream.fileno())) != signature(original):
            raise ValueError(f"file changed during reading {path}")
    if signature(path.lstat()) != signature(original):
        raise ValueError(f"file replaced while reading {path}")
    return hashed.digest()


def entries(path):
    info = path.lstat()
    reject_link(path, info)
    if not stat.S_ISDIR(info.st_mode):
        raise ValueError(f"expected directory {path}")
    children = {}
    with os.scandir(path) as scan:
        for item in scan:
            child = item.stat(follow_symlinks=False)
            reject_link(item.path, child)
            if not (stat.S_ISDIR(child.st_mode) or stat.S_ISREG(child.st_mode)):
                raise ValueError(f"unsupported entry {item.path}")
            children[item.name] = child
    return info, children


def compare(args):
    errors = directories = files = extras = 0
    pending = [Path(".")]
    fields = ("modified",) if args.mtime_only else ("created", "modified")

    def check_times(path, a, b):
        nonlocal errors
        for name, src, dst in zip(fields, stamp(a, args.mtime_only), stamp(b, args.mtime_only)):
            if src != dst:
                print(f"DIFF {name} {path} client_ns={src} server_ns={dst}")
                errors += 1

    while pending:
        rel = pending.pop()
        left, right = args.client / rel, args.server / rel
        a, src = entries(left)
        b, dst = entries(right)
        check_times(rel, a, b)
        directories += 1
        for name in sorted(dst.keys() - src.keys()):
            print("EXTRA", rel / name)
            extras += 1
            errors += int(not args.allow_extra)
        for name, original in src.items():
            target = dst.get(name)
            if target is None:
                print("MISSING", rel / name)
                errors += 1
            elif stat.S_IFMT(original.st_mode) != stat.S_IFMT(target.st_mode):
                print("TYPE", rel / name)
                errors += 1
            elif stat.S_ISDIR(original.st_mode):
                pending.append(rel / name)
            else:
                check_times(rel / name, original, target)
                files += 1
                if (original.st_size != target.st_size or
                        digest(left / name, original) != digest(right / name, target)):
                    print("CONTENT", rel / name)
                    errors += 1
        if signature(left.lstat()) != signature(a) or signature(right.lstat()) != signature(b):
            raise ValueError(f"directory changed during comparison {rel}")
    print(f"directories={directories} files={files} extra={extras} differences={errors}")
    return int(errors != 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client", type=Path)
    parser.add_argument("server", type=Path)
    parser.add_argument("--allow-extra", action="store_true",
                        help="Report server-only entries without failing (e.g. archived generations).")
    parser.add_argument("--mtime-only", action="store_true", help="Skip creation time checks.")
    opts = parser.parse_args()
    if os.name != "nt" and not opts.mtime_only:
        parser.error("Windows is required for FILETIME creation. Use --mtime-only for a partial check.")
    try:
        if os.path.samefile(opts.client, opts.server):
            raise ValueError("the two paths refer to the same directory")
        sys.exit(compare(opts))
    except (OSError, ValueError) as exc:
        print(f"INCOMPLETE {exc}", file=sys.stderr)
        sys.exit(2)
