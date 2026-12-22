#!/usr/bin/env bash
# Read-only partition dump over adb. NEVER writes to the device.
# Requires root access on the device (ADB Root / shell root enabled in root manager).
# Usage (from workspace root): bash scripts/read_only_dump.sh [output_dir]

set -euo pipefail

ADB="${ADB:-./tools/platform-tools/adb.exe}"
OUT="${1:-./firmware_dump}"
mkdir -p "$OUT"

"$ADB" devices | grep -q "device$" || { echo "ERROR: no authorized adb device" >&2; exit 1; }

"$ADB" shell 'su -c id' | grep -q 'uid=0' || {
  echo "ERROR: shell root not available; enable ADB Root in your root manager" >&2
  exit 1
}

PARTS=(
  uefi_a uefi_b
  xbl_config_a
  abl_a
  boot_a init_boot_a vendor_boot_a dtbo_a
  vbmeta_a vbmeta_system_a vbmeta_vendor_a
  pvmfw_a
  featenabler_a oplus_sec_a oplusstanvbk_a
)

for p in "${PARTS[@]}"; do
  echo "[read] $p"
  "$ADB" exec-out "su -c 'dd if=/dev/block/by-name/$p bs=1048576 2>/dev/null'" > "$OUT/$p.img"
  sz=$(stat -c %s "$OUT/$p.img" 2>/dev/null || wc -c < "$OUT/$p.img")
  if [ "$sz" -lt 4096 ]; then
    echo "ERROR: $p dump too small ($sz bytes), aborting" >&2
    exit 1
  fi
done

echo "[read] gpt_main4 (LUN4 /dev/block/sde LBA 0..63)"
"$ADB" exec-out "su -c 'dd if=/dev/block/sde bs=512 count=64 2>/dev/null'" > "$OUT/gpt_main4.bin"
sz=$(stat -c %s "$OUT/gpt_main4.bin" 2>/dev/null || wc -c < "$OUT/gpt_main4.bin")
[ "$sz" -eq 32768 ] || { echo "ERROR: gpt_main4 size $sz != 32768" >&2; exit 1; }

echo "READ-ONLY DUMP COMPLETE: $OUT"
