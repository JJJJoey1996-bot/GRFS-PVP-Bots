#!/usr/bin/env python3
"""Lightweight RE query CLI over GRFS-PC-Patch-GitHub/re/out/{aiclass,dx11,dx9}."""
import argparse
import array
import bisect
import pathlib
import re
import struct
import sys

HERE = pathlib.Path(__file__).resolve().parent
UPSTREAM_RE = HERE.parent.parent / "GRFS-PC-Patch-GitHub" / "re" / "out"


def load_strings(mod_dir: pathlib.Path) -> dict[int, str]:
    strs: dict[int, str] = {}
    p = mod_dir / "strings.tsv"
    if not p.exists():
        return strs
    for line in p.read_text(encoding="utf-8", errors="ignore").splitlines()[1:]:
        parts = line.split("\t", 3)
        if len(parts) == 4:
            try:
                strs[int(parts[0], 16)] = parts[3]
            except ValueError:
                pass
    return strs


def cmd_str(mod_dir: pathlib.Path, pattern: str, limit: int) -> None:
    rx = re.compile(pattern, re.IGNORECASE)
    p = mod_dir / "strings.tsv"
    count = 0
    with p.open(encoding="utf-8", errors="ignore") as f:
        for line in f:
            if rx.search(line):
                print(line.rstrip())
                count += 1
                if count >= limit:
                    break


def cmd_dis(mod_dir: pathlib.Path, va_hex: str, n_insns: int, before: int) -> None:
    va = int(va_hex, 16)
    idx_bytes = (mod_dir / "dis.idx").read_bytes()
    total = struct.unpack_from("<I", idx_bytes, 0)[0]
    vas = array.array("I")
    vas.frombytes(idx_bytes[4:4 + 4 * total])
    offs = array.array("I")
    offs.frombytes(idx_bytes[4 + 4 * total:4 + 8 * total])

    strs = load_strings(mod_dir)
    i = bisect.bisect_left(vas, va)
    lo = max(0, i - before)
    hi = min(total, i + n_insns)

    with (mod_dir / "dis.txt").open("rb") as f:
        f.seek(offs[lo])
        for _ in range(lo, hi):
            line = f.readline().decode("utf-8", errors="ignore").rstrip()
            note = ""
            for tok in line.replace(",", " ").replace("[", " ").replace("]", " ").split():
                if tok.startswith("0x"):
                    try:
                        v = int(tok, 16)
                        if v in strs:
                            note += f' ; "{strs[v][:65]}"'
                    except ValueError:
                        pass
            print(line + note)


def cmd_xref(mod_dir: pathlib.Path, va_hex: str, limit: int) -> None:
    va = int(va_hex, 16)
    pat = re.compile(rf"\b0x0*{va:x}\b", re.IGNORECASE)
    count = 0
    with (mod_dir / "dis.txt").open(encoding="utf-8", errors="ignore") as f:
        for line in f:
            if pat.search(line):
                print(line.rstrip())
                count += 1
                if count >= limit:
                    break


def cmd_rtti(mod_dir: pathlib.Path, pattern: str, limit: int) -> None:
    p = mod_dir / "rtti.tsv"
    if not p.exists():
        print(f"No rtti.tsv in {mod_dir}", file=sys.stderr)
        sys.exit(1)
    rx = re.compile(pattern, re.IGNORECASE)
    count = 0
    with p.open(encoding="utf-8", errors="ignore") as f:
        for line in f:
            if rx.search(line):
                print(line.rstrip())
                count += 1
                if count >= limit:
                    break


def main() -> None:
    ap = argparse.ArgumentParser(description="Query GRFS disassembly/strings/RTTI dumps.")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_str = sub.add_parser("str")
    p_str.add_argument("mod", choices=["aiclass", "dx11", "dx9"])
    p_str.add_argument("pattern")
    p_str.add_argument("-n", "--limit", type=int, default=50)

    p_dis = sub.add_parser("dis")
    p_dis.add_argument("mod", choices=["aiclass", "dx11", "dx9"])
    p_dis.add_argument("va")
    p_dis.add_argument("-n", "--count", type=int, default=40)
    p_dis.add_argument("-b", "--before", type=int, default=0)

    p_xref = sub.add_parser("xref")
    p_xref.add_argument("mod", choices=["aiclass", "dx11", "dx9"])
    p_xref.add_argument("va")
    p_xref.add_argument("-n", "--limit", type=int, default=40)

    p_rtti = sub.add_parser("rtti")
    p_rtti.add_argument("mod", choices=["dx11", "dx9"])
    p_rtti.add_argument("pattern")
    p_rtti.add_argument("-n", "--limit", type=int, default=50)

    args = ap.parse_args()
    mod_dir = UPSTREAM_RE / args.mod
    if not mod_dir.exists():
        print(f"RE dump directory not found: {mod_dir}", file=sys.stderr)
        sys.exit(1)

    if args.cmd == "str":
        cmd_str(mod_dir, args.pattern, args.limit)
    elif args.cmd == "dis":
        cmd_dis(mod_dir, args.va, args.count, args.before)
    elif args.cmd == "xref":
        cmd_xref(mod_dir, args.va, args.limit)
    elif args.cmd == "rtti":
        cmd_rtti(mod_dir, args.pattern, args.limit)


if __name__ == "__main__":
    main()
