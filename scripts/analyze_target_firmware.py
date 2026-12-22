#!/usr/bin/env python3
"""Read-only firmware survey for onboarding a new Qualcomm device into PABL-FB.

This script NEVER writes to any device partition. It only inspects offline stock
firmware images (EDL readback / official fastboot package) and emits a survey
report plus a list of items that MUST be reverse-engineered before a build.

Usage:
  python3 scripts/analyze_target_firmware.py --firmware-dir <stock_images_dir> --out <survey_dir>
  python3 scripts/analyze_target_firmware.py --self-test
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import lzma
import re
import struct
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

FTYPES = {
    0x01: "RAW", 0x02: "FREEFORM", 0x03: "SEC", 0x04: "PEI_CORE",
    0x05: "DXE_CORE", 0x06: "PEIM", 0x07: "DRIVER", 0x08: "COMBINED_PEIM_DRIVER",
    0x09: "APPLICATION", 0x0A: "MM", 0x0B: "FV_IMAGE", 0xF0: "PAD",
}
STYPES = {
    0x01: "COMPRESSION", 0x02: "GUID_DEFINED", 0x10: "PE32", 0x11: "PIC",
    0x12: "TE", 0x13: "DXE_DEPEX", 0x14: "VERSION", 0x15: "UI",
    0x17: "FV_IMAGE", 0x18: "FREEFORM_SUBTYPE_GUID", 0x19: "RAW", 0x1B: "PEI_DEPEX",
}
GUID_LZMA = "ee4e5898-3914-4259-9d6e-dc7bd79403cf"
GUID_GZIP = "1d301fe9-be79-4353-91c2-d23bc959ae0c"
GUID_APRIORI = "fc510ee7-ffdc-11d4-bd41-0080c73c8881"

# Drivers that require per-device Post-ABL reverse engineering (never copy offsets).
CRITICAL_DXES = (
    "ClockDxe", "SPMIDxe", "QcomWDogDxe", "UFSDxe", "UsbConfigDxe",
    "PmicDxe", "QcomChargerDxeLA", "TzDxeLA", "EXFG", "ChargerExDxe",
    "UsbfnDwc3Dxe", "QseeComDxe", "ButtonsDxe", "GlinkDxe",
    "FeatureEnablerDxe", "DisplayDxe", "FontDxe",
)

FIRMWARE_PATTERNS = {
    "uefi": ("uefi.elf", "uefi_a.img", "uefi_b.img", "uefi_app.img", "uefi.img"),
    "xbl_config": ("xbl_config.elf", "xbl_config_a.img", "xbl_config_b.img", "xbl_config.img"),
    "boot": ("boot.img", "boot_a.img"),
    "vendor_boot": ("vendor_boot.img", "vendor_boot_a.img"),
    "init_boot": ("init_boot.img", "init_boot_a.img"),
    "gpt_main4": ("gpt_main4.bin", "PrimaryGPT", "gpt4.bin", "gpt_main4.img"),
}


def align(v: int, a: int) -> int:
    return (v + a - 1) & ~(a - 1)


def guid_le(raw: bytes) -> str:
    return str(uuid.UUID(bytes_le=raw)).lower()


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def find_firmware_files(firmware_dir: Path) -> dict[str, Path]:
    candidates = [p for p in firmware_dir.rglob("*") if p.is_file()]
    found: dict[str, Path] = {}
    for key, names in FIRMWARE_PATTERNS.items():
        lowered = {p.name.lower(): p for p in candidates}
        for name in names:
            if name.lower() in lowered:
                found[key] = lowered[name.lower()]
                break
    return found


# ---------------------------------------------------------------------------
# FDT parser (xbl_config / vendor_boot DTB)
# ---------------------------------------------------------------------------

def parse_fdt(blob: bytes) -> list[tuple[str, str, bytes]]:
    """Return (full_node_path, property_name, raw_value) tuples from a DTB."""
    magic = b"\xd0\x0d\xfe\xed"
    idx = blob.find(magic)
    if idx < 0 or idx + 40 > len(blob):
        return []
    total_size, off_dt_struct, off_dt_strings, off_dt_mem_rsv = struct.unpack_from(">IIII", blob, idx + 4)
    if total_size < 40 or idx + total_size > len(blob):
        total_size = len(blob) - idx
    struct_base = idx + off_dt_struct
    strings_base = idx + off_dt_strings
    end = min(idx + total_size, len(blob))

    out: list[tuple[str, str, bytes]] = []
    stack: list[str] = []
    pos = struct_base
    while pos + 4 <= end:
        token = struct.unpack_from(">I", blob, pos)[0]
        pos += 4
        if token == 1:  # BEGIN_NODE
            nul = blob.find(b"\x00", pos, end)
            if nul < 0:
                break
            name = blob[pos:nul].decode("utf-8", "replace")
            stack.append(name)
            pos = align(nul + 1, 4)
        elif token == 2:  # END_NODE
            if stack:
                stack.pop()
        elif token == 3:  # PROP
            if pos + 12 > end:
                break
            length, name_off = struct.unpack_from(">II", blob, pos)
            pos += 8
            val = blob[pos:pos + length]
            pos = align(pos + length, 4)
            snul = blob.find(b"\x00", strings_base + name_off, end)
            if snul < 0:
                continue
            pname = blob[strings_base + name_off:snul].decode("utf-8", "replace")
            out.append(("/" + "/".join(s for s in stack if s), pname, val))
        elif token == 4:  # NOP
            continue
        elif token == 9:  # END
            break
        else:
            break
    return out


def survey_xbl_config(path: Path) -> dict:
    blob = path.read_bytes()
    props: list[tuple[str, str, bytes]] = []
    pos = 0
    while True:
        idx = blob.find(b"\xd0\x0d\xfe\xed", pos)
        if idx < 0 or idx + 40 > len(blob):
            break
        ts = struct.unpack_from(">I", blob, idx + 4)[0]
        if ts >= 40 and idx + ts <= len(blob):
            props.extend(parse_fdt(blob[idx:idx + ts]))
        pos = idx + 4
    mem_nodes: dict[str, dict[str, bytes]] = {}
    order: list[str] = []
    int_param: dict[str, int] = {}
    str_param: dict[str, str] = {}
    for full, pname, val in props:
        if full.startswith("/soc/memorymap/memory@") or full.startswith("/soc/registermap/memory@"):
            if full not in mem_nodes:
                mem_nodes[full] = {}
                order.append(full)
            mem_nodes[full][pname] = val
        elif full == "/sw/uefi/int_param" and len(val) == 8:
            int_param[pname] = struct.unpack(">Q", val)[0]
        elif full == "/sw/uefi/str_param":
            str_param[pname] = val.rstrip(b"\x00").decode("ascii", "replace")
    regions = []
    for full in order:
        d = mem_nodes[full]
        label = d.get("mem-label", b"?\x00").rstrip(b"\x00").decode("ascii", "replace")
        entry = {"node": full, "kind": "MEM" if "/memorymap/" in full else "REG", "label": label}
        if "reg" in d and len(d["reg"]) >= 16:
            addr, length = struct.unpack_from(">QQ", d["reg"])
            entry["address"] = f"0x{addr:08X}"
            entry["length"] = f"0x{length:08X}"
        for k in ("build-hob", "resource-type", "memory-type", "cache-attributes"):
            if k in d:
                entry[k] = d[k][0]
        if "resource-attribute" in d and len(d["resource-attribute"]) >= 4:
            entry["resource-attribute"] = f"0x{struct.unpack('>I', d['resource-attribute'])[0]:08X}"
        regions.append(entry)
    return {
        "source": str(path),
        "regions": regions,
        "uefi_int_param": {k: f"0x{v:08X}" for k, v in int_param.items()},
        "uefi_str_param": str_param,
        "dload_cookie_candidate": f"0x{int_param['DloadCookieAddr']:08X}" if "DloadCookieAddr" in int_param else None,
    }


def survey_vendor_boot_dtb(path: Path) -> dict:
    blob = path.read_bytes()
    if blob[:8] not in (b"ANDROID!", b"VNDRBOOT"):
        return {"source": str(path), "error": "not a vendor_boot image"}
    header_version = struct.unpack_from("<I", blob, 8)[0]
    # vendor_boot v4: locate the FDT by magic after the header (no assumption on
    # intermediate ramdisk/table/bootconfig alignment).
    idx = blob.find(b"\xd0\x0d\xfe\xed", 4096)
    if idx < 0:
        return {"source": str(path), "header_version": header_version, "error": "FDT magic not found"}
    total_size = struct.unpack_from(">I", blob, idx + 4)[0]
    if total_size < 40 or idx + total_size > len(blob):
        return {"source": str(path), "header_version": header_version, "error": "FDT total_size out of range"}
    props = parse_fdt(blob[idx:idx + total_size])
    reserved = []
    cur: dict = {}
    for full, pname, val in props:
        if full.startswith("/reserved-memory/") and full.count("/") == 2:
            if pname == "reg" and len(val) >= 16:
                addr, length = struct.unpack_from(">QQ", val)
                cur = {"node": full, "address": f"0x{addr:08X}", "length": f"0x{length:08X}"}
                reserved.append(cur)
            elif cur and pname in ("no-map", "reusable", "alignment", "size"):
                cur[pname] = val.hex()
    return {"source": str(path), "header_version": header_version, "reserved_memory": reserved}


def survey_boot_img(path: Path) -> dict:
    blob = path.read_bytes()
    if blob[:8] != b"ANDROID!":
        return {"source": str(path), "error": "invalid ANDROID! magic"}
    (kernel_size, kernel_addr, ramdisk_size, ramdisk_addr, second_size,
     second_addr, tags_addr, page_size, header_version, os_version,
     os_patch_level) = struct.unpack_from("<11I", blob, 8)
    name = blob[52:68].rstrip(b"\x00").decode("ascii", "replace")
    cmd = blob[68:68 + 1024].rstrip(b"\x00").decode("ascii", "replace")
    return {
        "source": str(path),
        "header_version": header_version,
        "page_size": page_size,
        "kernel_size": kernel_size,
        "ramdisk_size": ramdisk_size,
        "os_version": f"{(os_version >> 25) & 0x7F}.{(os_version >> 18) & 0x7F}.{(os_version >> 11) & 0x7F}",
        "os_patch_level": f"{(os_patch_level >> 20) & 0xFFF}-{(os_patch_level >> 8) & 0xFF:02d}-{(os_patch_level >> 0) & 0xFF:02d}",
        "header_name": name,
        "cmdline": cmd[:512],
    }


# ---------------------------------------------------------------------------
# UEFI FV / FFS parser
# ---------------------------------------------------------------------------

def parse_sections(sec_buf: bytes, fv_collector=None, where: str = "outer") -> list[tuple[int, bytes]]:
    secs: list[tuple[int, bytes]] = []
    off = 0
    while off + 4 <= len(sec_buf):
        size = sec_buf[off] | (sec_buf[off + 1] << 8) | (sec_buf[off + 2] << 16)
        stype = sec_buf[off + 3]
        hdr_len = 4
        if size == 0xFFFFFF:
            if off + 8 > len(sec_buf):
                break
            size = struct.unpack_from("<I", sec_buf, off + 4)[0]
            hdr_len = 8
        if size < hdr_len or off + size > len(sec_buf):
            break
        body = sec_buf[off + hdr_len:off + size]
        secs.append((stype, body))
        if stype == 0x02 and len(body) >= 20:
            g = guid_le(body[:16])
            doff = struct.unpack_from("<H", body, 16)[0]
            payload = sec_buf[off + doff:off + size]
            if g == GUID_LZMA and payload:
                try:
                    parse_sections(lzma.decompress(payload), fv_collector, "inner")
                except lzma.LZMAError:
                    pass
            elif g == GUID_GZIP and payload:
                try:
                    parse_sections(gzip.decompress(payload), fv_collector, "inner")
                except OSError:
                    pass
        elif stype == 0x17 and fv_collector is not None:
            fv_collector(body, where)
        off = align(off + size, 4)
    return secs


def parse_fvs(buf: bytes, where: str = "outer") -> list[dict]:
    entries: list[dict] = []

    def _collect(b: bytes, w: str):
        pos = 0
        while True:
            idx = b.find(b"_FVH", pos)
            if idx < 0 or idx < 0x28:
                break
            fv_start = idx - 0x28
            fv_len = struct.unpack_from("<Q", b, fv_start + 32)[0]
            hdr_len, _, ext_off = struct.unpack_from("<HHH", b, fv_start + 48)
            ffs_off = fv_start + hdr_len
            if ext_off and ext_off + 20 <= len(b):
                ext_sz = struct.unpack_from("<I", b, fv_start + ext_off + 16)[0]
                ffs_off = align(fv_start + ext_off + ext_sz, 8)
            fv_end = min(len(b), fv_start + fv_len)
            if fv_end <= ffs_off:
                break
            while ffs_off + 24 <= fv_end:
                hdr = b[ffs_off:ffs_off + 24]
                if hdr == b"\xff" * 24 or hdr == b"\x00" * 24:
                    ffs_off += 8
                    continue
                fguid = guid_le(hdr[:16])
                ftype = hdr[18]
                fattr = hdr[19]
                fsize = hdr[20] | (hdr[21] << 8) | (hdr[22] << 16)
                fhl = 24
                if fattr & 0x01:
                    if ffs_off + 32 > fv_end:
                        break
                    fsize = struct.unpack_from("<Q", b, ffs_off + 24)[0]
                    fhl = 32
                if fsize < fhl or ffs_off + fsize > fv_end:
                    break
                if ftype != 0xF0:
                    body = b[ffs_off + fhl:ffs_off + fsize]
                    secs = parse_sections(body, _collect, w) if ftype != 0x01 else [(0x19, body)]
                    ui = next((s[1].decode("utf-16le", "ignore").rstrip("\x00")
                               for s in secs if s[0] == 0x15), "")
                    pdb = ""
                    for st, sb in secs:
                        if st in (0x10, 0x12):
                            m = re.search(rb"(?:RSDS.{20}|NB10.{12})([\x20-\x7e]{4,260})", sb)
                            if m:
                                pdb = m.group(1).decode("ascii", "ignore")
                                break
                    entries.append({
                        "where": w, "guid": fguid, "ftype": FTYPES.get(ftype, f"0x{ftype:02x}"),
                        "ui": ui, "pdb": pdb, "sections": secs,
                    })
                ffs_off = align(ffs_off + fsize, 8)
            break
        return

    _collect(buf, where)
    return entries


def rawfile_name_from_guids() -> dict[str, str]:
    mapping: dict[str, str] = {}
    for inc in (ROOT / "src_overlay" / "Platforms").rglob("DXE.inc"):
        text = inc.read_text(encoding="utf-8", errors="ignore")
        for m in re.finditer(r"FILE\s+FREEFORM\s*=\s*([0-9A-Fa-f-]{36})\s*\{[^}]*?Binaries/RawFiles/([^\s}]+)", text, re.S):
            mapping.setdefault(m.group(1).lower(), m.group(2))
    return mapping


def reference_dxe_hashes() -> dict[str, dict[str, str]]:
    """Map driver name -> {device_spec: sha256} from already-onboarded devices."""
    refs: dict[str, dict[str, str]] = {}
    for efi in (ROOT / "src_overlay" / "Platforms").rglob("*.efi"):
        parts = efi.parts
        if "Device" not in parts or "Binaries" not in parts:
            continue
        dev_idx = parts.index("Device")
        device = parts[dev_idx + 1]
        package = parts[dev_idx - 1]
        spec = ("sm8475" if package == "WaipioPkg" else "sm8750") + "/" + device
        driver = efi.stem
        refs.setdefault(driver, {})[spec] = sha256(efi.read_bytes())
    return refs


def driver_name(entry: dict) -> str:
    pdb = entry.get("pdb", "").replace("\\", "/")
    # OEM PDB names are often shortened (e.g. SPMI.dll for SPMIDxe). Prefer the
    # module directory from the PDB path when it names a known critical driver.
    m = re.search(r"/(?:Drivers|Application|Library)/([^/]+)/", pdb)
    if m and m.group(1) in CRITICAL_DXES:
        return m.group(1)
    for cand in (entry.get("pdb", ""), entry.get("ui", "")):
        stem = Path(cand.replace("\\", "/")).stem
        if stem:
            return stem
    return entry["guid"]


def survey_uefi(path: Path, out_dir: Path) -> dict:
    entries = parse_fvs(path.read_bytes())
    dxe_dir = out_dir / "dxe"
    raw_dir = out_dir / "rawfiles"
    dxe_dir.mkdir(parents=True, exist_ok=True)
    raw_dir.mkdir(parents=True, exist_ok=True)
    guid_names = rawfile_name_from_guids()
    refs = reference_dxe_hashes()

    drivers: dict[str, dict] = {}
    rawfiles: dict[str, dict] = {}
    apriori: list[str] = []

    for e in entries:
        name = driver_name(e)
        for st, sb in e["sections"]:
            if st in (0x10, 0x12) and name in CRITICAL_DXES:
                key = f"{name}__{e['guid'][:8]}"
                (dxe_dir / f"{key}.efi").write_bytes(sb)
                matches = [spec for spec, h in refs.get(name, {}).items() if h == sha256(sb)]
                drivers[key] = {
                    "driver": name, "guid": e["guid"], "where": e["where"],
                    "size": len(sb), "sha256": sha256(sb),
                    "exact_match_in_repo": matches,
                    "offset_reusable_if_exact_match": bool(matches),
                    "extracted": f"dxe/{key}.efi",
                }
            elif e["guid"] == GUID_APRIORI and st == 0x19:
                apriori = [guid_le(sb[i:i + 16]) for i in range(0, len(sb) - 15, 16)]
            elif e["ftype"] == "FREEFORM" and st in (0x18, 0x19):
                payload = sb[16:] if st == 0x18 else sb
                fname = guid_names.get(e["guid"])
                if fname is None:
                    if b"<Panel" in payload or b"HorizontalActive" in payload:
                        m = re.search(rb'PanelName\s*=\s*"([^"]+)"', payload)
                        fname = f"Panel_{m.group(1).decode('ascii','replace') if m else e['guid'][:8]}.xml"
                    elif payload.startswith(b"BM"):
                        fname = f"logo1_{e['guid'][:8]}.bmp"
                    elif payload.startswith(b"<?xml") or payload.startswith(b"<"):
                        fname = f"raw_{e['guid'][:8]}.xml"
                    elif all(32 <= c < 127 or c in (9, 10, 13) for c in payload[:64]):
                        fname = f"raw_{e['guid'][:8]}.cfg"
                    else:
                        continue
                safe = Path(fname).name
                (raw_dir / safe).write_bytes(payload)
                rawfiles[safe] = {
                    "guid": e["guid"], "size": len(payload), "sha256": sha256(payload),
                    "extracted": f"rawfiles/{safe}",
                }
    return {
        "source": str(path),
        "ffs_entry_count": len(entries),
        "critical_dxes": drivers,
        "rawfiles": rawfiles,
        "apriori_guids": apriori,
    }


# ---------------------------------------------------------------------------
# GPT4 parser
# ---------------------------------------------------------------------------

def survey_gpt4(path: Path) -> dict:
    blob = path.read_bytes()
    hdr_off = blob.find(b"EFI PART", 0, 65536)
    if hdr_off < 0:
        return {"source": str(path), "error": "EFI PART header not found"}
    hdr_lba = hdr_off // 512
    num_entries, entry_size = struct.unpack_from("<II", blob, hdr_off + 80)
    part_entry_lba = struct.unpack_from("<Q", blob, hdr_off + 72)[0]
    first_lba = struct.unpack_from("<Q", blob, hdr_off + 40)[0]
    last_usable_lba = struct.unpack_from("<Q", blob, hdr_off + 48)[0]
    backup_lba = struct.unpack_from("<Q", blob, hdr_off + 32)[0]

    # Some Qualcomm UFS layouts place the GPT header at LBA 8 and the entry
    # array at LBA 16 rather than part_entry_lba; locate the first plausible
    # entry array after the header instead of assuming normal LBA adjacency.
    entries_base = None
    normal_base = (part_entry_lba - (hdr_lba - 1)) * 512
    candidates = [normal_base] if normal_base >= 0 else []
    candidates += [(lba * 512) for lba in range(hdr_lba + 1, hdr_lba + 17)]
    for base in candidates:
        if base + entry_size > len(blob):
            continue
        rec = blob[base:base + entry_size]
        name_preview = rec[56:128].decode("utf-16le", "ignore").rstrip("\x00")
        if (rec[:16] != b"\x00" * 16 and rec[32:40] != b"\x00" * 8
                and re.fullmatch(r"[A-Za-z0-9_.-]{2,72}", name_preview)):
            entries_base = base
            break
    if entries_base is None:
        return {"source": str(path), "error": "GPT entry array not found"}
    entries = []
    for i in range(num_entries):
        off = entries_base + i * entry_size
        if off + 128 > len(blob):
            break
        rec = blob[off:off + 128]
        if rec[:16] == b"\x00" * 16:
            continue
        name = rec[56:128].decode("utf-16le", "ignore").rstrip("\x00")
        flba, llba = struct.unpack_from("<QQ", rec, 32)
        attrs = struct.unpack_from("<Q", rec, 48)[0]
        entries.append({"name": name, "first_lba": flba, "last_lba": llba,
                        "sectors": llba - flba + 1, "attributes": f"0x{attrs:016X}"})
    names = {e["name"] for e in entries}
    return {
        "source": str(path),
        "first_lba": first_lba, "last_usable_lba": last_usable_lba,
        "backup_lba": backup_lba, "num_entries": num_entries,
        "has_efisp": "efisp" in names,
        "has_vbmeta_a": "vbmeta_a" in names,
        "has_pvmfw": "pvmfw_a" in names or "pvmfw_b" in names,
        "has_oplus_reserve": sorted(n for n in names if "oplus" in n.lower() or "reserve" in n.lower()),
        "partitions": entries,
    }


PATCH_TODO = [
    ("ClockDxe", "SM8750: 跳过 Clock_DriverInit 末尾 disp_cesta 重初始化循环，保留 ABL 显示投票"),
    ("SPMIDxe", "拦截 ExitBootServices 回调与 SPMI 写保护/二次初始化入口 -> mov w0,#0; ret"),
    ("QcomWDogDxe", "跳过 Post-ABL 二次看门狗初始化 -> mov w0,#0; ret"),
    ("UFSDxe", "保留 ABL UFS 状态、跳过二次 IOMMU/复位与 ExitBootServices 去初始化"),
    ("UsbConfigDxe", "跳过二次 USB IOMMU 绑定与 ExitBootServices 关闭 USB0 分支"),
    ("PmicDxe", "拦截 pm_post_pmic_initialization 与 SPMI 长写包装；核对 pm_chg_get_vbatt 只读跳板"),
    ("QcomChargerDxeLA", "温度 ADC 恒定 25°C / BATT_ID 默认阻值 / 项目类型桩；注意电池安全警告"),
    ("TzDxeLA", "非 NO_AVB 关键：跳过 cmnlib/uefisecapp/Keymaster TA 自动加载，保留 Qseecom 注册"),
    ("EXFG", "若存在外置电量计：跳过 cp_i2c_init 电荷泵写初始化，仅只读 I2C 遥测"),
]


def build_report(firmware_dir: Path, out_dir: Path) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    files = find_firmware_files(firmware_dir)
    report: dict = {"firmware_dir": str(firmware_dir), "files": {k: str(v) for k, v in files.items()}}
    if "xbl_config" in files:
        report["xbl_config"] = survey_xbl_config(files["xbl_config"])
    if "vendor_boot" in files:
        report["vendor_boot_dtb"] = survey_vendor_boot_dtb(files["vendor_boot"])
    if "boot" in files:
        report["boot_img"] = survey_boot_img(files["boot"])
    if "init_boot" in files:
        report["init_boot_img"] = survey_boot_img(files["init_boot"])
    if "uefi" in files:
        report["uefi"] = survey_uefi(files["uefi"], out_dir)
    if "gpt_main4" in files:
        report["gpt_main4"] = survey_gpt4(files["gpt_main4"])

    # Route decision hints (read-only, never assumes success)
    gpt = report.get("gpt_main4", {})
    report["route_hints"] = {
        "efisp_partition_present": gpt.get("has_efisp"),
        "gbL_canoe_8e5_route_applicable": False,
        "gbL_note": "GBL Root Canoe 仅适用于 SM8850/SM8845 且需 GBL 漏洞；SM8750(Pakala) 不可直接套用。",
        "vbmeta_a_present": gpt.get("has_vbmeta_a"),
        "pvmfw_present": gpt.get("has_pvmfw"),
        "no_avb_green_locked_requires": "移除 vbmeta_a 且原厂 ABL 允许以 NO_AVB 移交；否则只能 AVB2 透传(orange)，无法 green/locked。",
        "remaining_manual_reverse_engineering": [
            {"driver": d, "task": t} for d, t in PATCH_TODO
        ],
    }
    (out_dir / "firmware_survey.json").write_text(
        json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n"
    )
    return report


def write_markdown(report: dict, out_dir: Path) -> None:
    lines = ["# 目标机原厂固件只读勘察报告", "", "本报告仅来自离线固件分析，未对设备做任何写入。", ""]
    lines.append("## 识别到的固件文件")
    for k, v in report.get("files", {}).items():
        lines.append(f"- `{k}`: `{v}`")
    lines.append("")
    if "boot_img" in report:
        b = report["boot_img"]
        lines.append(f"## boot.img：v{b.get('header_version')}，pagesize={b.get('page_size')}，OS={b.get('os_version')} / {b.get('os_patch_level')}")
        lines.append("")
    if "xbl_config" in report:
        x = report["xbl_config"]
        lines.append("## xbl_config 内存/寄存器映射")
        for r in x.get("regions", []):
            if r.get("kind") == "MEM":
                lines.append(f"- `{r['label']}`: `{r.get('address')}` + `{r.get('length')}`")
        lines.append(f"- DloadCookieAddr 候选: `{x.get('dload_cookie_candidate')}`")
        lines.append("")
    if "vendor_boot_dtb" in report:
        lines.append("## vendor_boot DTB /reserved-memory（核对 DXE Heap 冲突）")
        for r in report["vendor_boot_dtb"].get("reserved_memory", []):
            lines.append(f"- `{r['node']}`: `{r.get('address')}` + `{r.get('length')}`" + (" [no-map]" if "no-map" in r else ""))
        lines.append("")
    if "gpt_main4" in report:
        g = report["gpt_main4"]
        lines.append("## LUN4 GPT4 关键分区几何")
        lines.append(f"- `efisp`: {'存在' if g.get('has_efisp') else '不存在'}；`vbmeta_a`: {'存在' if g.get('has_vbmeta_a') else '不存在'}；`pvmfw`: {'存在' if g.get('has_pvmfw') else '不存在'}")
        for p in g.get("partitions", []):
            if p["name"] in ("vbmeta_a", "vbmeta_b", "pvmfw_a", "pvmfw_b", "boot_a", "init_boot_a", "efisp"):
                lines.append(f"- `{p['name']}`: LBA {p['first_lba']}..{p['last_lba']} ({p['sectors']} sectors)")
        lines.append("")
    if "uefi" in report:
        u = report["uefi"]
        lines.append(f"## uefi.elf：{u.get('ffs_entry_count')} 个 FFS 模块，{len(u.get('critical_dxes', {}))} 个关键 DXE，{len(u.get('rawfiles', {}))} 个 RawFile")
        for k, d in u.get("critical_dxes", {}).items():
            match = ", ".join(d["exact_match_in_repo"]) or "无完全一致指纹 -> 必须重新逆向偏移"
            lines.append(f"- `{k}` (`{d['guid']}`): SHA256 `{d['sha256'][:16]}…`，仓库匹配: {match}")
        lines.append("")
    hints = report.get("route_hints", {})
    lines.append("## 路线判定与待办")
    lines.append(f"- {hints.get('gbL_note', '')}")
    lines.append(f"- {hints.get('no_avb_green_locked_requires', '')}")
    lines.append("- 以下 DXE 补丁偏移必须由目标机原厂二进制逐项逆向，并用 `.reloc` 冲突校验 + `verify_rebuilt_images.py` 断言：")
    for item in hints.get("remaining_manual_reverse_engineering", []):
        lines.append(f"  - `{item['driver']}`: {item['task']}")
    lines.append("")
    (out_dir / "firmware_survey.md").write_text("\n".join(lines), encoding="utf-8", newline="\n")


def self_test() -> None:
    # Minimal synthetic DTB + GPT sanity check
    assert align(5, 4) == 8
    assert guid_le(bytes.fromhex("0102030405060708090a0b0c0d0e0f10")) == "04030201-0605-0807-090a-0b0c0d0e0f10"
    assert survey_boot_img(Path(__file__))["error"] == "invalid ANDROID! magic"
    import tempfile
    with tempfile.NamedTemporaryFile(delete=False) as tf:
        tf.write(b"x" * 100)
        tmp = Path(tf.name)
    try:
        assert survey_gpt4(tmp)["error"] == "EFI PART header not found"
    finally:
        tmp.unlink()
    print("analyze_target_firmware self-test: OK")


def main() -> int:
    ap = argparse.ArgumentParser(description="Read-only stock firmware survey for PABL-FB device adaptation")
    ap.add_argument("--firmware-dir", help="Directory containing stock firmware images")
    ap.add_argument("--out", help="Output directory for survey report and extracted DXE/RawFiles")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        self_test()
        return 0
    if not args.firmware_dir or not args.out:
        ap.error("Provide --firmware-dir and --out (or --self-test)")
    fw = Path(args.firmware_dir)
    if not fw.is_dir():
        ap.error(f"Firmware directory not found: {fw}")
    report = build_report(fw, Path(args.out))
    write_markdown(report, Path(args.out))
    print(f"Survey written to {args.out}/firmware_survey.{{json,md}}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
