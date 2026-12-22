#!/usr/bin/env python3
"""Generate a PABL-FB device directory from a stock uefi.elf/uefi_a.img.

Read-only on the firmware input; writes only to the target device directory.
This creates the STRUCTURE (drivers/APRIORI/RawFiles/config) from the stock
UEFI image. Binary patches are NOT applied here - that is a separate,
verified step. The generated profile is a SKELETON pending reverse engineering.

Usage:
  python3 scripts/gen_device_tree.py \
      --uefi <uefi_a.img> \
      --xbl-config <xbl_config_a.img> \
      --vendor-boot <vendor_boot_a.img> \
      --device realme-piloti \
      --out src_overlay/Platforms/PakalaPkg/Device/realme-piloti \
      --ref-device xiaomi-dada
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import re
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Target firmware PDB module-dir names -> reference device standard names.
# The stock realme firmware uses slightly different build module names than
# the reference devices; normalize so the APRIORI/DXE skeletons match.
DRIVER_ALIASES = {
    "EnvDxeEnhanced": "EnvDxe",
    "ChipInfo": "ChipInfoDxe",
    "DALSys": "DALSYSDxe",
    "DALTLMM": "TLMMDxe",
    "HALIOMMU": "HALIOMMUDxe",
    "HSUART": "HSUartDxe",
    "HWIODxeDriver": "HWIODxe",
    "I2C": "I2CDxe",
    "PlatformInfoDxeDriver": "PlatformInfoDxe",
    "Qup": "QupDxe",
    "SPI": "SPIDxe",
    "ArmCpuDxe": "CpuDxe",
    "ArmTimerDxe": "TimerDxe",
    "XhciPciEmulation": "XhciPciEmulationDxe",
    # Reference device layout uses wrapper dir names for these two.
    "FvDxe": "FvUtilsDxe",
    "SimpleTextInOutSerial": "SimpleTextInOutSerialDxe",
}

# Load helpers from analyze_target_firmware.py
_spec = importlib.util.spec_from_file_location(
    "atf", Path(__file__).with_name("analyze_target_firmware.py"))
atf = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(atf)


def load_ref_config(device: str) -> dict:
    return json.loads((ROOT / "config" / "devices" / "sm8750" / f"{device}.json").read_text(encoding="utf-8"))


def gen_inf(name: str, guid: str, depex_present: bool) -> str:
    depex_line = f"   DXE_DEPEX|{name}.depex|*\n" if depex_present else ""
    return (
        "[Defines]\n"
        "  INF_VERSION    = 0x0001001B\n"
        f"  BASE_NAME      = {name}\n"
        f"  FILE_GUID      = {guid.upper()}\n"
        "  MODULE_TYPE    = DXE_DRIVER\n"
        "  VERSION_STRING = 1.0\n"
        "  ENTRY_POINT    = EfiEntry\n"
        "\n"
        "[Binaries.AARCH64]\n"
        f"{depex_line}"
        f"   PE32|{name}.efi|*\n"
        "\n"
        "[Depex]\n"
        "  TRUE\n"
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--uefi", required=True)
    ap.add_argument("--xbl-config")
    ap.add_argument("--vendor-boot")
    ap.add_argument("--resolution", default="1264x2780")
    ap.add_argument("--device", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--ref-device", default="xiaomi-dada")
    args = ap.parse_args()

    uefi = Path(args.uefi)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    drivers_root = out / "Binaries" / "QcomPkg" / "Drivers"
    drivers_root.mkdir(parents=True, exist_ok=True)
    raw_root = out / "Binaries" / "RawFiles"
    raw_root.mkdir(parents=True, exist_ok=True)

    entries = atf.parse_fvs(uefi.read_bytes(), "outer")
    print(f"Parsed {len(entries)} FFS entries from {uefi.name}")

    guid_to_inf: dict[str, str] = {}
    written = []
    for e in entries:
        name = atf.driver_name(e)
        guid = e["guid"]
        pe = next((b for st, b in e["sections"] if st in (0x10, 0x12)), None)
        depex = next((b for st, b in e["sections"] if st == 0x13), None)
        if pe is None:
            continue
        # Skip modules that are open-source (provided by EDK2 / Andromeda core)
        if e["ftype"] in ("SEC", "PEI_CORE", "DXE_CORE"):
            continue
        dname = DRIVER_ALIASES.get(name, name)
        # Internal file base names follow the reference device convention for
        # the two wrapper directories; otherwise equal the directory name.
        file_base = {"FvUtilsDxe": "FvDxe",
                     "SimpleTextInOutSerialDxe": "SimpleTextInOutSerial"}.get(dname, dname)
        ddir = drivers_root / dname
        ddir.mkdir(parents=True, exist_ok=True)
        (ddir / f"{file_base}.efi").write_bytes(pe)
        if depex is not None:
            (ddir / f"{file_base}.depex").write_bytes(depex)
        (ddir / f"{file_base}.inf").write_text(
            gen_inf(file_base, guid, depex is not None), encoding="utf-8", newline="\n")
        guid_to_inf[guid] = (
            f"$(PACKAGE_NAME)/Device/$(TARGET_DEVICE)/Binaries/QcomPkg/Drivers/{dname}/{file_base}.inf")
        written.append(dname)

    # RawFiles: export from the TARGET firmware itself, keyed by its own FFS
    # GUID. Naming by GUID guarantees no cross-device panel/config mismatch.
    # Only use reference GUID->name mapping when the GUID matches exactly
    # (i.e. the same standard Qualcomm panel config shared across devices).
    guid_names = atf.rawfile_name_from_guids()
    raw_manifest = []
    for e in entries:
        if e["ftype"] != "FREEFORM":
            continue
        payload = None
        for st, b in e["sections"]:
            if st in (0x18, 0x19):
                payload = b[16:] if st == 0x18 else b
                break
        if payload is None:
            continue
        ref_name = guid_names.get(e["guid"])
        if ref_name:
            fname = Path(ref_name).name
        elif payload.startswith(b"BM"):
            fname = f"logo1_{e['guid'][:8]}.bmp"
        elif b"HorizontalActive" in payload or b"<Panel" in payload:
            fname = f"Panel_{e['guid']}.xml"
        elif payload.lstrip().startswith(b"<?xml") or payload.lstrip().startswith(b"<"):
            fname = f"raw_{e['guid'][:8]}.xml"
        else:
            fname = f"raw_{e['guid'][:8]}.bin"
        (raw_root / fname).write_bytes(payload)
        raw_manifest.append({"guid": e["guid"], "name": fname, "size": len(payload),
                             "sha256": atf.sha256(payload)})
    (out / "RawFiles.manifest.json").write_text(
        json.dumps(raw_manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8", newline="\n")

    # APRIORI: use the reference device's APRIORI as the skeleton because it
    # already contains the correct open-source module paths (DxeMain, Pcd,
    # HiiDatabase, BdsDxe, SimpleFbDxe, ...). Those are build-system fixed and
    # cannot be derived from the stock FFS GUIDs. We only keep vendor DXE
    # lines whose driver exists in the generated target directory.
    from shutil import copy as shutil_copy
    ref_apriori = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
                   / args.ref_device / "APRIORI.inc")
    available = set(written)
    apr_lines = []
    dropped = []
    for line in ref_apriori.read_text(encoding="utf-8").splitlines():
        m = re.search(r"Drivers/([^/]+)/\1\.inf", line)
        if m and m.group(1) not in available:
            dropped.append(m.group(1))
            continue
        # Remap reference device name to target device path (already generic
        # $(TARGET_DEVICE) in the reference, so no change needed).
        apr_lines.append(line)
    (out / "APRIORI.inc").write_text("\n".join(apr_lines) + "\n", encoding="utf-8", newline="\n")
    print(f"  APRIORI: {len(apr_lines)} lines kept, dropped (absent in target): {sorted(set(dropped))}")

    # Defines.dsc.inc: Null OEM lib for realme (OPlus), non-NO-AVB baseline
    (out / "Defines.dsc.inc").write_text(
        "DEFINE OEM_PLATFORM_LIB_INF = QcomModulePkg/Library/OemPlatformLib/OemPlatformLibNull.inf\n",
        encoding="utf-8", newline="\n")

    # DXE.dsc.inc / DXE.inc: use reference device files as skeleton, dropping
    # vendor DXE lines whose driver is absent in the target firmware. This
    # keeps the exact component set/order the build system expects.
    ref_dsc = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
               / args.ref_device / "DXE.dsc.inc")
    ref_inc = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
               / args.ref_device / "DXE.inc")

    def filter_vendor_lines(text: str) -> str:
        keep = []
        for line in text.splitlines():
            m = re.search(r"Drivers/([^/]+)/(?:[^/]+\.inf)", line)
            if m and m.group(1) not in available:
                continue
            keep.append(line)
        return "\n".join(keep) + "\n"

    (out / "DXE.dsc.inc").write_text(filter_vendor_lines(ref_dsc.read_text(encoding="utf-8")),
                                     encoding="utf-8", newline="\n")
    (out / "DXE.inc").write_text(filter_vendor_lines(ref_inc.read_text(encoding="utf-8")),
                                 encoding="utf-8", newline="\n")

    # Memory map lib skeleton from xbl_config FDT if provided
    if args.xbl_config:
        survey = atf.survey_xbl_config(Path(args.xbl_config))
        libdir = out / "Library" / "PlatformMemoryMapLib"
        libdir.mkdir(parents=True, exist_ok=True)
        # EDK2 ARM_MEMORY_REGION_DESCRIPTOR_EX fields derived from the stock
        # FDT. build-hob token: 0=NoHob, other=AddMem; cache-attributes map
        # follows the SM8750 reference devices (37=UNCACHED_UNBUFFERED_XN,
        # 34=WRITE_BACK_XN, 9=NS_DEVICE, 33=WRITE_THROUGH_XN). Unknown values
        # are emitted as TODO comments so they MUST be reviewed, not guessed.
        CACHE_MAP = {37: "UNCACHED_UNBUFFERED_XN", 34: "WRITE_BACK_XN",
                     9: "NS_DEVICE", 33: "WRITE_THROUGH_XN"}
        lines = ["#include <Library/BaseLib.h>",
                 "#include <Library/PlatformMemoryMapLib.h>", "",
                 "/* Generated from stock xbl_config FDT. Values marked TODO must be",
                 "   reviewed against a verified SM8750 device before build. */",
                 "static ARM_MEMORY_REGION_DESCRIPTOR_EX gDeviceMemoryDescriptorEx[] = {"]
        for r in survey["regions"]:
            if r.get("kind") != "MEM" or not r.get("address"):
                continue
            label = r.get("label", "?").replace(" ", "_").replace("-", "_")
            hob = "AddMem" if r.get("build-hob", 0) else "NoHob"
            cache = CACHE_MAP.get(r.get("cache-attributes"))
            todo = "" if cache else "  /* TODO: cache-attributes=%s */" % r.get("cache-attributes")
            cache = cache or "WRITE_BACK_XN"
            lines.append(f'    {{ "{label}", {r["address"]}, {r["length"]}, '
                         f'{hob}, SYS_MEM, SYS_MEM_CAP, BsData, {cache} }},{todo}')
        lines += ["    { \"Terminator\", 0, 0, 0, 0, 0, 0, 0 }", "};", "",
                  "ARM_MEMORY_REGION_DESCRIPTOR_EX *GetPlatformMemoryMap()",
                  "{", "  return gDeviceMemoryDescriptorEx;", "}", ""]
        (libdir / "PlatformMemoryMapLib.c").write_text(
            "\n".join(lines), encoding="utf-8", newline="\n")
        (libdir / "PlatformMemoryMapLib.inf").write_text(
            "[Defines]\n  INF_VERSION = 0x0001001B\n"
            "  BASE_NAME = PlatformMemoryMapLib\n"
            "  FILE_GUID = 00000000-0000-0000-0000-000000000000\n"
            "  MODULE_TYPE = BASE\n  VERSION_STRING = 1.0\n  LIBRARY_CLASS = PlatformMemoryMapLib\n"
            "\n[Sources]\n  PlatformMemoryMapLib.c\n"
            "\n[Packages]\n  MdePkg/MdePkg.dec\n  ArmPkg/ArmPkg.dec\n"
            "\n[LibraryClasses]\n  BaseLib\n",
            encoding="utf-8", newline="\n")

    # PlatformConfigurationMapLib from the stock xbl_config int_param survey.
    # Post-ABL requires multithreading/display-thread/logfs-sync INTERNAL
    # flags forced OFF (see new-device-guide.md) even when stock sets them on.
    if args.xbl_config:
        cfg = atf.survey_xbl_config(Path(args.xbl_config))
        intp = cfg.get("uefi_int_param", {})
        def intval(name, default):
            v = intp.get(name)
            return int(v, 16) if v else default
        forced_off = {"EnableMultiThreading", "EnableMultiCoreFvDecompression",
                      "EnableDisplayThread", "EnableLogFsSyncInRetail",
                      "EnableDisplayImageFv"}
        clib = out / "Library" / "PlatformConfigurationMapLib"
        clib.mkdir(parents=True, exist_ok=True)
        ref_inf = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
                   / args.ref_device / "Library" / "PlatformConfigurationMapLib"
                   / "PlatformConfigurationMapLib.inf")
        if ref_inf.exists():
            (clib / "PlatformConfigurationMapLib.inf").write_text(
                ref_inf.read_text(encoding="utf-8"), encoding="utf-8", newline="\n")
        # Build value list from stock where available, else reference defaults,
        # forcing the Post-ABL-incompatible flags off.
        ref_c = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
                 / args.ref_device / "Library" / "PlatformConfigurationMapLib"
                 / "PlatformConfigurationMapLib.c").read_text(encoding="utf-8")
        ref_vals = dict((k, int(v, 0)) for k, v in
                        re.findall(r'\{"([^"]+)",\s*(0x[0-9A-Fa-f]+|\d+)\}', ref_c))
        lines = ["#include <Library/BaseLib.h>",
                 "#include <Library/PlatformConfigurationMapLib.h>", "",
                 "static CONFIGURATION_DESCRIPTOR_EX gDeviceConfigurationDescriptorEx[] = {"]
        for k in sorted(ref_vals):
            val = intval(k, ref_vals[k])
            if k in forced_off:
                val = 0
            lines.append(f'    {{"{k}", 0x{val:X}}},')
        lines += ["    /* Terminator */", '    {"Terminator", 0xFFFFFFFF}', "};", "",
                  "CONFIGURATION_DESCRIPTOR_EX *GetPlatformConfigurationMap()",
                  "{", "  return gDeviceConfigurationDescriptorEx;", "}", ""]
        (clib / "PlatformConfigurationMapLib.c").write_text(
            "\n".join(lines), encoding="utf-8", newline="\n")
        print(f"  PlatformConfigurationMapLib: {len(ref_vals)} entries (Post-ABL flags forced off)")

    # PcdsFixedAtBuild.dsc.inc from survey resolution
    try:
        w, h = (int(x) for x in args.resolution.lower().split("x"))
    except ValueError:
        raise SystemExit("--resolution must be WxH, e.g. 1264x2780")
    cols, rows = w // 8, h // 19
    pcds = f"""[PcdsFixedAtBuild.common]
  # Generated from read-only survey. Resolution {w}x{h}.
  gAndromedaPkgTokenSpaceGuid.PcdMipiFrameBufferWidth|{w}
  gAndromedaPkgTokenSpaceGuid.PcdMipiFrameBufferHeight|{h}
  gAndromedaPkgTokenSpaceGuid.PcdDisplayCallerExitDisableDisplay|FALSE
  gAndromedaPkgTokenSpaceGuid.PcdDisplayCallerStallBeforeEnable|1000
  gAndromedaPkgTokenSpaceGuid.PcdPablEarlyVerboseScreenLog|FALSE
  # Route PENDING: conservative non-NO_AVB baseline. Flip only after NO_AVB
  # green/locked path is verified on-device.
  gQcomTokenSpaceGuid.PcdPablNoAvbSupported|FALSE
  gAndromedaPkgTokenSpaceGuid.PcdBootHwWdogGuard|TRUE
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemBrand|"realme"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemModel|"RMX5090"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"RMX5090"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"RMX5090"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosBoardModel|"{args.device.split('-')[-1]}"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosProcessorModel|"Snapdragon (TM) 8 Elite"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosProcessorRetailModel|"SM8750"
  gAndromedaPkgTokenSpaceGuid.PcdABLProduct|"{args.device.split('-')[-1]}"

[PcdsDynamicDefault.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoHorizontalResolution|{w}
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoVerticalResolution|{h}
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|{w}
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|{h}
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|{cols}  # {w} / 8
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|{rows}     # {h} / 19
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|{cols}       # {w} / 8
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|{rows}          # {h} / 19
"""
    (out / "PcdsFixedAtBuild.dsc.inc").write_text(pcds, encoding="utf-8", newline="\n")

    # DeviceTreeBlob from vendor_boot if provided
    if args.vendor_boot:
        vb = Path(args.vendor_boot).read_bytes()
        idx = vb.find(b"\xd0\x0d\xfe\xed", 4096)
        if idx >= 0:
            ts = struct.unpack_from(">I", vb, idx + 4)[0]
            dtbdir = out / "DeviceTreeBlob" / "Android"
            dtbdir.mkdir(parents=True, exist_ok=True)
            (dtbdir / f"android-{args.device.split('-')[-1]}.dtb").write_bytes(vb[idx:idx + ts])
            print(f"  DTB extracted: {ts} bytes")

    print(f"Generated device tree at {out}")
    print(f"  drivers: {len(written)}  rawfiles: {len(list(raw_root.iterdir()))}")
    print(f"  APRIORI lines: {len(apr_lines)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
