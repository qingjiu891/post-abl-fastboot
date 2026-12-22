#!/usr/bin/env python3
"""Precise AArch64 ADRP/ADD xref scanner for PE32+ DXE .efi files.

Decodes instructions directly (not objdump text) so literal pools inside
.text are handled correctly. Read-only: never modifies the input.

Usage:
  python3 scripts/dxe_xref.py <file.efi> <needle> [--context N]
"""

from __future__ import annotations

import argparse
import re
import struct
from pathlib import Path


def pe_sections(blob: bytes) -> list[dict]:
    if blob[:2] != b"MZ":
        return []
    pe_off = struct.unpack_from("<I", blob, 0x3C)[0]
    if blob[pe_off:pe_off + 4] != b"PE\0\0":
        return []
    num = struct.unpack_from("<H", blob, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", blob, pe_off + 20)[0]
    base = pe_off + 24 + opt_size
    out = []
    for i in range(num):
        o = base + i * 40
        name = blob[o:o + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, vma, raw_size, raw_ptr = struct.unpack_from("<IIII", blob, o + 8)
        out.append({"name": name, "vsize": vsize, "vma": vma,
                    "raw_size": raw_size, "raw_ptr": raw_ptr})
    return out


def off_to_vma(off: int, secs: list[dict]) -> int | None:
    for s in secs:
        if s["raw_ptr"] <= off < s["raw_ptr"] + s["raw_size"]:
            return s["vma"] + off - s["raw_ptr"]
    return None


def decode_adrp(insn: int, pc: int) -> int | None:
    if (insn & 0x9F000000) != 0x90000000:  # ADRP
        return None
    immlo = (insn >> 29) & 3
    immhi = (insn >> 5) & 0x7FFFF
    imm = ((immhi << 2) | immlo) << 12
    if imm & (1 << 20):
        imm -= 1 << 21
    return (pc & ~0xFFF) + imm


def decode_adr(insn: int, pc: int) -> int | None:
    if (insn & 0x9F000000) != 0x10000000:  # ADR (not ADRP)
        return None
    immlo = (insn >> 29) & 3
    immhi = (insn >> 5) & 0x7FFFF
    imm = (immhi << 2) | immlo
    if imm & (1 << 20):
        imm -= 1 << 21
    return pc + imm


def decode_add_imm(insn: int) -> tuple[int, int, int] | None:
    if (insn & 0x7F000000) != 0x11000000:  # ADD (immediate)
        return None
    shift = (insn >> 22) & 1
    imm12 = (insn >> 10) & 0xFFF
    rn = (insn >> 5) & 31
    rd = insn & 31
    return rn, rd, imm12 << (12 if shift else 0)


def scan_xrefs(text_sec: bytes, text_vma: int, targets: set[int]) -> list[dict]:
    adrp_val: dict[int, int] = {}
    refs = []
    for off in range(0, len(text_sec) - 3, 4):
        pc = text_vma + off
        insn = struct.unpack_from("<I", text_sec, off)[0]
        page = decode_adrp(insn, pc)
        if page is not None:
            adrp_val[insn & 31] = page
            continue
        direct = decode_adr(insn, pc)
        if direct is not None:
            if direct in targets:
                refs.append({"pc": pc, "reg": insn & 31, "target": direct,
                             "adrp_page": pc, "off": off})
            continue
        add = decode_add_imm(insn)
        if add:
            rn, rd, imm = add
            if rn in adrp_val:
                addr = adrp_val[rn] + imm
                if addr in targets:
                    refs.append({"pc": pc, "reg": rd, "target": addr,
                                 "adrp_page": adrp_val[rn], "off": off})
    return refs


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("efi")
    ap.add_argument("needle")
    ap.add_argument("--context", type=int, default=8)
    args = ap.parse_args()

    path = Path(args.efi)
    blob = path.read_bytes()
    secs = pe_sections(blob)
    print("PE sections: " + ", ".join(
        f"{s['name']}@0x{s['vma']:X}(raw 0x{s['raw_ptr']:X})" for s in secs))
    needle = args.needle.encode()
    hits = [m.start() for m in re.finditer(re.escape(needle), blob)]
    targets = {v for off in hits if (v := off_to_vma(off, secs)) is not None}
    print(f"Needle {args.needle!r}: {len(hits)} file hits, {len(targets)} unique VMAs")
    for t in sorted(targets):
        print(f"  VMA 0x{t:X}")

    text = next((s for s in secs if s["name"] == ".text"), None)
    if not text:
        return 0
    body = blob[text["raw_ptr"]:text["raw_ptr"] + text["raw_size"]]
    refs = scan_xrefs(body, text["vma"], targets)
    print(f"ADRP+ADD xrefs: {len(refs)}")
    for r in refs:
        print(f"  xref @0x{r['pc']:X} -> 0x{r['target']:X} (page 0x{r['adrp_page']:X})")
        start = max(0, r["off"] - args.context * 4)
        for o in range(start, min(len(body), r["off"] + 16), 4):
            insn = struct.unpack_from("<I", body, o)[0]
            mark = "<==" if o == r["off"] else ""
            print(f"    0x{text['vma'] + o:06X}: 0x{insn:08X} {mark}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
