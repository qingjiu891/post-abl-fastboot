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
import shutil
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
    # Reference layout: dir RNGDxe/ containing RngDxe.inf.
    "RngDxe": "RNGDxe",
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
                     "SimpleTextInOutSerialDxe": "SimpleTextInOutSerial",
                     "RNGDxe": "RngDxe"}.get(dname, dname)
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

    # RawFiles: export from the TARGET firmware itself, named by the stock UI
    # section string (e.g. "Panel_AB849_P_1_A0022_dsc_cmd.xml"). This matches
    # the EDK2 FILE FREEFORM/SECTION UI registry and runtime panel lookup; the
    # reference device's panel set differs and must not be copied.
    raw_manifest = []
    used_names: set[str] = set()
    inner_raw_blocks: list[tuple[str, str, str]] = []
    for e in entries:
        if e["ftype"] != "FREEFORM":
            continue
        if not e["ui"]:
            continue
        payload = None
        for st, b in e["sections"]:
            if st in (0x18, 0x19):
                payload = b[16:] if st == 0x18 else b
                break
        if payload is None:
            continue
        ui = e["ui"].strip()
        fname = re.sub(r'[\\/:*?"<>|]', "_", ui)
        if fname in used_names:
            fname = f"{Path(fname).stem}_{e['guid'][:8]}{Path(fname).suffix}"
        used_names.add(fname)
        (raw_root / fname).write_bytes(payload)
        raw_manifest.append({"guid": e["guid"], "name": fname, "size": len(payload),
                             "sha256": atf.sha256(payload)})
        if e["where"] == "inner":
            inner_raw_blocks.append((e["guid"], ui, fname))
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
    # DXE.inc: keep the reference INF/comment skeleton but regenerate every
    # FILE FREEFORM rawfile block from the TARGET firmware's own FFS entries
    # (GUID + UI name + payload file). The reference device's panel set differs
    # and its RawFiles do not exist on this device.
    dxe_base: list[str] = []
    in_file_block = False
    for line in ref_inc.read_text(encoding="utf-8").splitlines():
        if re.match(r"\s*FILE\s+\w+\s*=", line):
            in_file_block = True
            continue
        if in_file_block:
            if line.strip() == "}":
                in_file_block = False
            continue
        dxe_base.append(line)
    dxe_lines = filter_vendor_lines("\n".join(dxe_base) + "\n").splitlines()
    for guid, ui, fname in inner_raw_blocks:
        dxe_lines += [
            f"  FILE FREEFORM = {guid.upper()} {{",
            f'    SECTION UI = "{ui}"',
            f"    SECTION RAW = $(PACKAGE_NAME)/Device/$(TARGET_DEVICE)/Binaries/RawFiles/{fname}",
            "  }",
        ]
    (out / "DXE.inc").write_text("\n".join(dxe_lines) + "\n", encoding="utf-8", newline="\n")

    # Prune driver dirs not referenced by the DXE/APRIORI skeletons:
    # verify_rebuilt_images.py treats every .inf under Binaries/ as expected in
    # the built image, so unlisted stock drivers must not stay in the overlay.
    referenced = set()
    for inc_name in ("APRIORI.inc", "DXE.dsc.inc", "DXE.inc"):
        inc_path = out / inc_name
        if inc_path.exists():
            referenced |= set(re.findall(r"QcomPkg/Drivers/([^/\s]+)/", inc_path.read_text(encoding="utf-8")))
    pruned = []
    for drv_dir in sorted(drivers_root.iterdir()):
        if drv_dir.is_dir() and drv_dir.name not in referenced:
            pruned.append(drv_dir.name)
            shutil.rmtree(drv_dir)
    print(f"  pruned unlisted drivers ({len(pruned)}): {pruned}")

    # Memory map lib from xbl_config FDT, aligned with the verified SM8750
    # reference device's descriptor conventions (labels use spaces, same
    # HobOption / ResourceType / ResourceAttribute / MemoryType /
    # ArmAttributes enum spellings). verify_rebuilt_images.py matches the
    # "memory_map_checks" labels and (addr, length) pairs literally in
    # PeiUniCore, so names and the "Kernel Log" / "UEFI FD" regions must be exact.
    if args.xbl_config:
        survey = atf.survey_xbl_config(Path(args.xbl_config))
        libdir = out / "Library" / "PlatformMemoryMapLib"
        libdir.mkdir(parents=True, exist_ok=True)
        ref_c_path = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
                      / args.ref_device / "Library" / "PlatformMemoryMapLib"
                      / "PlatformMemoryMapLib.c")
        ref_rows = []
        if ref_c_path.exists():
            row_re = re.compile(
                r'\{\s*"([^"]+)",\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+),\s*'
                r'(\w+),\s*(\w+),\s*(\w+),\s*(\w+),\s*(\w+)\s*\}')
            for m in row_re.finditer(ref_c_path.read_text(encoding="utf-8")):
                nm, a, ln, hob, rt, ra, mt, arm = m.groups()
                ref_rows.append({"name": nm, "addr": int(a, 16),
                                 "length": int(ln, 16), "hob": hob, "rt": rt,
                                 "ra": ra, "mt": mt, "arm": arm})
        ref_by_addr = {r["addr"]: r for r in ref_rows}

        # FDT numeric attribute -> EDK2 descriptor enum spellings (verified
        # against the reference device rows by address).
        HOB_MAP = {0: "AddMem", 4: "NoHob", 5: "AddDev", 9: "NoHob"}
        RT_MAP = {0: "SYS_MEM", 1: "MMAP_IO", 5: "MEM_RES"}
        RA_MAP = {0x00000400: "UNCACHEABLE", 0x00703C07: "SYS_MEM_CAP",
                  0x00000002: "INITIALIZED"}
        MT_MAP = {0: "Reserv", 4: "BsData", 6: "RtData", 7: "Conv"}
        ARM_MAP = {37: "UNCACHED_UNBUFFERED_XN", 34: "WRITE_BACK_XN",
                   32: "WRITE_THROUGH_XN", 9: "NS_DEVICE", 2: "WRITE_BACK"}

        def fmt_row(d: dict) -> str:
            return ('    { "%s", %s, %s, %s, %s, %s, %s, %s },' % (
                d["name"], f"0x{d['addr']:08X}", f"0x{d['length']:08X}",
                d["hob"], d["rt"], d["ra"], d["mt"], d["arm"]))

        mem_rows: list[dict] = []
        reg_rows: list[dict] = []
        seen: set[int] = set()
        for r in survey["regions"]:
            addr_s = r.get("address")
            if not addr_s:
                continue
            addr = int(addr_s, 16)
            length = int(r["length"], 16)
            if addr in seen:
                continue
            seen.add(addr)
            ref = ref_by_addr.get(addr)
            if ref:
                row = dict(ref, addr=addr, length=length)
            else:
                row = {
                    "name": r.get("label", "?").replace("_", " ").strip(),
                    "addr": addr, "length": length,
                    "hob": HOB_MAP.get(r.get("build-hob", 0), "AddMem"),
                    "rt": RT_MAP.get(r.get("resource-type", 0), "SYS_MEM"),
                    "ra": RA_MAP.get(int(r.get("resource-attribute", "0x0"), 16), "SYS_MEM_CAP"),
                    "mt": "MmIO" if r.get("kind") == "REG" else MT_MAP.get(r.get("memory-type", 0), "Reserv"),
                    "arm": ARM_MAP.get(r.get("cache-attributes"), "WRITE_BACK_XN"),
                }
            (mem_rows if r.get("kind") == "MEM" else reg_rows).append(row)

        # BootShim loads our FD at bootshim.uefi_base and GetPablRamoopsRegion()
        # requires a "Kernel Log" window; both are absent from the stock FDT and
        # come from the verified reference table.
        for need in ("Kernel Log", "UEFI FD"):
            rrow = next((x for x in ref_rows if x["name"] == need), None)
            if rrow and rrow["addr"] not in seen:
                mem_rows.append(dict(rrow))
                seen.add(rrow["addr"])

        lines = ["#include <Library/BaseLib.h>",
                 "#include <Library/PlatformMemoryMapLib.h>", "",
                 "/* Generated from stock xbl_config FDT, aligned with the verified",
                 "   SM8750 reference descriptor conventions. */",
                 "static ARM_MEMORY_REGION_DESCRIPTOR_EX gDeviceMemoryDescriptorEx[] = {"]
        lines += [fmt_row(r) for r in mem_rows]
        lines += ["", "    /* Other / register memory regions */"]
        lines += [fmt_row(r) for r in reg_rows]
        lines += ["    { \"Terminator\", 0, 0, 0, 0, 0, 0, 0 }", "};", "",
                  "ARM_MEMORY_REGION_DESCRIPTOR_EX *GetPlatformMemoryMap()",
                  "{", "  return gDeviceMemoryDescriptorEx;", "}", ""]
        (libdir / "PlatformMemoryMapLib.c").write_text(
            "\n".join(lines), encoding="utf-8", newline="\n")
        # Reuse the reference library INF verbatim: it declares the exact
        # packages (AndromedaPkg etc.) that provide Library/PlatformMemoryMapLib.h
        # and the canonical FILE_GUID expected by the build.
        ref_mm_inf = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
                      / args.ref_device / "Library" / "PlatformMemoryMapLib"
                      / "PlatformMemoryMapLib.inf")
        if ref_mm_inf.exists():
            (libdir / "PlatformMemoryMapLib.inf").write_text(
                ref_mm_inf.read_text(encoding="utf-8"), encoding="utf-8", newline="\n")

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
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x300000000        # 12GB baseline (RamPartitionDxe probes full RAM)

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

    # Shared platform assets required by Pakala.fdf / ACPI.inc:
    #   ACPI/DSDT.aml                       (identical across all SM8750 devices)
    #   DeviceTreeBlob/Linux/linux-<x>.dtb  (72-byte minimal placeholder FDT,
    #                                        BLD_*_FDT == "<device>.dtb")
    ref_dev = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
               / args.ref_device)
    acpi_src = ref_dev / "ACPI" / "DSDT.aml"
    if acpi_src.exists():
        (out / "ACPI").mkdir(parents=True, exist_ok=True)
        (out / "ACPI" / "DSDT.aml").write_bytes(acpi_src.read_bytes())
    suffix = args.device.split("-")[-1]
    linux_dtb_dir = out / "DeviceTreeBlob" / "Linux"
    linux_dtb_dir.mkdir(parents=True, exist_ok=True)
    ref_linux_dtb = next((ref_dev / "DeviceTreeBlob" / "Linux").glob("linux-*.dtb"), None)
    if ref_linux_dtb is not None:
        (linux_dtb_dir / f"linux-{suffix}.dtb").write_bytes(ref_linux_dtb.read_bytes())
    print("  ACPI DSDT + Linux placeholder DTB staged")

    # OPLUS-specific drivers required by realme/OnePlus stock DXEs.
    # ButtonsDxe locates the "oplus security protocol" installed by
    # OplusSecurityDxe; without it ButtonsInit returns EFI_NOT_FOUND and all
    # physical menu keys are dead. The reference xiaomi devices do not ship
    # these, so keep them explicitly from the target firmware.
    OPLUS_DRIVERS = ("OplusSecurityDxe",)
    for drv in OPLUS_DRIVERS:
        match = next((e for e in entries
                      if (e.get("pdb") or "").replace("\\", "/").split("/")[-1]
                      == drv + ".dll"), None)
        if match is None:
            continue
        dd = drivers_root / drv
        dd.mkdir(parents=True, exist_ok=True)
        pe = next((b for st, b in match["sections"] if st in (0x10, 0x12)), None)
        dep = next((b for st, b in match["sections"] if st == 0x13), None)
        if pe:
            (dd / f"{drv}.efi").write_bytes(pe)
        if dep:
            (dd / f"{drv}.depex").write_bytes(dep)
        inf = (
            "[Defines]\n  INF_VERSION    = 0x0001001B\n"
            f"  BASE_NAME      = {drv}\n"
            f"  FILE_GUID      = {match['guid'].upper()}\n"
            "  MODULE_TYPE    = DXE_DRIVER\n  VERSION_STRING = 1.0\n"
            "  ENTRY_POINT    = EfiEntry\n\n[Binaries.AARCH64]\n"
            f"   DXE_DEPEX|{drv}.depex|*\n   PE32|{drv}.efi|*\n\n[Depex]\n  TRUE\n")
        (dd / f"{drv}.inf").write_text(inf, encoding="utf-8", newline="\n")
        rel = f"$(PACKAGE_NAME)/Device/$(TARGET_DEVICE)/Binaries/QcomPkg/Drivers/{drv}/{drv}.inf"
        for inc_name in ("APRIORI.inc", "DXE.dsc.inc", "DXE.inc"):
            ip = out / inc_name
            lines = ip.read_text(encoding="utf-8").splitlines()
            if not any(rel in ln for ln in lines):
                idx = next((i for i, ln in enumerate(lines)
                            if "ButtonsDxe/ButtonsDxe.inf" in ln), len(lines))
                lines.insert(idx, ("  INF " if inc_name != "DXE.dsc.inc" else "  ") + rel)
                ip.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        print(f"  OPLUS driver kept: {drv}")

    # Stock realme ButtonsDxe (a2bb8061...) locates the OPLUS project
    # protocol 903C579D-EBDE-19E0-39A7-43B95FA73F91 installed by
    # OplusProject, which is unavailable/hangs in PABL-FB. The Qualcomm
    # common ButtonsDxe (966d5158...) has the same FFS FILE_GUID and DEPEX,
    # and only needs the standard PmicGpio/TLMM/PmicPON protocols.
    stock_buttons = drivers_root / "ButtonsDxe" / "ButtonsDxe.efi"
    common_buttons = (ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device"
                      / "xiaomi-dada" / "Binaries" / "QcomPkg" / "Drivers"
                      / "ButtonsDxe" / "ButtonsDxe.efi")
    if stock_buttons.exists() and common_buttons.exists():
        stock_buttons.write_bytes(common_buttons.read_bytes())
        print("  ButtonsDxe replaced with Qualcomm common build (no OplusProject dependency)")

    print(f"Generated device tree at {out}")
    print(f"  drivers: {len(written)}  rawfiles: {len(list(raw_root.iterdir()))}")
    print(f"  APRIORI lines: {len(apr_lines)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
