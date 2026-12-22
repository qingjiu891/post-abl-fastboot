#!/usr/bin/env python3
"""Batch read-only recon: find ADRP/ADR+ADD xrefs to key strings in DXEs.

Produces a JSON report of candidate code sites for manual reverse engineering.
All entries are CANDIDATES only - they are NOT verified patch offsets.

Usage:
  python3 scripts/dxe_recon.py <dxe_dir> <out.json>
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import re
import struct
from pathlib import Path

# Import xref decoder primitives from the sibling script.
_spec = importlib.util.spec_from_file_location("dxe_xref", Path(__file__).with_name("dxe_xref.py"))
xr = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(xr)

KEY_NEEDLES = [
    "BATT_THERM", "BATT_ID", "VBATT", "disp_cesta", "cesta",
    "cmnlib", "uefisecapp", "Keymaster", "fastboot_unlock_verify",
    "unlocked", "locked", "DCD", "Hibern8", "ExitBootServices",
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("dxe_dir")
    ap.add_argument("out")
    args = ap.parse_args()

    report = {}
    for path in sorted(Path(args.dxe_dir).glob("*.efi")):
        blob = path.read_bytes()
        secs = xr.pe_sections(blob)
        text = next((s for s in secs if s["name"] == ".text"), None)
        if not text:
            report[path.name] = {"error": "no .text section"}
            continue
        body = blob[text["raw_ptr"]:text["raw_ptr"] + text["raw_size"]]
        entries = {}
        for needle in KEY_NEEDLES:
            hits = [m.start() for m in re.finditer(re.escape(needle.encode()), blob)]
            if not hits:
                continue
            targets = {v for off in hits if (v := xr.off_to_vma(off, secs)) is not None}
            refs = xr.scan_xrefs(body, text["vma"], targets)
            if refs:
                entries[needle] = {
                    "string_vmas": [f"0x{t:X}" for t in sorted(targets)],
                    "xrefs": [f"0x{r['pc']:X}" for r in refs],
                }
        report[path.name] = entries

    Path(args.out).write_text(
        json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n"
    )
    print(f"Recon written to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
