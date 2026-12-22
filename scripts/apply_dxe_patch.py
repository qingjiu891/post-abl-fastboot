#!/usr/bin/env python3
"""Apply candidate byte patches to a DXE .efi with strict preconditions.

This is a RECON/VALIDATION tool, not a firmware build step. It:
  - verifies each site's original bytes match the expected value,
  - verifies no .reloc relocation entry covers the patched bytes,
  - writes the patched image to a NEW file (never overwrites the input),
  - emits a JSON manifest for audit.

It NEVER writes to any device and NEVER modifies the device config profile.

Usage:
  python3 scripts/apply_dxe_patch.py <input.efi> <patches.json> <output.efi> <manifest.json>

patches.json format:
  [{"offset": "0xF7A8", "expect": "1e000094", "replace": "e0031faa", "desc": "..."}]
"""

from __future__ import annotations

import argparse
import json
import struct
from pathlib import Path


def pe_sections(blob: bytes) -> list[dict]:
    if blob[:2] != b"MZ":
        raise ValueError("not a PE image (no MZ)")
    pe = struct.unpack_from("<I", blob, 0x3C)[0]
    if blob[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a PE image (no PE signature)")
    num = struct.unpack_from("<H", blob, pe + 6)[0]
    opt = struct.unpack_from("<H", blob, pe + 20)[0]
    base = pe + 24 + opt
    out = []
    for i in range(num):
        o = base + i * 40
        name = blob[o:o + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, vma, raw_size, raw_ptr = struct.unpack_from("<IIII", blob, o + 8)
        out.append({"name": name, "vsize": vsize, "vma": vma,
                    "raw_size": raw_size, "raw_ptr": raw_ptr})
    return out


def file_off_to_vma(off: int, secs: list[dict]) -> int | None:
    for s in secs:
        if s["raw_ptr"] <= off < s["raw_ptr"] + s["raw_size"]:
            return s["vma"] + off - s["raw_ptr"]
    return None


def reloc_targets(blob: bytes, secs: list[dict]) -> list[int]:
    sec = next((s for s in secs if s["name"] == ".reloc"), None)
    if not sec:
        return []
    data = blob[sec["raw_ptr"]:sec["raw_ptr"] + sec["raw_size"]]
    out: list[int] = []
    off = 0
    while off + 8 <= len(data):
        page, block_size = struct.unpack_from("<II", data, off)
        if block_size < 8 or off + block_size > len(data):
            break
        for j in range((block_size - 8) // 2):
            entry = struct.unpack_from("<H", data, off + 8 + j * 2)[0]
            if entry:
                out.append(page + (entry & 0x0FFF))
        off += block_size
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("patches")
    ap.add_argument("output")
    ap.add_argument("manifest")
    ap.add_argument("--allow-reloc-conflict", action="store_true",
                    help="DANGEROUS: allow patches over .reloc entries")
    args = ap.parse_args()

    src = Path(args.input)
    blob = bytearray(src.read_bytes())
    secs = pe_sections(bytes(blob))
    relocs = reloc_targets(bytes(blob), secs)
    patches = json.loads(Path(args.patches).read_text(encoding="utf-8"))

    results = []
    for p in patches:
        off = int(p["offset"], 0)
        expect = bytes.fromhex(p["expect"])
        replace = bytes.fromhex(p["replace"])
        if len(expect) != len(replace):
            raise ValueError(f"{p['offset']}: expect/replace length mismatch")
        actual = bytes(blob[off:off + len(expect)])
        if actual != expect:
            raise ValueError(f"{p['offset']}: original bytes {actual.hex()} != expected {expect.hex()}")
        conflicts = [f"0x{r:X}" for r in relocs if off <= r < off + len(expect)]
        if conflicts and not args.allow_reloc_conflict:
            raise ValueError(f"{p['offset']}: .reloc conflict at {conflicts}")
        vma = file_off_to_vma(off, secs)
        blob[off:off + len(replace)] = replace
        results.append({
            "offset": p["offset"],
            "vma": f"0x{vma:X}" if vma is not None else None,
            "expect": expect.hex(),
            "replace": replace.hex(),
            "reloc_conflicts": conflicts,
            "desc": p.get("desc", ""),
        })

    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(blob)

    manifest = {
        "status": "CANDIDATE_DRAFT - NOT VERIFIED, NOT FLASHABLE",
        "input": str(src),
        "output": str(out),
        "note": "Offline recon artifact only. Do not write to device. Device profile untouched.",
        "patches": results,
    }
    Path(args.manifest).write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n"
    )
    for r in results:
        print(f"patched {r['offset']} (vma {r['vma']}): {r['expect']} -> {r['replace']}")
    print(f"written: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
