/*
 * Copyright (c) 2009, Google Inc.
 * All rights reserved.
 *
 * Copyright (c) 2009-2021, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of The Linux Foundation nor
 *       the names of its contributors may be used to endorse or promote
 *       products derived from this software without specific prior written
 *       permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NON-INFRINGEMENT ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 * ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

 /*
 * Changes from Qualcomm Innovation Center are provided under the following license:
 *
 * Copyright (c) 2022-2025 Qualcomm Innovation Center, Inc. All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted (subject to the limitations in the
 *  disclaimer below) provided that the following conditions are met:
 *
 *      * Redistributions of source code must retain the above copyright
 *        notice, this list of conditions and the following disclaimer.
 *
 *      * Redistributions in binary form must reproduce the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer in the documentation and/or other materials provided
 *        with the distribution.
 *
 *      * Neither the name of Qualcomm Innovation Center, Inc. nor the names of its
 *        contributors may be used to endorse or promote products derived
 *        from this software without specific prior written permission.
 *
 *  NO EXPRESS OR IMPLIED LICENSES TO ANY PARTY'S PATENT RIGHTS ARE
 *  GRANTED BY THIS LICENSE. THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT
 *  HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
 *   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 *  IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 *  ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 *  GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
 *  IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *  OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 *  IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/ShutdownServices.h>
#include <Library/VerifiedBootMenu.h>
#include <Library/HypervisorMvCalls.h>
#include <Library/Rtic.h>
#include <Protocol/EFIMdtp.h>
#include <Protocol/EFIScmModeSwitch.h>
#include <Protocol/EFIRmVm.h>
#include <Library/FastbootMenu.h>
#include <libufdt_sysdeps.h>
#include <FastbootLib/FastbootCmds.h>
#include "AutoGen.h"
#include "BootImage.h"
#include "BootLinux.h"
#include <Library/ArmLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryMapHelperLib.h>
#include "BootStats.h"
#include "UpdateDeviceTree.h"
#include "Board.h"
#include <Protocol/EFIPlatformInfoTypes.h>
#include "libfdt.h"
#include "Bootconfig.h"
#include <ufdt_overlay.h>
#include <Library/OemPlatformLib.h>
#include <Library/PcdLib.h>
#include "NoAvbPreInitBlob.h"

extern BOOLEAN
GetNoAvbProvisionedVbmetaDigest (
  OUT UINT8  *OutDigest32,
  OUT UINT32 *OutVbmetaSize
  );

#ifndef DISABLE_KERNEL_PROTOCOL
#include <Protocol/EFIKernelInterface.h>
#endif

#define HLOS_VMID   3
#define RM_VMID     255
#define PVMFW_CONFIG_MAX_BLOBS 2

STATIC QCOM_SCM_MODE_SWITCH_PROTOCOL *pQcomScmModeSwitchProtocol = NULL;
STATIC BOOLEAN BootDevImage;
STATIC BOOLEAN RecoveryHasNoKernel = FALSE;
RamPartitionEntry UpdatedRamPartitions[NUM_NOMAP_REGIONS];
UINT32 NumUpdPartitions;
BOOLEAN UpdRamPartitionsAvail = FALSE;

STATIC BOOLEAN mStockAblProbed = FALSE;
STATIC UINT64 mStockAblFdtAddr = 0;
STATIC CHAR8 *mStockAblCmdLine = NULL;
STATIC CHAR8 *mStockAblBootConfig = NULL;
STATIC UINT32 mStockAblBootConfigLen = 0;
STATIC VOID *mStockAblFdtBlob = NULL;
STATIC UINT32 mStockAblFdtSize = 0;
STATIC UINT64 mStockAblFdtPreloadedAt = 0;
STATIC UINT32 mStockAblInitrdPropLen = 8;

STATIC BOOLEAN
IsRangeInMappedArea (
  IN UINT64 Addr,
  IN UINT64 Len
  )
{
  CONST CHAR8 *CONST Areas[] = { "Kernel", "DXE Heap", "RSRV0" };
  ARM_MEMORY_REGION_DESCRIPTOR_EX Region;
  UINT64 End;
  UINTN Idx;

  if (Addr == 0 || Len == 0) {
    return FALSE;
  }
  End = Addr + Len;
  if (End < Addr) {
    return FALSE;
  }

  for (Idx = 0; Idx < ARRAY_SIZE (Areas); Idx++) {
    if (!EFI_ERROR (LocateMemoryMapAreaByName ((CHAR8 *)Areas[Idx], &Region)) &&
        Region.Length > 0 &&
        Addr >= Region.Address &&
        End <= (Region.Address + Region.Length)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC VOID
DebugPrintLongString (
  IN CONST CHAR8 *Prefix,
  IN CONST CHAR8 *Str
  )
{
  UINTN Len;
  UINTN Offset = 0;
  UINT32 ChunkIdx = 0;
  CHAR8 Chunk[161];

  if (Prefix == NULL || Str == NULL) {
    return;
  }

  Len = AsciiStrLen (Str);
  if (Len == 0) {
    DEBUG ((EFI_D_WARN, "%a[0]: <empty>\n", Prefix));
    return;
  }

  while (Offset < Len) {
    UINTN CopyLen = Len - Offset;
    if (CopyLen > 160) {
      CopyLen = 160;
    }
    CopyMem (Chunk, Str + Offset, CopyLen);
    Chunk[CopyLen] = '\0';
    DEBUG ((EFI_D_WARN, "%a[%u]: %a\n", Prefix, ChunkIdx, Chunk));
    Offset += CopyLen;
    ChunkIdx++;
  }
}

STATIC BOOLEAN
ReadFdtAddressProp (
  IN  CONST VOID *Fdt,
  IN  INT32 NodeOffset,
  IN  CONST CHAR8 *PropName,
  OUT UINT64 *OutAddr
  )
{
  CONST VOID *Prop;
  INT32 PropLen = 0;

  if (Fdt == NULL || PropName == NULL || OutAddr == NULL) {
    return FALSE;
  }

  Prop = fdt_getprop (Fdt, NodeOffset, PropName, &PropLen);
  if (Prop == NULL) {
    return FALSE;
  }

  if (PropLen == sizeof (UINT32)) {
    UINT32 Val32 = 0;
    CopyMem (&Val32, Prop, sizeof (Val32));
    *OutAddr = (UINT64)fdt32_to_cpu (Val32);
    return TRUE;
  }

  if (PropLen == sizeof (UINT64)) {
    UINT64 Val64 = 0;
    CopyMem (&Val64, Prop, sizeof (Val64));
    *OutAddr = fdt64_to_cpu (Val64);
    return TRUE;
  }

  return FALSE;
}

VOID
CaptureStockAblHandoff (
  VOID
  )
{
  EFI_HOB_GUID_TYPE *GuidHob;
  UINT64 FdtAddr = 0;
  CONST VOID *Fdt;
  UINT32 TotalSize;
  INT32 ChosenOff;
  CONST CHAR8 *BootArgsProp;
  INT32 BootArgsLen = 0;
  UINT64 InitrdStart = 0;
  UINT64 InitrdEnd = 0;

  if (mStockAblProbed) {
    return;
  }
  mStockAblProbed = TRUE;

  GuidHob = GetFirstGuidHob (&gPablAblFdtHobGuid);
  if (GuidHob == NULL || GET_GUID_HOB_DATA_SIZE (GuidHob) < sizeof (UINT64)) {
    DEBUG ((EFI_D_WARN, "StockABL: FDT HOB not found\n"));
    return;
  }

  CopyMem (&FdtAddr, GET_GUID_HOB_DATA (GuidHob), sizeof (FdtAddr));
  if ((FdtAddr & 0x7ULL) != 0 || !IsRangeInMappedArea (FdtAddr, 40)) {
    DEBUG ((EFI_D_WARN, "StockABL: invalid or unmapped FDT addr=0x%llx\n", FdtAddr));
    return;
  }

  Fdt = (CONST VOID *)(UINTN)FdtAddr;
  if (fdt_magic (Fdt) != FDT_MAGIC) {
    DEBUG ((EFI_D_WARN, "StockABL: bad FDT magic at 0x%llx (0x%08x)\n",
            FdtAddr, fdt_magic (Fdt)));
    return;
  }

  TotalSize = fdt_totalsize (Fdt);
  if (TotalSize < 40 || TotalSize > 0x00400000U ||
      !IsRangeInMappedArea (FdtAddr, (UINT64)TotalSize)) {
    DEBUG ((EFI_D_WARN, "StockABL: invalid FDT size=0x%x at 0x%llx\n",
            TotalSize, FdtAddr));
    return;
  }

  mStockAblFdtAddr = FdtAddr;
  if (mStockAblFdtBlob == NULL && TotalSize < DT_SIZE_2MB) {
    mStockAblFdtBlob = AllocatePool (TotalSize);
    if (mStockAblFdtBlob != NULL) {
      CopyMem (mStockAblFdtBlob, Fdt, TotalSize);
      mStockAblFdtSize = TotalSize;
    }
  }

  ChosenOff = fdt_path_offset (Fdt, "/chosen");
  if (ChosenOff < 0) {
    DEBUG ((EFI_D_WARN, "StockABL: FDT=0x%llx size=0x%x missing /chosen (%d)\n",
            FdtAddr, TotalSize, ChosenOff));
    return;
  }

  {
    INT32 InitrdPropLen = 0;
    if (fdt_getprop (Fdt, ChosenOff, "linux,initrd-start", &InitrdPropLen) != NULL &&
        (InitrdPropLen == 4 || InitrdPropLen == 8)) {
      mStockAblInitrdPropLen = (UINT32)InitrdPropLen;
    }
  }

  BootArgsProp = fdt_getprop (Fdt, ChosenOff, "bootargs", &BootArgsLen);
  if (BootArgsProp != NULL && BootArgsLen > 0) {
    UINTN CopyLen = (UINTN)BootArgsLen;
    if (CopyLen > 8191U) {
      CopyLen = 8191U;
    }
    mStockAblCmdLine = AllocateZeroPool (CopyLen + 1);
    if (mStockAblCmdLine != NULL) {
      CopyMem (mStockAblCmdLine, BootArgsProp, CopyLen);
      mStockAblCmdLine[CopyLen] = '\0';
      CopyLen = AsciiStrLen (mStockAblCmdLine);
      while (CopyLen > 0 &&
             (mStockAblCmdLine[CopyLen - 1] == ' ' ||
              mStockAblCmdLine[CopyLen - 1] == '\t' ||
              mStockAblCmdLine[CopyLen - 1] == '\r' ||
              mStockAblCmdLine[CopyLen - 1] == '\n')) {
        mStockAblCmdLine[CopyLen - 1] = '\0';
        CopyLen--;
      }
    }
  }

  if (ReadFdtAddressProp (Fdt, ChosenOff, "linux,initrd-start", &InitrdStart) &&
      ReadFdtAddressProp (Fdt, ChosenOff, "linux,initrd-end", &InitrdEnd) &&
      InitrdEnd > InitrdStart &&
      (InitrdEnd - InitrdStart) >= 20ULL &&
      IsRangeInMappedArea (InitrdStart, InitrdEnd - InitrdStart)) {
    CONST UINT8 *TrailerMagic = (CONST UINT8 *)(UINTN)(InitrdEnd - 12ULL);
    if (CompareMem (TrailerMagic, "#BOOTCONFIG\n", 12) == 0) {
      UINT32 BcSize = 0;
      UINT32 BcCsum = 0;
      CopyMem (&BcSize, (CONST VOID *)(UINTN)(InitrdEnd - 20ULL), sizeof (BcSize));
      CopyMem (&BcCsum, (CONST VOID *)(UINTN)(InitrdEnd - 16ULL), sizeof (BcCsum));
      if (BcSize > 0 &&
          BcSize <= 65536U &&
          (UINT64)BcSize <= (InitrdEnd - InitrdStart - 20ULL)) {
        CONST UINT8 *BcData = (CONST UINT8 *)(UINTN)(InitrdEnd - 20ULL - (UINT64)BcSize);
        UINT32 Sum = 0;
        UINT32 Iter;
        for (Iter = 0; Iter < BcSize; Iter++) {
          Sum += BcData[Iter];
        }
        if (Sum == BcCsum) {
          UINT32 ActualLen = BcSize;
          while (ActualLen > 0 && BcData[ActualLen - 1] == '\0') {
            ActualLen--;
          }
          if (ActualLen > 0) {
            mStockAblBootConfig = AllocateZeroPool (ActualLen + 1);
            if (mStockAblBootConfig != NULL) {
              CopyMem (mStockAblBootConfig, BcData, ActualLen);
              mStockAblBootConfig[ActualLen] = '\0';
              mStockAblBootConfigLen = ActualLen;
            }
          }
        } else {
          DEBUG ((EFI_D_WARN,
                  "StockABL: bootconfig csum mismatch (got=0x%x exp=0x%x)\n",
                  Sum, BcCsum));
        }
      }
    }
  }

  DEBUG ((EFI_D_WARN,
          "StockABL: FDT=0x%llx size=0x%x cmdline=%uB initrd=[0x%llx..0x%llx) bootconfig=%uB snapshot=%uB initrd-prop=%uB\n",
          FdtAddr,
          TotalSize,
          (UINT32)(mStockAblCmdLine != NULL ? AsciiStrLen (mStockAblCmdLine) : 0),
          InitrdStart,
          InitrdEnd,
          mStockAblBootConfigLen,
          mStockAblFdtSize,
          mStockAblInitrdPropLen));

  if (mStockAblCmdLine != NULL && mStockAblCmdLine[0] != '\0') {
    DebugPrintLongString ("StockABL cmdline", mStockAblCmdLine);
  }
  if (mStockAblBootConfig != NULL && mStockAblBootConfigLen > 0) {
    DebugPrintLongString ("StockABL bootconfig", mStockAblBootConfig);
  }
}

CONST CHAR8 *
GetStockAblCmdLine (
  VOID
  )
{
  return mStockAblCmdLine;
}

CONST CHAR8 *
GetStockAblBootConfig (
  OUT UINT32 *Len OPTIONAL
  )
{
  if (Len != NULL) {
    *Len = mStockAblBootConfigLen;
  }
  return mStockAblBootConfig;
}

UINT64
GetStockAblFdtAddr (
  VOID
  )
{
  return mStockAblFdtAddr;
}

BOOLEAN
HasStockAblFdt (
  VOID
  )
{
  return (mStockAblFdtBlob != NULL &&
          mStockAblFdtSize > 0 &&
          mStockAblFdtSize < DT_SIZE_2MB);
}

STATIC BOOLEAN
BootConfigHasKey (
  IN CONST CHAR8 *Blob,
  IN UINTN        BlobLen,
  IN CONST CHAR8 *Key
  )
{
  UINTN TargetKeyLen;
  UINTN Pos = 0;

  if (Blob == NULL || BlobLen == 0 || Key == NULL) {
    return FALSE;
  }
  TargetKeyLen = AsciiStrLen (Key);
  if (TargetKeyLen == 0) {
    return FALSE;
  }

  while (Pos < BlobLen) {
    UINTN LineEnd = Pos;
    UINTN Start;
    UINTN End;
    UINTN KeyLen = 0;

    while (LineEnd < BlobLen && Blob[LineEnd] != '\n' && Blob[LineEnd] != '\0') {
      LineEnd++;
    }

    Start = Pos;
    End = LineEnd;
    while (Start < End &&
           (Blob[Start] == ' ' || Blob[Start] == '\t' || Blob[Start] == '\r')) {
      Start++;
    }
    while (End > Start &&
           (Blob[End - 1] == ' ' || Blob[End - 1] == '\t' || Blob[End - 1] == '\r')) {
      End--;
    }

    if (End > Start && Blob[Start] != '#') {
      CONST CHAR8 *Line = Blob + Start;
      UINTN LineLen = End - Start;

      while (KeyLen < LineLen && Line[KeyLen] != '=' && Line[KeyLen] != ':') {
        KeyLen++;
      }
      if (KeyLen > 0 && KeyLen < LineLen) {
        while (KeyLen > 0 && (Line[KeyLen - 1] == ' ' || Line[KeyLen - 1] == '\t')) {
          KeyLen--;
        }
        if (KeyLen == TargetKeyLen && CompareMem (Line, Key, TargetKeyLen) == 0) {
          return TRUE;
        }
      }
    }

    if (LineEnd < BlobLen && Blob[LineEnd] == '\0') {
      break;
    }
    Pos = LineEnd + 1;
  }

  return FALSE;
}

STATIC BOOLEAN
BootConfigHasLine (
  IN CONST CHAR8 *Blob,
  IN UINTN        BlobLen,
  IN CONST CHAR8 *ExpectedLine
  )
{
  UINTN ExpectedLen;
  UINTN Pos = 0;

  if (Blob == NULL || BlobLen == 0 || ExpectedLine == NULL) {
    return FALSE;
  }
  ExpectedLen = AsciiStrLen (ExpectedLine);
  if (ExpectedLen == 0) {
    return FALSE;
  }

  while (Pos < BlobLen) {
    UINTN LineEnd = Pos;
    UINTN Start;
    UINTN End;

    while (LineEnd < BlobLen && Blob[LineEnd] != '\n' && Blob[LineEnd] != '\0') {
      LineEnd++;
    }

    Start = Pos;
    End = LineEnd;
    while (Start < End &&
           (Blob[Start] == ' ' || Blob[Start] == '\t' || Blob[Start] == '\r')) {
      Start++;
    }
    while (End > Start &&
           (Blob[End - 1] == ' ' || Blob[End - 1] == '\t' || Blob[End - 1] == '\r')) {
      End--;
    }

    if ((End - Start) == ExpectedLen &&
        CompareMem (Blob + Start, ExpectedLine, ExpectedLen) == 0) {
      return TRUE;
    }

    if (LineEnd < BlobLen && Blob[LineEnd] == '\0') {
      break;
    }
    Pos = LineEnd + 1;
  }

  return FALSE;
}

BOOLEAN
IsStockAblRecoveryHandoff (
  VOID
  )
{
  if (mStockAblBootConfig == NULL || mStockAblBootConfigLen == 0) {
    return FALSE;
  }

  if (BootConfigHasLine (mStockAblBootConfig, mStockAblBootConfigLen,
                         "androidboot.mode=charger") ||
      (mStockAblCmdLine != NULL &&
       AsciiStrStr (mStockAblCmdLine, "androidboot.mode=charger") != NULL)) {
    return FALSE;
  }

  if (BootConfigHasKey (mStockAblBootConfig, mStockAblBootConfigLen,
                        "androidboot.force_normal_boot") ||
      (mStockAblCmdLine != NULL &&
       AsciiStrStr (mStockAblCmdLine, "androidboot.force_normal_boot=") != NULL)) {
    return FALSE;
  }

  return TRUE;
}

BOOLEAN
IsStockAblUnlockedHandoff (
  VOID
  )
{
  if (mStockAblBootConfig != NULL && mStockAblBootConfigLen > 0) {
    if (BootConfigHasLine (mStockAblBootConfig, mStockAblBootConfigLen,
                           "androidboot.vbmeta.device_state=unlocked") ||
        BootConfigHasLine (mStockAblBootConfig, mStockAblBootConfigLen,
                           "androidboot.verifiedbootstate=orange")) {
      return TRUE;
    }
  }

  if (mStockAblCmdLine != NULL) {
    if (AsciiStrStr (mStockAblCmdLine, "androidboot.vbmeta.device_state=unlocked") != NULL ||
        AsciiStrStr (mStockAblCmdLine, "androidboot.verifiedbootstate=orange") != NULL) {
      return TRUE;
    }
  }

  return FALSE;
}

BOOLEAN
HasStockAblVerifiedBootHandoff (
  VOID
  )
{
  if (mStockAblBootConfig != NULL && mStockAblBootConfigLen > 0) {
    if (BootConfigHasKey (mStockAblBootConfig, mStockAblBootConfigLen,
                          "androidboot.verifiedbootstate")) {
      return TRUE;
    }
  }

  if (mStockAblCmdLine != NULL &&
      AsciiStrStr (mStockAblCmdLine, "androidboot.verifiedbootstate=") != NULL) {
    return TRUE;
  }

  return FALSE;
}

STATIC BOOLEAN
CmdlineHasToken (
  IN CONST CHAR8 *Cmdline,
  IN CONST CHAR8 *Token,
  IN UINTN TokenLen
  )
{
  CONST CHAR8 *Ptr = Cmdline;

  if (Cmdline == NULL || Token == NULL || TokenLen == 0) {
    return FALSE;
  }

  while (*Ptr != '\0') {
    CONST CHAR8 *WordStart;
    UINTN WordLen;

    while (*Ptr == ' ' || *Ptr == '\t' || *Ptr == '\r' || *Ptr == '\n') {
      Ptr++;
    }
    if (*Ptr == '\0') {
      break;
    }

    WordStart = Ptr;
    while (*Ptr != '\0' && *Ptr != ' ' && *Ptr != '\t' && *Ptr != '\r' && *Ptr != '\n') {
      Ptr++;
    }
    WordLen = (UINTN)(Ptr - WordStart);
    if (WordLen == TokenLen && CompareMem (WordStart, Token, TokenLen) == 0) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC VOID
AppendBootConfigLineIfUnique (
  IN OUT CHAR8       *Dst,
  IN     UINTN        DstMax,
  IN OUT UINTN       *CurLen,
  IN     CONST CHAR8 *Line,
  IN     UINTN        LineLen,
  IN     BOOLEAN      SkipForceNormalBoot
  )
{
  UINTN Start = 0;
  UINTN End = LineLen;
  UINTN KeyLen = 0;
  UINTN Pos = 0;

  if (Dst == NULL || CurLen == NULL || Line == NULL || DstMax == 0) {
    return;
  }

  while (Start < End &&
         (Line[Start] == ' ' || Line[Start] == '\t' ||
          Line[Start] == '\r' || Line[Start] == '\n')) {
    Start++;
  }
  while (End > Start &&
         (Line[End - 1] == ' ' || Line[End - 1] == '\t' ||
          Line[End - 1] == '\r' || Line[End - 1] == '\n')) {
    End--;
  }
  if (End <= Start || Line[Start] == '#') {
    return;
  }

  Line += Start;
  LineLen = End - Start;

  while (KeyLen < LineLen && Line[KeyLen] != '=' && Line[KeyLen] != ':') {
    KeyLen++;
  }
  if (KeyLen == 0 || KeyLen >= LineLen) {
    return;
  }
  while (KeyLen > 0 && (Line[KeyLen - 1] == ' ' || Line[KeyLen - 1] == '\t')) {
    KeyLen--;
  }
  if (KeyLen == 0) {
    return;
  }

  if (SkipForceNormalBoot &&
      KeyLen == AsciiStrLen ("androidboot.force_normal_boot") &&
      CompareMem (Line, "androidboot.force_normal_boot", KeyLen) == 0) {
    return;
  }

  while (Pos < *CurLen) {
    UINTN LineEnd = Pos;
    UINTN ExistKeyLen = 0;
    while (LineEnd < *CurLen && Dst[LineEnd] != '\n') {
      LineEnd++;
    }
    while (Pos + ExistKeyLen < LineEnd &&
           Dst[Pos + ExistKeyLen] != '=' &&
           Dst[Pos + ExistKeyLen] != ':') {
      ExistKeyLen++;
    }
    while (ExistKeyLen > 0 &&
           (Dst[Pos + ExistKeyLen - 1] == ' ' || Dst[Pos + ExistKeyLen - 1] == '\t')) {
      ExistKeyLen--;
    }
    if (ExistKeyLen == KeyLen && CompareMem (Dst + Pos, Line, KeyLen) == 0) {
      return;
    }
    Pos = (LineEnd < *CurLen) ? (LineEnd + 1) : *CurLen;
  }

  if (*CurLen + LineLen + 2 <= DstMax) {
    CopyMem (Dst + *CurLen, Line, LineLen);
    *CurLen += LineLen;
    Dst[*CurLen] = '\n';
    (*CurLen)++;
    Dst[*CurLen] = '\0';
  }
}

STATIC VOID
AppendBootConfigBlob (
  IN OUT CHAR8       *Dst,
  IN     UINTN        DstMax,
  IN OUT UINTN       *CurLen,
  IN     CONST CHAR8 *Blob,
  IN     UINTN        BlobLen,
  IN     BOOLEAN      SkipForceNormalBoot
  )
{
  UINTN Pos = 0;

  if (Blob == NULL || BlobLen == 0) {
    return;
  }

  while (Pos < BlobLen) {
    UINTN End = Pos;
    while (End < BlobLen && Blob[End] != '\n' && Blob[End] != '\0') {
      End++;
    }
    if (End > Pos) {
      AppendBootConfigLineIfUnique (Dst, DstMax, CurLen,
                                    Blob + Pos, End - Pos,
                                    SkipForceNormalBoot);
    }
    if (End < BlobLen && Blob[End] == '\0') {
      break;
    }
    Pos = End + 1;
  }
}

STATIC VOID
StripBootConfigKey (
  IN OUT CHAR8       *Buf,
  IN OUT UINTN       *Len,
  IN     CONST CHAR8 *Key
  )
{
  UINTN Pos = 0;
  UINTN Out = 0;
  UINTN KeyLen = AsciiStrLen (Key);

  if (Buf == NULL || Len == NULL || KeyLen == 0) {
    return;
  }
  while (Pos < *Len) {
    UINTN End = Pos;
    UINTN LineLen;
    UINTN KLen = 0;
    UINTN AddLen;

    while (End < *Len && Buf[End] != '\n') {
      End++;
    }
    LineLen = End - Pos;
    while (KLen < LineLen && Buf[Pos + KLen] != '=' &&
           Buf[Pos + KLen] != ':') {
      KLen++;
    }
    while (KLen > 0 && (Buf[Pos + KLen - 1] == ' ' ||
                        Buf[Pos + KLen - 1] == '\t')) {
      KLen--;
    }
    AddLen = LineLen + ((End < *Len) ? 1U : 0U);
    if (!(KLen == KeyLen && CompareMem (Buf + Pos, Key, KeyLen) == 0)) {
      if (Out != Pos) {
        CopyMem (Buf + Out, Buf + Pos, AddLen);
      }
      Out += AddLen;
    }
    Pos = (End < *Len) ? (End + 1) : *Len;
  }
  Buf[Out] = '\0';
  *Len = Out;
}

STATIC VOID
SetLinuxBootCpu (UINT32 BootCpu)
{
  EFI_STATUS Status;
  Status = gRT->SetVariable (L"DestinationCore",
      &gQcomTokenSpaceGuid,
      (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_NON_VOLATILE |
       EFI_VARIABLE_RUNTIME_ACCESS),
       sizeof (UINT32),
       (VOID*)(UINT32*)&BootCpu);

  if (Status != EFI_SUCCESS) {
       DEBUG ((EFI_D_ERROR, "Error: Failed to set Linux boot cpu:%d\n",
                BootCpu));
   } else if (Status == EFI_SUCCESS) {
       DEBUG ((EFI_D_INFO, "Switching to physical CPU:%d for Booting Linux\n",
                BootCpu));
   }

  return;
}

#ifdef TARGET_LINUX_BOOT_CPU_ID
BOOLEAN
BootCpuSelectionEnabled (VOID)
{
  return TRUE;
}
#else
BOOLEAN
BootCpuSelectionEnabled (VOID)
{
  return FALSE;
}
#endif

/* To set load addresses, callers should make sure to initialize the
 * BootParamlistPtr before calling this function */
UINT64 SetandGetLoadAddr (BootParamlist *BootParamlistPtr, AddrType Type)
{
  STATIC UINT64 KernelLoadAddr;
  STATIC UINT64 RamdiskLoadAddr;

  if (BootParamlistPtr) {
    KernelLoadAddr = BootParamlistPtr->KernelLoadAddr;
    RamdiskLoadAddr = BootParamlistPtr->RamdiskLoadAddr;
  } else {
    switch (Type) {
      case LOAD_ADDR_KERNEL:
        return KernelLoadAddr;
        break;
      case LOAD_ADDR_RAMDISK:
        return RamdiskLoadAddr;
        break;
      default:
        DEBUG ((EFI_D_ERROR, "Invalid Type to GetLoadAddr():%d\n",
                Type));
        break;
    }
  }

  return 0;
}

STATIC BOOLEAN
QueryBootParams (UINT64 *KernelLoadAddr, UINT64 *KernelSizeReserved)
{
  EFI_STATUS Status;
  EFI_STATUS SizeStatus;
  UINTN DataSize = 0;
  ARM_MEMORY_REGION_DESCRIPTOR_EX KernelMem;

  if (KernelLoadAddr == NULL || KernelSizeReserved == NULL) {
    return FALSE;
  }

  DataSize = sizeof (*KernelLoadAddr);
  Status = gRT->GetVariable ((CHAR16 *)L"KernelBaseAddr", &gQcomTokenSpaceGuid,
                          NULL, &DataSize, KernelLoadAddr);

  DataSize = sizeof (*KernelSizeReserved);
  SizeStatus = gRT->GetVariable ((CHAR16 *)L"KernelSize", &gQcomTokenSpaceGuid,
                              NULL, &DataSize, KernelSizeReserved);

  if (Status == EFI_SUCCESS && SizeStatus == EFI_SUCCESS) {
    return TRUE;
  }

  Status = LocateMemoryMapAreaByName ("Kernel", &KernelMem);
  if (!EFI_ERROR (Status) &&
      KernelMem.Address != 0 &&
      KernelMem.Length >= 0x04000000ULL) {
    *KernelLoadAddr = KernelMem.Address;
    *KernelSizeReserved = KernelMem.Length;
    gRT->SetVariable ((CHAR16 *)L"KernelBaseAddr",
                      &gQcomTokenSpaceGuid,
                      (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS),
                      sizeof (*KernelLoadAddr),
                      KernelLoadAddr);
    gRT->SetVariable ((CHAR16 *)L"KernelSize",
                      &gQcomTokenSpaceGuid,
                      (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS),
                      sizeof (*KernelSizeReserved),
                      KernelSizeReserved);
    DEBUG ((EFI_D_WARN,
            "QueryKernelMemoryRegion: using PlatformMemoryMap Kernel=0x%llx size=0x%llx\n",
            (UINT64)KernelMem.Address,
            (UINT64)KernelMem.Length));
    return TRUE;
  }

  return FALSE;
}

#ifdef ENABLE_EARLY_SERVICES
STATIC VOID
QueryEarlyServiceBootParams (UINT64 *KernelLoadAddr, UINT64 *KernelSizeReserved)
{
  *KernelLoadAddr = KERNEL_LOAD_ADDRESS;
  *KernelSizeReserved = KERNEL_SIZE_RESERVED;
  return;
}
#else
STATIC VOID
QueryEarlyServiceBootParams (UINT64 *KernelLoadAddr, UINT64 *KernelSizeReserved)
{
  *KernelLoadAddr = 0;
  *KernelSizeReserved = 0;
  return;
}
#endif

#ifdef PVMFW_BCC
STATIC BOOLEAN
QueryPvmFwParams (UINT64 *PvmFwLoadAddr, UINT64 *PvmFwSizeReserved)
{
  EFI_STATUS Status;
  EFI_STATUS SizeStatus;
  UINTN DataSize = 0;

  DataSize = sizeof (*PvmFwLoadAddr);
  Status = gRT->GetVariable ((CHAR16 *)L"PvmFwBaseAddr", &gQcomTokenSpaceGuid,
                          NULL, &DataSize, PvmFwLoadAddr);

  DataSize = sizeof (*PvmFwSizeReserved);
  SizeStatus = gRT->GetVariable ((CHAR16 *)L"PvmFwSize", &gQcomTokenSpaceGuid,
                              NULL, &DataSize, PvmFwSizeReserved);

  return (Status == EFI_SUCCESS &&
          SizeStatus == EFI_SUCCESS);
}
#endif

STATIC EFI_STATUS
UpdateBootParams (BootParamlist *BootParamlistPtr)
{
  UINT64 KernelSizeReserved;
  UINT64 KernelLoadAddr;
#ifdef PVMFW_BCC
  UINT64 PvmFwSizeReserved;
  UINT64 PvmFwLoadAddr;
#endif
  Kernel64Hdr *Kptr = NULL;
  UINT64 KernelLoadAddr_new = 0;
  UINT64 KernelSizeReserved_new = 0;

  if (BootParamlistPtr == NULL ) {
    DEBUG ((EFI_D_ERROR, "Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }
  QueryEarlyServiceBootParams (&KernelLoadAddr_new, &KernelSizeReserved_new);

  /* The three regions Kernel, Ramdisk and DT should be reserved in memory map
   * Query the kernel load address and size from UEFI core, if it's not
   * successful use the predefined load addresses */
  if (QueryBootParams (&KernelLoadAddr, &KernelSizeReserved)) {
    if (EarlyServicesEnabled ()) {
      BootParamlistPtr->KernelLoadAddr = KernelLoadAddr_new;
    } else {
      BootParamlistPtr->KernelLoadAddr = KernelLoadAddr;
    }
    if (BootParamlistPtr->BootingWith32BitKernel) {
      BootParamlistPtr->KernelLoadAddr += KERNEL_32BIT_LOAD_OFFSET;
    } else {
      Kptr = (Kernel64Hdr *) (BootParamlistPtr->ImageBuffer +
                                BootParamlistPtr->PageSize);
      if (!BootParamlistPtr->BootingWithGzipPkgKernel &&
          Kptr->ImageSize) {
          BootParamlistPtr->KernelLoadAddr += Kptr->TextOffset;
      } else {
        BootParamlistPtr->KernelLoadAddr += KERNEL_64BIT_LOAD_OFFSET;
      }
    }

    if (EarlyServicesEnabled ()) {
      BootParamlistPtr->KernelEndAddr =
          KernelLoadAddr_new + KernelSizeReserved_new;
    } else {
      BootParamlistPtr->KernelEndAddr = KernelLoadAddr + KernelSizeReserved;
    }
  } else {
    DEBUG ((EFI_D_VERBOSE, "QueryBootParams Failed: "));
    /* If Query of boot params fails, RamdiskEndAddress is end of the
    kernel buffer we have. Using same as size of total available buffer,
    for relocation of kernel */

    if (BootParamlistPtr->BootingWith32BitKernel) {
      /* For 32-bit Not all memory is accessible as defined by
         RamdiskEndAddress. Using pre-defined offset for backward
         compatability */
    if (EarlyServicesEnabled ()) {
      BootParamlistPtr->KernelLoadAddr =
            (EFI_PHYSICAL_ADDRESS) (KernelLoadAddr_new |
                                    PcdGet32 (KernelLoadAddress32));
    } else {
      BootParamlistPtr->KernelLoadAddr =
            (EFI_PHYSICAL_ADDRESS) (BootParamlistPtr->BaseMemory |
                                    PcdGet32 (KernelLoadAddress32));
    }
      KernelSizeReserved = PcdGet32 (RamdiskEndAddress32);
    } else {
      if (EarlyServicesEnabled ()) {
         BootParamlistPtr->KernelLoadAddr =
            (EFI_PHYSICAL_ADDRESS) (KernelLoadAddr_new |
                                    PcdGet32 (KernelLoadAddress));
      } else {
      BootParamlistPtr->KernelLoadAddr =
            (EFI_PHYSICAL_ADDRESS) (BootParamlistPtr->BaseMemory |
                                    PcdGet32 (KernelLoadAddress));
      }
      KernelSizeReserved = PcdGet32 (RamdiskEndAddress);
    }

    if (EarlyServicesEnabled ()) {
      BootParamlistPtr->KernelEndAddr = KernelLoadAddr_new +
                                       KernelSizeReserved;
    } else {
      BootParamlistPtr->KernelEndAddr = BootParamlistPtr->BaseMemory +
                                       KernelSizeReserved;
    }
    DEBUG ((EFI_D_VERBOSE, "calculating dynamic offsets\n"));
  }

  /* Allocate buffer for ramdisk and tags area, based on ramdisk actual size
     and DT maximum supported size. This allows best possible utilization
     of buffer for kernel relocation and take care of dynamic change in size
     of ramdisk. Add pagesize as a buffer space */
  {
    UINT64 ExtraBootconfigSpace = 0x800000ULL;
    if (BootParamlistPtr->VendorBootconfigSize > 0 || mStockAblBootConfigLen > 0) {
      ExtraBootconfigSpace += (UINT64)BootParamlistPtr->VendorBootconfigSize +
                              (UINT64)mStockAblBootConfigLen +
                              0x4000ULL;
    }
    BootParamlistPtr->RamdiskLoadAddr = (BootParamlistPtr->KernelEndAddr -
                              (LOCAL_ROUND_TO_PAGE (
                                            BootParamlistPtr->RamdiskSize +
                                            BootParamlistPtr->VendorRamdiskSize +
                                            BootParamlistPtr->RecoveryRamdiskSize +
                                            (UINT32)ExtraBootconfigSpace,
                               BootParamlistPtr->PageSize) +
                               BootParamlistPtr->PageSize));
  }
  BootParamlistPtr->DeviceTreeLoadAddr = (BootParamlistPtr->RamdiskLoadAddr -
                                          (DT_SIZE_2MB +
                                          BootParamlistPtr->PageSize));

  if (BootParamlistPtr->DeviceTreeLoadAddr <=
                      BootParamlistPtr->KernelLoadAddr) {
    DEBUG ((EFI_D_ERROR, "Not Enough space left to load kernel image\n"));
    return EFI_BUFFER_TOO_SMALL;
  }

#ifdef PVMFW_BCC
  if (QueryPvmFwParams (&PvmFwLoadAddr, &PvmFwSizeReserved)) {
    BootParamlistPtr->PvmFwLoadAddr = PvmFwLoadAddr;
    BootParamlistPtr->PvmFwSizeReserved = PvmFwSizeReserved;
  }
#endif

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
SwitchTo32bitModeBooting (UINT64 KernelLoadAddr, UINT64 DeviceTreeLoadAddr)
{
  EFI_STATUS Status;
  EFI_HLOS_BOOT_ARGS HlosBootArgs;

  SetMem ((VOID *)&HlosBootArgs, sizeof (HlosBootArgs), 0);
  HlosBootArgs.el1_x2 = DeviceTreeLoadAddr;
  /* Write 0 into el1_x4 to switch to 32bit mode */
  HlosBootArgs.el1_x4 = 0;
  HlosBootArgs.el1_elr = KernelLoadAddr;
  Status = pQcomScmModeSwitchProtocol->SwitchTo32bitMode (HlosBootArgs);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ERROR: Failed to switch to 32 bit mode.Status= %r\n",
            Status));
    return Status;
  }
  /*Return Unsupported if the execution ever reaches here*/
  return EFI_NOT_STARTED;
}

STATIC EFI_STATUS
UpdateKernelModeAndPkg (BootParamlist *BootParamlistPtr)
{
  Kernel64Hdr *Kptr = NULL;

  if (BootParamlistPtr == NULL ) {
    DEBUG ((EFI_D_ERROR, "Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  BootParamlistPtr->BootingWith32BitKernel = FALSE;
  Kptr = (Kernel64Hdr *) (BootParamlistPtr->ImageBuffer +
                            BootParamlistPtr->PageSize);

  if (is_gzip_package ((BootParamlistPtr->ImageBuffer +
                 BootParamlistPtr->PageSize), BootParamlistPtr->KernelSize)) {
      BootParamlistPtr->BootingWithGzipPkgKernel = TRUE;
  }
  else {
    if (!AsciiStrnCmp ((CHAR8 *) Kptr, PATCHED_KERNEL_MAGIC,
                       sizeof (PATCHED_KERNEL_MAGIC) - 1)) {
      BootParamlistPtr->BootingWithPatchedKernel = TRUE;
      Kptr = (struct kernel64_hdr *)((VOID *)Kptr +
                                     PATCHED_KERNEL_HEADER_SIZE);
    }

    if (Kptr->magic_64 != KERNEL64_HDR_MAGIC) {
      BootParamlistPtr->BootingWith32BitKernel = TRUE;
    }
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
CheckMDTPStatus (CHAR16 *PartitionName, BootInfo *Info)
{
  EFI_STATUS Status = EFI_SUCCESS;
  BOOLEAN MdtpActive = FALSE;
  CHAR8 StrPartition[MAX_GPT_NAME_SIZE];
  CHAR8 PartitionNameAscii[MAX_GPT_NAME_SIZE];
  UINT32 PartitionNameLen;
  QCOM_MDTP_PROTOCOL *MdtpProtocol;
  MDTP_VB_EXTERNAL_PARTITION ExternalPartition;

  SetMem ((VOID *)StrPartition, MAX_GPT_NAME_SIZE, 0);
  SetMem ((VOID *)PartitionNameAscii, MAX_GPT_NAME_SIZE, 0);

  if (FixedPcdGetBool (EnableMdtpSupport)) {
    Status = IsMdtpActive (&MdtpActive);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Failed to get activation state for MDTP, "
                           "Status=%r. Considering MDTP as active and "
                           "continuing \n",
              Status));

    if (Status != EFI_NOT_FOUND) {
      MdtpActive = TRUE;
    }
  }

    if (MdtpActive) {
      /* If MDTP is Active and Dm-Verity Mode is not Enforcing, Block */
      if (!IsEnforcing ()) {
        DEBUG ((EFI_D_ERROR,
                "ERROR: MDTP is active and verity mode is not enforcing \n"));
        return EFI_NOT_STARTED;
      }
      /* If MDTP is Active and Device is in unlocked State, Block */
      if (IsUnlocked ()) {
        DEBUG ((EFI_D_ERROR,
                "ERROR: MDTP is active and DEVICE is unlocked \n"));
        return EFI_NOT_STARTED;
      }
    }
  }

  UnicodeStrToAsciiStrS (PartitionName, PartitionNameAscii, MAX_GPT_NAME_SIZE);
  PartitionNameLen = AsciiStrLen (PartitionNameAscii);
  if (Info->MultiSlotBoot)
    PartitionNameLen -= (MAX_SLOT_SUFFIX_SZ - 1);
  AsciiStrnCpyS (StrPartition, MAX_GPT_NAME_SIZE, "/", AsciiStrLen ("/"));
  AsciiStrnCatS (StrPartition, MAX_GPT_NAME_SIZE, PartitionNameAscii,
                 PartitionNameLen);

  if (FixedPcdGetBool (EnableMdtpSupport)) {
    Status = gBS->LocateProtocol (&gQcomMdtpProtocolGuid, NULL,
                                  (VOID **)&MdtpProtocol);

    if (Status != EFI_NOT_FOUND) {
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "Failed in locating MDTP protocol, Status=%r\n",
                Status));
        return Status;
      }

      AsciiStrnCpyS (ExternalPartition.PartitionName, MAX_PARTITION_NAME_LEN,
                     StrPartition, AsciiStrLen (StrPartition));
      Status = MdtpProtocol->MdtpBootState (MdtpProtocol, &ExternalPartition);

      if (EFI_ERROR (Status)) {
        /* MdtpVerify should always handle errors internally, so when returned
         * back to the caller,
         * the return value is expected to be success only.
         * Therfore, we don't expect any error status here. */
        DEBUG ((EFI_D_ERROR, "MDTP verification failed, Status=%r\n", Status));
        return Status;
      }
    }

    else
      DEBUG (
          (EFI_D_ERROR, "Failed to locate MDTP protocol, Status=%r\n", Status));
  }

  return Status;
}

STATIC EFI_STATUS
ApplyOverlay (BootParamlist *BootParamlistPtr,
              VOID *AppendedDtHdr,
              struct fdt_entry_node *DtsList)
{
  VOID *FinalDtbHdr = AppendedDtHdr;
  VOID *TmpDtbHdr = NULL;
  UINT64 ApplyDTStartTime = GetTimerCountms ();

  if (BootParamlistPtr == NULL ||
      AppendedDtHdr == NULL) {
    DEBUG ((EFI_D_ERROR, "ApplyOverlay: Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }
  if (DtsList == NULL) {
    DEBUG ((EFI_D_VERBOSE, "ApplyOverlay: Overlay DT is NULL\n"));
    goto out;
  }

  if (!pre_overlay_malloc ()) {
    DEBUG ((EFI_D_ERROR,
           "ApplyOverlay: Unable to Allocate Pre Buffer for Overlay\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  TmpDtbHdr = ufdt_install_blob (AppendedDtHdr, fdt_totalsize (AppendedDtHdr));
  if (!TmpDtbHdr) {
    DEBUG ((EFI_D_ERROR, "ApplyOverlay: Install blob failed\n"));
    return EFI_NOT_FOUND;
  }

  FinalDtbHdr = ufdt_apply_multi_overlay (TmpDtbHdr,
                                    fdt_totalsize (TmpDtbHdr),
                                    DtsList);
  DeleteDtList (&DtsList);
  if (!FinalDtbHdr) {
    DEBUG ((EFI_D_ERROR, "ApplyOverlay: ufdt apply overlay failed\n"));
    return EFI_NOT_FOUND;
  }

out:
  if ((BootParamlistPtr->RamdiskLoadAddr -
       BootParamlistPtr->DeviceTreeLoadAddr) <
            fdt_totalsize (FinalDtbHdr)) {
    DEBUG ((EFI_D_ERROR,
           "ApplyOverlay: After overlay DTB size exceeded than supported\n"));
    return EFI_UNSUPPORTED;
  }
  /* If DeviceTreeLoadAddr == AppendedDtHdr
     CopyMem will not copy Source Buffer to Destination Buffer
     and return Destination BUffer.
  */
  gBS->CopyMem ((VOID *)BootParamlistPtr->DeviceTreeLoadAddr,
                FinalDtbHdr,
                fdt_totalsize (FinalDtbHdr));
  post_overlay_free ();
  DEBUG ((EFI_D_INFO, "Apply Overlay total time: %lu ms \n",
        GetTimerCountms () - ApplyDTStartTime));
  return EFI_SUCCESS;
}

STATIC UINT32
GetNumberOfPages (UINT32 ImageSize, UINT32 PageSize)
{
   return (ImageSize + PageSize - 1) / PageSize;
}

STATIC EFI_STATUS
DTBImgCheckAndAppendDT (BootInfo *Info, BootParamlist *BootParamlistPtr)
{
  VOID *SingleDtHdr = NULL;
  VOID *NextDtHdr = NULL;
  VOID *BoardDtb = NULL;
  VOID *SocDtb = NULL;
#ifndef AUTO_VIRT_ABL
  VOID *OverrideDtb = NULL;
#endif
  VOID *Dtb;
  BOOLEAN DtboCheckNeeded = FALSE;
  BOOLEAN DtboImgInvalid = FALSE;
  struct fdt_entry_node *DtsList = NULL;
  EFI_STATUS Status;
  UINT32 HeaderVersion = 0;
  struct boot_img_hdr_v1 *BootImgHdrV1;
  struct boot_img_hdr_v2 *BootImgHdrV2;
  vendor_boot_img_hdr_v3 *VendorBootImgHdrV3;
  UINT32 NumHeaderPages;
  UINT32 NumKernelPages;
  UINT32 NumSecondPages;
  UINT32 NumRamdiskPages;
  UINT32 NumVendorRamdiskPages;
  UINT32 NumRecoveryDtboPages;
  VOID* ImageBuffer = NULL;
  UINT32 ImageSize = 0;
  CHAR8 *TempHypBootInfo[HYP_MAX_NUM_DTBOS];
  CHAR8 *TempAvfDpDtbo = NULL;

  if (Info == NULL ||
      BootParamlistPtr == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  ImageBuffer = BootParamlistPtr->ImageBuffer +
                        BootParamlistPtr->PageSize +
                        BootParamlistPtr->PatchedKernelHdrSize;
  ImageSize = BootParamlistPtr->KernelSize;
  HeaderVersion = Info->HeaderVersion;

  if (HeaderVersion > BOOT_HEADER_VERSION_ONE) {
        BootImgHdrV1 = (struct boot_img_hdr_v1 *)
                ((UINT64) BootParamlistPtr->ImageBuffer +
                BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET);
        BootImgHdrV2 = (struct boot_img_hdr_v2 *)
            ((UINT64) BootParamlistPtr->ImageBuffer +
            BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET +
            BOOT_IMAGE_HEADER_V2_OFFSET);

        NumHeaderPages = 1;
        NumKernelPages =
                GetNumberOfPages (BootParamlistPtr->KernelSize,
                        BootParamlistPtr->PageSize);
        NumRamdiskPages =
                GetNumberOfPages (BootParamlistPtr->RamdiskSize,
                        BootParamlistPtr->PageSize);
        NumSecondPages =
                GetNumberOfPages (BootParamlistPtr->SecondSize,
                        BootParamlistPtr->PageSize);

       if (HeaderVersion  == BOOT_HEADER_VERSION_TWO) {
          NumRecoveryDtboPages =
                           GetNumberOfPages (BootImgHdrV1->recovery_dtbo_size,
                           BootParamlistPtr->PageSize);
          BootParamlistPtr->DtbOffset = BootParamlistPtr->PageSize *
                           (NumHeaderPages + NumKernelPages + NumRamdiskPages +
                            NumSecondPages + NumRecoveryDtboPages);
          ImageSize = BootImgHdrV2->dtb_size + BootParamlistPtr->DtbOffset;
          ImageBuffer = BootParamlistPtr->ImageBuffer;
        } else {
          VendorBootImgHdrV3 = BootParamlistPtr->VendorImageBuffer;

          NumVendorRamdiskPages = GetNumberOfPages (
                                           BootParamlistPtr->VendorRamdiskSize,
                                           BootParamlistPtr->PageSize);
          BootParamlistPtr->DtbOffset = BootParamlistPtr->PageSize *
                           (NumHeaderPages + NumVendorRamdiskPages);
          ImageSize = VendorBootImgHdrV3->dtb_size +
                      BootParamlistPtr->DtbOffset;

          // DTB is a part of vendor_boot image
          ImageBuffer = BootParamlistPtr->VendorImageBuffer;
        }
  }
  DtboImgInvalid = LoadAndValidateDtboImg (Info, BootParamlistPtr);
  if (!DtboImgInvalid) {
#ifdef AUTO_VIRT_ABL
    /* For AUTO GVM，there is no device tree to be appended,
       so, we reset device here. */
    DEBUG ((EFI_D_INFO, "Rebooting the device.\n"));
    RebootDevice (NORMAL_MODE);
#endif
    // appended device tree
    Dtb = DeviceTreeAppended (ImageBuffer,
                             ImageSize,
                             BootParamlistPtr->DtbOffset,
                             (VOID *)BootParamlistPtr->DeviceTreeLoadAddr);
    if (!Dtb) {
      if (BootParamlistPtr->DtbOffset >= ImageSize) {
        DEBUG ((EFI_D_ERROR, "Dtb offset goes beyond the image size\n"));
        return EFI_BAD_BUFFER_SIZE;
      }
      SingleDtHdr = (BootParamlistPtr->ImageBuffer +
                     BootParamlistPtr->DtbOffset);

      if (HeaderVersion < BOOT_HEADER_VERSION_ONE) {
        SingleDtHdr += BootParamlistPtr->PageSize;
      }

      if (!fdt_check_header (SingleDtHdr)) {
        if ((ImageSize - BootParamlistPtr->DtbOffset) <
            fdt_totalsize (SingleDtHdr)) {
          DEBUG ((EFI_D_ERROR, "Dtb offset goes beyond the image size\n"));
          return EFI_BAD_BUFFER_SIZE;
        }

        NextDtHdr =
          (VOID *)((uintptr_t)SingleDtHdr + fdt_totalsize (SingleDtHdr));
        if (!fdt_check_header (NextDtHdr)) {
          DEBUG ((EFI_D_VERBOSE, "Not the single appended DTB\n"));
          return EFI_NOT_FOUND;
        }

        DEBUG ((EFI_D_VERBOSE, "Single appended DTB found\n"));
        if (CHECK_ADD64 (BootParamlistPtr->DeviceTreeLoadAddr,
                                fdt_totalsize (SingleDtHdr))) {
          DEBUG ((EFI_D_ERROR,
            "Integer Overflow: in single dtb header addition\n"));
          return EFI_BAD_BUFFER_SIZE;
        }

        gBS->CopyMem ((VOID *)BootParamlistPtr->DeviceTreeLoadAddr,
                      SingleDtHdr, fdt_totalsize (SingleDtHdr));
      } else {
        DEBUG ((EFI_D_ERROR, "Error: Device Tree blob not found\n"));
        return EFI_NOT_FOUND;
      }
      Dtb = SingleDtHdr;
    }

    /* If hypervisor boot info is present, append dtbo info passed from hyp */
    if (IsVmEnabled ()) {
      if (BootParamlistPtr->HypDtboBaseAddr == NULL) {
        DEBUG ((EFI_D_ERROR, "Error: HypOverlay DT is NULL\n"));
        return EFI_NOT_FOUND;
      }

      for (UINT32 i = 0; i < BootParamlistPtr->NumHypDtbos; i++) {
        /* Flag the invalid dtbos and overlay the valid ones */
        if (!BootParamlistPtr->HypDtboBaseAddr[i] ||
             fdt_check_header ((VOID *)BootParamlistPtr->HypDtboBaseAddr[i])) {
          DEBUG ((EFI_D_ERROR, "HypInfo: Not overlaying hyp dtbo"
                  "Dtbo :%d is null or Bad DT header\n", i));
          continue;
        }

        /* Allocate buffer temporarily */
        TempHypBootInfo[i] = AllocateZeroPool (fdt_totalsize
                                      (BootParamlistPtr->HypDtboBaseAddr[i]));

        if (!TempHypBootInfo[i]) {
          DEBUG ((EFI_D_ERROR,
                 "Failed to allocate memory for HypDtbo %d\n", i));
          return EFI_OUT_OF_RESOURCES;
        }

        /* Copy content from Hyp provided memory to temp buffer */
        gBS->CopyMem ((VOID *)TempHypBootInfo[i],
                      (VOID *)BootParamlistPtr->HypDtboBaseAddr[i],
                      fdt_totalsize (BootParamlistPtr->HypDtboBaseAddr[i]));

        if (!AppendToDtList (&DtsList,
                       (fdt64_t)TempHypBootInfo[i],
                       fdt_totalsize (BootParamlistPtr->HypDtboBaseAddr[i]))) {
          DEBUG ((EFI_D_ERROR,
                  "Unable to Allocate buffer for HypOverlay DT num: %d\n", i));
          FreePool ((VOID *)TempHypBootInfo[i]);
          DeleteDtList (&DtsList);
          return EFI_OUT_OF_RESOURCES;
        }
      }
    }

    Status = ApplyOverlay (BootParamlistPtr,
                           Dtb,
                           DtsList);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Error: Dtb overlay failed\n"));
      SetVmDisable ();
    }
  } else {
#ifdef AUTO_VIRT_ABL
    /* For ABL running in a VM, we fetch SOC device tree address
     * from virtialized UEFI directly.
     */
    UINTN DataSize = 0;
    UINT64 U64SocDtb = 0;

    DataSize = sizeof (U64SocDtb);
    Status = gRT->GetVariable ((CHAR16 *)L"VmDeviceTreeBase",
                          &gQcomTokenSpaceGuid,
                          NULL, &DataSize, &U64SocDtb);
    SocDtb = (VOID *)U64SocDtb;
#else
    /*It is the case of DTB overlay Get the Soc specific dtb */
    SocDtb = GetSocDtb (ImageBuffer,
         ImageSize,
         BootParamlistPtr->DtbOffset,
         (VOID *)BootParamlistPtr->DeviceTreeLoadAddr);

    if (!SocDtb) {
      DEBUG ((EFI_D_ERROR,
                  "Error: Appended Soc Device Tree blob not found\n"));
      return EFI_NOT_FOUND;
    }
#endif

    /*Check do we really need to gothrough DTBO or not*/
    DtboCheckNeeded = GetDtboNeeded ();
    if (DtboCheckNeeded == TRUE) {
      BoardDtb = GetBoardDtb (Info, BootParamlistPtr->DtboImgBuffer);
      if (!BoardDtb) {
        DEBUG ((EFI_D_ERROR, "Error: Board Dtbo blob not found\n"));
        return EFI_NOT_FOUND;
      }

      if (!AppendToDtList (&DtsList,
                         (fdt64_t)BoardDtb,
                         fdt_totalsize (BoardDtb))) {
        DEBUG ((EFI_D_ERROR,
              "Unable to Allocate buffer for Overlay DT\n"));
        DeleteDtList (&DtsList);
        return EFI_OUT_OF_RESOURCES;
      }
    }

    /* If hypervisor boot info is present, append dtbo info passed from hyp */
    if (IsVmEnabled ()) {
      if (BootParamlistPtr->HypDtboBaseAddr == NULL) {
        DEBUG ((EFI_D_ERROR, "Error: HypOverlay DT is NULL\n"));
        return EFI_NOT_FOUND;
      }

      for (UINT32 i = 0; i < BootParamlistPtr->NumHypDtbos; i++) {
        /* Flag the invalid dtbos and overlay the valid ones */
        if (!BootParamlistPtr->HypDtboBaseAddr[i] ||
             fdt_check_header ((VOID *)BootParamlistPtr->HypDtboBaseAddr[i])) {
          DEBUG ((EFI_D_ERROR, "HypInfo: Not overlaying hyp dtbo"
                  "Dtbo :%d is null or Bad DT header\n", i));
          continue;
        }

        /* Allocate buffer temporarily */
        TempHypBootInfo[i] = AllocateZeroPool (fdt_totalsize
                                      (BootParamlistPtr->HypDtboBaseAddr[i]));

        if (!TempHypBootInfo[i]) {
          DEBUG ((EFI_D_ERROR,
                 "Failed to allocate memory for HypDtbo %d\n", i));
          return EFI_OUT_OF_RESOURCES;
        }

        /* Copy content from Hyp provided memory to temp buffer */
        gBS->CopyMem ((VOID *)TempHypBootInfo[i],
                      (VOID *)BootParamlistPtr->HypDtboBaseAddr[i],
                      fdt_totalsize (BootParamlistPtr->HypDtboBaseAddr[i]));

        if (!AppendToDtList (&DtsList,
                       (fdt64_t)TempHypBootInfo[i],
                       fdt_totalsize (BootParamlistPtr->HypDtboBaseAddr[i]))) {
          DEBUG ((EFI_D_ERROR,
                  "Unable to Allocate buffer for HypOverlay DT num: %d\n", i));
          FreePool ((VOID *)TempHypBootInfo[i]);
          DeleteDtList (&DtsList);
          return EFI_OUT_OF_RESOURCES;
        }
      }
    }

#ifndef AUTO_VIRT_ABL
    // Only enabled to debug builds.
    if (!TargetBuildVariantUser ()) {
      Status = GetOvrdDtb (&OverrideDtb);
      if (Status == EFI_SUCCESS &&
           OverrideDtb &&
          !AppendToDtList (&DtsList,
                              (fdt64_t)OverrideDtb,
                              fdt_totalsize (OverrideDtb))) {
        DEBUG ((EFI_D_ERROR,
                "Unable to allocate buffer for Override DT\n"));
        DeleteDtList (&DtsList);
        return EFI_OUT_OF_RESOURCES;
      }
    }
#endif

    // Add AVF DP dtbo to DtsList. This will be applied to HLOS DT.
   if (BootParamlistPtr->AvfDpDtboBaseAddr != NULL) {
     /* Allocate buffer temporarily */
     TempAvfDpDtbo = AllocateZeroPool (
                         fdt_totalsize (BootParamlistPtr->AvfDpDtboBaseAddr));
     if (!TempAvfDpDtbo) {
       DEBUG ((EFI_D_ERROR,
               "Failed to allocate temp memory for DP dtbo\n"));
       return EFI_OUT_OF_RESOURCES;
     }

     gBS-> CopyMem ((VOID *)TempAvfDpDtbo,
                    (VOID *)BootParamlistPtr->AvfDpDtboBaseAddr,
                    fdt_totalsize (BootParamlistPtr->AvfDpDtboBaseAddr));

     if (!AppendToDtList (&DtsList,
                          (fdt64_t)TempAvfDpDtbo,
                          fdt_totalsize (BootParamlistPtr->AvfDpDtboBaseAddr)
                         )) {
       DEBUG ((EFI_D_ERROR, "Unable to allocate buffer for DP dtbo\n"));
       FreePool ((VOID *)TempAvfDpDtbo);
       DeleteDtList (&DtsList);
       return EFI_OUT_OF_RESOURCES;
     }
   }

    Status = ApplyOverlay (BootParamlistPtr,
                           SocDtb,
                           DtsList);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Error: Dtb overlay failed\n"));
      SetVmDisable ();
    }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
GZipPkgCheck (BootParamlist *BootParamlistPtr)
{
  UINT32 OutLen = 0;
  UINT64 OutAvaiLen = 0;
  struct kernel64_hdr *Kptr = NULL;
  UINT64 DecompressStartTime;

  if (BootParamlistPtr == NULL) {

    DEBUG ((EFI_D_ERROR, "Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (BootParamlistPtr->BootingWithGzipPkgKernel) {
    OutAvaiLen = BootParamlistPtr->DeviceTreeLoadAddr -
                 BootParamlistPtr->KernelLoadAddr;

    if (OutAvaiLen > MAX_UINT32) {
      DEBUG ((EFI_D_ERROR,
              "Integer Overflow: the length of decompressed data = %u\n",
      OutAvaiLen));
      return EFI_BAD_BUFFER_SIZE;
    }

    DecompressStartTime = GetTimerCountms ();
    if (decompress (
        (UINT8 *)(BootParamlistPtr->ImageBuffer +
        BootParamlistPtr->PageSize),               // Read blob using BlockIo
        BootParamlistPtr->KernelSize,              // Blob size
        (UINT8 *)BootParamlistPtr->KernelLoadAddr, // Load address, allocated
        (UINT32)OutAvaiLen,                        // Allocated Size
        &BootParamlistPtr->DtbOffset, &OutLen)) {
          DEBUG ((EFI_D_ERROR, "Decompressing kernel image failed!!!\n"));
          return RETURN_OUT_OF_RESOURCES;
    }

    if (OutLen <= sizeof (struct kernel64_hdr *)) {
      DEBUG ((EFI_D_ERROR,
              "Decompress kernel size is smaller than image header size\n"));
      return RETURN_OUT_OF_RESOURCES;
    }
    Kptr = (Kernel64Hdr *) BootParamlistPtr->KernelLoadAddr;
    BootParamlistPtr->KernelLoadedBytes = OutLen;
    DEBUG ((EFI_D_INFO, "Decompressing kernel image total time: %lu ms\n",
                         GetTimerCountms () - DecompressStartTime));
  } else {
    Kptr = (struct kernel64_hdr *)(BootParamlistPtr->ImageBuffer
                         + BootParamlistPtr->PageSize);
    /* Patch kernel support only for 64-bit */
    if (BootParamlistPtr->BootingWithPatchedKernel) {
      DEBUG ((EFI_D_VERBOSE, "Patched kernel detected\n"));

      /* The size of the kernel is stored at start of kernel image + 16
       * The dtb would start just after the kernel */
      gBS->CopyMem ((VOID *)&BootParamlistPtr->DtbOffset,
                    (VOID *) (BootParamlistPtr->ImageBuffer +
                               BootParamlistPtr->PageSize +
                               sizeof (PATCHED_KERNEL_MAGIC) - 1),
                               sizeof (BootParamlistPtr->DtbOffset));

      BootParamlistPtr->PatchedKernelHdrSize = PATCHED_KERNEL_HEADER_SIZE;
      Kptr = (struct kernel64_hdr *)((VOID *)Kptr +
                 BootParamlistPtr->PatchedKernelHdrSize);
      gBS->CopyMem ((VOID *)BootParamlistPtr->KernelLoadAddr, (VOID *)Kptr,
                 BootParamlistPtr->KernelSize);
    }

    if (Kptr->magic_64 != KERNEL64_HDR_MAGIC) {
      if (BootParamlistPtr->KernelSize <=
          DTB_OFFSET_LOCATION_IN_ARCH32_KERNEL_HDR) {
          DEBUG ((EFI_D_ERROR, "DTB offset goes beyond kernel size.\n"));
          return EFI_BAD_BUFFER_SIZE;
        }
      gBS->CopyMem ((VOID *)&BootParamlistPtr->DtbOffset,
           ((VOID *)Kptr + DTB_OFFSET_LOCATION_IN_ARCH32_KERNEL_HDR),
           sizeof (BootParamlistPtr->DtbOffset));
    }
    gBS->CopyMem ((VOID *)BootParamlistPtr->KernelLoadAddr, (VOID *)Kptr,
                 BootParamlistPtr->KernelSize);
    BootParamlistPtr->KernelLoadedBytes = BootParamlistPtr->KernelSize;
  }

  if (Kptr->magic_64 != KERNEL64_HDR_MAGIC) {
    /* For GZipped 32-bit Kernel */
    BootParamlistPtr->BootingWith32BitKernel = TRUE;
  } else {
    if (Kptr->ImageSize >
          (BootParamlistPtr->DeviceTreeLoadAddr -
           BootParamlistPtr->KernelLoadAddr)) {
      DEBUG ((EFI_D_ERROR,
            "DTB header can get corrupted due to runtime kernel size\n"));
      return RETURN_OUT_OF_RESOURCES;
    }
  }
  return EFI_SUCCESS;
}

#ifdef PVMFW_BCC
STATIC EFI_STATUS
RmRegisterPvmFwRegion (BootInfo *Info, BootParamlist *BootParamlistPtr)
{
  RmVmProtocol *RmVmProtocol = NULL;
  RmMemAcl *PvmFwAclDesc = NULL;
  RmMemSgl *PvmFwSglDesc = NULL;
  UINT32 PvmFwMemHandle = 0;
  UINT64 PvmFwLoadAddr;
  UINT32 PvmFwSize;
  EFI_STATUS  Status;

  PvmFwLoadAddr = BootParamlistPtr->PvmFwLoadAddr;
  /* AVB returned buffer size depends on the device lock state.
   * Partition size for unlocked device and raw image size for locked device.
   * Always use actual size to save some memory and also allign it to 4KB. */
  PvmFwSize = LOCAL_ROUND_TO_PAGE (Info->PvmFwSizeActual, ALIGNMENT_MASK_4KB);

  Status = gBS->LocateProtocol (&gEfiRmVmProtocolGuid,
                                NULL,
                                (VOID**)&RmVmProtocol);
  if (Status != EFI_SUCCESS)  {
    DEBUG ((EFI_D_ERROR, "RmVmProtocol not found: %r\n", Status));
    return Status;
  }

  PvmFwAclDesc = AllocateZeroPool (MAX_RPC_BUFF_SIZE_BYTES);
  if (PvmFwAclDesc == NULL) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate PvmFwAclDesc: %r\n", Status));
    return Status;
  }

  PvmFwSglDesc = AllocateZeroPool (MAX_RPC_BUFF_SIZE_BYTES);
  if (PvmFwSglDesc == NULL) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate PvmFwSglDesc: %r\n", Status));
    return Status;
  }

  PvmFwAclDesc->AclEntriesCount = 1;
  PvmFwAclDesc->AclEntries[0].Vmid = RM_VMID;
  PvmFwAclDesc->AclEntries[0].Rights = (RM_ACL_PERM_READ|
                                        RM_ACL_PERM_WRITE|
                                        RM_ACL_PERM_EXEC);

  PvmFwSglDesc->SglEntriesCount = 1;
  PvmFwSglDesc->SglEntries[0].BaseAddr = PvmFwLoadAddr;
  PvmFwSglDesc->SglEntries[0].Size = PvmFwSize;

  Status = RmVmProtocol->MemDonate (RmVmProtocol,
                                    RM_MEM_TYPE_NORMAL_MEMORY,
                                    0,
                                    0,
                                    PvmFwAclDesc,
                                    PvmFwSglDesc,
                                    NULL,
                                    HLOS_VMID,
                                    RM_VMID,
                                    &PvmFwMemHandle);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "pvmfw memory donation failed Status: %r\n", Status));
    return Status;
  }

  Status = RmVmProtocol->FwSetVmFirmware (RmVmProtocol,
                                    RM_VM_AUTH_ANDROID_PVM,
                                    PvmFwMemHandle,
                                    0,
                                    PvmFwSize);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "SetVmFirmware failed Status: %r\n", Status));
    return Status;
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
SetFWMilestone (VOID) {
  RmVmProtocol *RmVmProtocol = NULL;
  EFI_STATUS  Status;

  Status = gBS->LocateProtocol (&gEfiRmVmProtocolGuid,
                                NULL,
                                (VOID**)&RmVmProtocol);
  if (Status != EFI_SUCCESS)  {
    DEBUG ((EFI_D_ERROR, "RmVmProtocol not found: %r\n", Status));
    /* RM protocol is not available, allow device start */
    return EFI_SUCCESS;
  }
  Status = RmVmProtocol->SetFwMilestone (RmVmProtocol);
  /* Allow device start if SetFwMilestone is not implemented */
  if ((Status != EFI_SUCCESS) &&
         (Status != 0xFFFFFFFF)) {
    DEBUG ((EFI_D_ERROR, "SetFwMilestone failed Status: %r\n", Status));
    return Status;
  }

  return EFI_SUCCESS;
}

STATIC VOID
CreatePvmFwConfig (PvmFwConfigHeader *Hdr, UINT32 *EntrySizes,
                   UINT32 NumEntries) {
  PvmFwConfigHeader Header;
  UINT32 EntryOffset = sizeof (Header);

  //ASCII of characters in "pvmf"
  Header.Magic = 0x666D7670;
  //version 1,0
  Header.Version = ((UINT32) 1 << 16) | (UINT32) 0;
  //Feature flags; currently reserved and must be zero.
  Header.Flags = 0;
  for (UINTN Index = 0 ; Index < NumEntries ; Index++ ) {
    Header.Entries[Index].Offset = EntryOffset;
    Header.Entries[Index].Size = EntrySizes[Index];
    // 8 byte aligned offset
    EntryOffset += (EntrySizes[Index] + 7) & ~7;
  }
  Header.TotalSize = Header.Entries[NumEntries - 1].Offset +
                      Header.Entries[NumEntries - 1].Size;
  memcpy (Hdr, &Header, sizeof (Header));
}

STATIC EFI_STATUS
AppendPvmFwConfig (BootInfo *Info, BootParamlist *BootParamlistPtr) {
  UINT8 *FinalEncodedBccArtifacts = NULL;
  UINT8 *PvmFwCfgLoadAddr = NULL;
  UINT32 EntrySizes[PVMFW_CONFIG_MAX_BLOBS] = {0};
  PvmFwConfigHeader PvmFwCgfHdr = {0};
  size_t  BccArtifactsValidSize = 0;
  UINT64 PvmFwSizeFinal = 0;
  UINT8 Ret;

  //TODO: Ensure there is enough room to append config data.

  /* Allocate BCC artifacts buffer */
  FinalEncodedBccArtifacts =
                         AllocateZeroPool (BCC_ARTIFACTS_WITH_BCC_TOTAL_SIZE);
  if (!FinalEncodedBccArtifacts) {
    DEBUG ((EFI_D_ERROR,
            ": Failed to allocate memory for BCC artifacts\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  /* Generate BCC handover data*/
  Ret = GetBccArtifacts (FinalEncodedBccArtifacts,
                       BCC_ARTIFACTS_WITH_BCC_TOTAL_SIZE,
                       &BccArtifactsValidSize
#ifndef USE_DUMMY_BCC
                      , BccParamsRecvdFromAVB
#endif
        );
  if (Ret != 0) {
    DEBUG ((EFI_D_ERROR, "BCC handover data generation failed\n"));
    return EFI_FAILURE;
  }
  EntrySizes[0] = BccArtifactsValidSize;

  if (BootParamlistPtr->AvfDpDtboBaseAddr) {
    EntrySizes[1] = fdt_totalsize (BootParamlistPtr->AvfDpDtboBaseAddr);
  }

  CreatePvmFwConfig (&PvmFwCgfHdr, EntrySizes, PVMFW_CONFIG_MAX_BLOBS);
  PvmFwSizeFinal = LOCAL_ROUND_TO_PAGE (Info->PvmFwSizeActual,
                                        ALIGNMENT_MASK_4KB) +
                                        PvmFwCgfHdr.TotalSize;
  //Ensure pvmfw raw binary + configuration header can fit in golden region.
  if (PvmFwSizeFinal > BootParamlistPtr->PvmFwSizeReserved) {
    DEBUG ((EFI_D_ERROR, "Not enough space left to load pvmfw\n"));
    return EFI_BUFFER_TOO_SMALL;
  }

  PvmFwCfgLoadAddr = (UINT8*)(BootParamlistPtr->PvmFwLoadAddr +
                              LOCAL_ROUND_TO_PAGE (Info->PvmFwSizeActual,
                              ALIGNMENT_MASK_4KB));

  DEBUG ((EFI_D_VERBOSE, "PvmFwCfgLoadAddr: 0x%lx\n",
                          PvmFwCfgLoadAddr));
  for (UINT32 Index = 0; Index < PVMFW_CONFIG_MAX_BLOBS; Index++) {
    DEBUG ((EFI_D_VERBOSE, "PvmFwCgfHdr.Entries[%d].Offset: 0x%lx\n", Index,
           PvmFwCgfHdr.Entries[Index].Offset));
    DEBUG ((EFI_D_VERBOSE, "PvmFwCgfHdr.Entries[%d].Size: 0x%lx\n", Index,
           PvmFwCgfHdr.Entries[Index].Size));
  }

  /* Write PvmFwCgfHdr to the page alligned end of
   * pvmfw raw binary in golden region. */
  gBS->CopyMem ((CHAR8 *)PvmFwCfgLoadAddr,
                         &PvmFwCgfHdr,
                         sizeof (PvmFwCgfHdr));
  /* Write BCC blob to end of pVM firmware config header */
  gBS->CopyMem ((CHAR8 *)(PvmFwCfgLoadAddr +
                         PvmFwCgfHdr.Entries[0].Offset),
                         FinalEncodedBccArtifacts,
                         EntrySizes[0]);

  /* Write DP blob to pVM firmware config */
  if (PvmFwCgfHdr.Entries[1].Offset &&
      BootParamlistPtr->AvfDpDtboBaseAddr &&
      fdt_totalsize (BootParamlistPtr->AvfDpDtboBaseAddr)) {
    gBS->CopyMem ((CHAR8 *)(PvmFwCfgLoadAddr +
                           PvmFwCgfHdr.Entries[1].Offset),
                           (CHAR8 *)(BootParamlistPtr->AvfDpDtboBaseAddr),
                           fdt_totalsize (BootParamlistPtr->AvfDpDtboBaseAddr));
  }

  Info->PvmFwSizeActual = PvmFwSizeFinal;
  FreePool (FinalEncodedBccArtifacts);

  return EFI_SUCCESS;
}
#endif

STATIC VOID
AddPablRamoopsReservedMemory (IN VOID *Fdt)
{
  INT32 Ret;
  INT32 ResvOff;
  INT32 NodeOff;
  INT32 SubOff;
  BOOLEAN Covered = FALSE;
  EFI_PHYSICAL_ADDRESS RamoopsBase = 0;
  UINT64 RamoopsTotalSize = 0;
  UINT64 RamoopsEnd;
  CHAR8 NodeName[48];
  CHAR8 NodePath[64];
  UINT64 Reg[2];

  if (Fdt == NULL) {
    return;
  }

  if (EFI_ERROR (GetPablRamoopsRegion (&RamoopsBase, &RamoopsTotalSize, NULL)) ||
      (RamoopsBase == 0) || (RamoopsTotalSize == 0)) {
    return;
  }
  RamoopsEnd = (UINT64)RamoopsBase + RamoopsTotalSize;
  if (RamoopsEnd <= (UINT64)RamoopsBase) {
    return;
  }

  Ret = fdt_open_into (Fdt, Fdt, DT_SIZE_2MB);
  if (Ret != 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: fdt_open_into for ramoops failed: %d\n", Ret));
    return;
  }

  ResvOff = fdt_path_offset (Fdt, "/reserved-memory");
  if (ResvOff < 0) {
    ResvOff = fdt_add_subnode (Fdt, 0, "reserved-memory");
    if (ResvOff < 0) {
      DEBUG ((EFI_D_ERROR, "BootLinux: add /reserved-memory failed: %d\n", ResvOff));
      goto PackOut;
    }
    fdt_setprop_u32 (Fdt, ResvOff, "#address-cells", 2);
    fdt_setprop_u32 (Fdt, ResvOff, "#size-cells", 2);
    fdt_setprop (Fdt, ResvOff, "ranges", NULL, 0);
  }

  for (SubOff = fdt_first_subnode (Fdt, ResvOff);
       SubOff >= 0;
       SubOff = fdt_next_subnode (Fdt, SubOff)) {
    INT32 RegLen = 0;
    CONST VOID *RegProp = fdt_getprop (Fdt, SubOff, "reg", &RegLen);
    if (RegProp != NULL && RegLen >= 16) {
      UINT64 RawBase = 0;
      UINT64 RawSize = 0;
      UINT64 Base;
      UINT64 Size;
      UINT64 End;
      CopyMem (&RawBase, RegProp, sizeof (RawBase));
      CopyMem (&RawSize, (CONST UINT8 *)RegProp + 8, sizeof (RawSize));
      Base = fdt64_to_cpu (RawBase);
      Size = fdt64_to_cpu (RawSize);
      End = Base + Size;
      if (Size > 0 && End > Base &&
          Base < RamoopsEnd && End > (UINT64)RamoopsBase) {
        CONST CHAR8 *SubName = fdt_get_name (Fdt, SubOff, NULL);
        DEBUG ((EFI_D_WARN,
                "BootLinux: reserved-memory overlap existing=%a [0x%llx..0x%llx)\n",
                SubName != NULL ? SubName : "<noname>", Base, End));
        if (Base <= (UINT64)RamoopsBase && End >= RamoopsEnd) {
          Covered = TRUE;
        }
      }
    }
  }

  if (Covered) {
    goto PackOut;
  }

  AsciiSPrint (NodeName, sizeof (NodeName), "pabl_ramoops@%llx", (UINT64)RamoopsBase);
  AsciiSPrint (NodePath, sizeof (NodePath), "/reserved-memory/%a", NodeName);
  NodeOff = fdt_path_offset (Fdt, NodePath);
  if (NodeOff < 0) {
    NodeOff = fdt_add_subnode (Fdt, ResvOff, NodeName);
    if (NodeOff < 0) {
      DEBUG ((EFI_D_ERROR, "BootLinux: add %a failed: %d\n", NodeName, NodeOff));
      goto PackOut;
    }
  }

  Reg[0] = cpu_to_fdt64 ((UINT64)RamoopsBase);
  Reg[1] = cpu_to_fdt64 (RamoopsTotalSize);
  Ret = fdt_setprop (Fdt, NodeOff, "reg", Reg, sizeof (Reg));
  if (Ret == 0) {
    Ret = fdt_setprop (Fdt, NodeOff, "no-map", NULL, 0);
  }
  if (Ret != 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: set %a props failed: %d\n", NodeName, Ret));
  } else {
    DEBUG ((EFI_D_WARN, "BootLinux: reserved-memory %a (0x%llx B) updated\n",
            NodeName, RamoopsTotalSize));
  }

PackOut:
  fdt_pack (Fdt);
}

STATIC VOID
DisableStockQcomRamoopsNode (IN VOID *Fdt)
{
  INT32 Ret;
  INT32 NodeOff;

  if (Fdt == NULL) {
    return;
  }

  Ret = fdt_open_into (Fdt, Fdt, DT_SIZE_2MB);
  if (Ret != 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: fdt_open_into for /soc/qcom_ramoops failed: %d\n", Ret));
    return;
  }

  NodeOff = fdt_path_offset (Fdt, "/soc/qcom_ramoops");
  if (NodeOff >= 0) {
    Ret = fdt_setprop_string (Fdt, NodeOff, "status", "disabled");
    if (Ret != 0) {
      DEBUG ((EFI_D_ERROR, "BootLinux: failed disabling /soc/qcom_ramoops: %d\n", Ret));
    } else {
      DEBUG ((EFI_D_WARN, "BootLinux: disabled /soc/qcom_ramoops for early-klog mode\n"));
    }
  }

  fdt_pack (Fdt);
}

STATIC EFI_STATUS
ApplyStockAblFdt (
  IN VOID        *TargetFdt,
  IN CONST CHAR8 *CmdLine,
  IN UINT64       RamdiskStart,
  IN UINT32       RamdiskSize
  )
{
  INT32 Ret;
  INT32 ChosenOff;
  UINT64 RamdiskEnd = RamdiskStart + (UINT64)RamdiskSize;

  if (!HasStockAblFdt () || TargetFdt == NULL) {
    return EFI_NOT_FOUND;
  }

  if (mStockAblFdtPreloadedAt != (UINT64)(UINTN)TargetFdt) {
    CopyMem (TargetFdt, mStockAblFdtBlob, mStockAblFdtSize);
  }
  mStockAblFdtPreloadedAt = 0;
  Ret = fdt_open_into (TargetFdt, TargetFdt, DT_SIZE_2MB);
  if (Ret != 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: StockABL fdt_open_into failed: %d\n", Ret));
    return EFI_BAD_BUFFER_SIZE;
  }

  ChosenOff = fdt_path_offset (TargetFdt, "/chosen");
  if (ChosenOff < 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: StockABL FDT missing /chosen: %d\n", ChosenOff));
    return EFI_NOT_FOUND;
  }

  if (CmdLine != NULL) {
    Ret = fdt_setprop_string (TargetFdt, ChosenOff, "bootargs", CmdLine);
    if (Ret != 0) {
      DEBUG ((EFI_D_ERROR, "BootLinux: StockABL set bootargs failed: %d\n", Ret));
      return EFI_DEVICE_ERROR;
    }
  }

  if (mStockAblInitrdPropLen == 4 && RamdiskEnd <= 0xFFFFFFFFULL) {
    Ret = fdt_setprop_u32 (TargetFdt, ChosenOff, "linux,initrd-start", (UINT32)RamdiskStart);
    if (Ret == 0) {
      Ret = fdt_setprop_u32 (TargetFdt, ChosenOff, "linux,initrd-end", (UINT32)RamdiskEnd);
    }
  } else {
    UINT64 BeStart = cpu_to_fdt64 (RamdiskStart);
    UINT64 BeEnd   = cpu_to_fdt64 (RamdiskEnd);
    Ret = fdt_setprop (TargetFdt, ChosenOff, "linux,initrd-start", &BeStart, sizeof (BeStart));
    if (Ret == 0) {
      Ret = fdt_setprop (TargetFdt, ChosenOff, "linux,initrd-end", &BeEnd, sizeof (BeEnd));
    }
  }
  if (Ret != 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: StockABL set initrd failed: %d\n", Ret));
    return EFI_DEVICE_ERROR;
  }

  fdt_pack (TargetFdt);
  DEBUG ((EFI_D_WARN,
          "BootLinux: using StockABL FDT (orig=0x%x -> new=0x%x, initrd=[0x%llx..0x%llx) w=%u)\n",
          mStockAblFdtSize,
          fdt_totalsize (TargetFdt),
          RamdiskStart,
          RamdiskEnd,
          mStockAblInitrdPropLen));
  return EFI_SUCCESS;
}

#define LZ4_LEGACY_MAGIC          0x184C2102U
#define LZ4_MAX_BLOCK_UNCOMP_SIZE 0x00800000U
#define CPIO_NEWC_HEADER_SIZE     110U

STATIC BOOLEAN
ShouldStripFirstStageAvb (
  IN BootInfo *Info
  )
{
  CHAR16 VbmetaName[MAX_GPT_NAME_SIZE];
  CHAR16 BootName[MAX_GPT_NAME_SIZE];

  if (Info == NULL) {
    return FALSE;
  }

  if (!FixedPcdGetBool (PcdPablNoAvbSupported)) {
    return FALSE;
  }

  if (IsAvb2ModeDetected ()) {
    return FALSE;
  }

  StrCpyS (VbmetaName, MAX_GPT_NAME_SIZE, L"vbmeta");
  StrCpyS (BootName, MAX_GPT_NAME_SIZE, L"boot");
  if (Info->MultiSlotBoot) {
    CONST CHAR16 *Suffix = GetCurrentSlotSuffix ().Suffix;
    StrCatS (VbmetaName, MAX_GPT_NAME_SIZE, Suffix);
    StrCatS (BootName, MAX_GPT_NAME_SIZE, Suffix);
  }

  if (GetPartitionIndex (BootName) == INVALID_PTN) {
    return FALSE;
  }

  if (GetPartitionIndex (VbmetaName) == INVALID_PTN) {
    return TRUE;
  }

  if (Info->MultiSlotBoot &&
      GetPartitionIndex ((CHAR16 *)L"vbmeta_a") == INVALID_PTN &&
      GetPartitionIndex ((CHAR16 *)L"vbmeta") == INVALID_PTN) {
    DEBUG ((EFI_D_WARN,
            "ShouldStripFirstStageAvb: %s exists but vbmeta_a absent (StockABL NO_AVB)\n",
            VbmetaName));
    return TRUE;
  }

  return FALSE;
}

STATIC BOOLEAN
ParseCpioHex32 (
  IN  CONST CHAR8 *Hex8,
  OUT UINT32      *OutVal
  )
{
  UINT32 Val = 0;
  UINTN Idx;

  if (Hex8 == NULL || OutVal == NULL) {
    return FALSE;
  }

  for (Idx = 0; Idx < 8; Idx++) {
    CHAR8 C = Hex8[Idx];
    UINT32 Digit;
    if (C >= '0' && C <= '9') {
      Digit = (UINT32)(C - '0');
    } else if (C >= 'a' && C <= 'f') {
      Digit = (UINT32)(C - 'a' + 10);
    } else if (C >= 'A' && C <= 'F') {
      Digit = (UINT32)(C - 'A' + 10);
    } else {
      return FALSE;
    }
    Val = (Val << 4) | Digit;
  }

  *OutVal = Val;
  return TRUE;
}

STATIC BOOLEAN
Lz4DecompressBlock (
  IN  CONST UINT8 *Src,
  IN  UINTN        SrcLen,
  OUT UINT8       *Dst,
  IN  UINTN        DstCap,
  OUT UINTN       *OutLen
  )
{
  UINTN In = 0;
  UINTN Out = 0;

  if (Src == NULL || Dst == NULL || OutLen == NULL) {
    return FALSE;
  }

  while (In < SrcLen) {
    UINT8 Token = Src[In++];
    UINTN LitLen = (UINTN)((Token >> 4) & 0x0FU);
    UINTN Offset;
    UINTN MatchLen;
    UINTN K;

    if (LitLen == 15U) {
      UINT8 B;
      do {
        if (In >= SrcLen) {
          return FALSE;
        }
        B = Src[In++];
        if (LitLen > MAX_UINTN - (UINTN)B) {
          return FALSE;
        }
        LitLen += (UINTN)B;
      } while (B == 255U);
    }

    if (LitLen > SrcLen - In || LitLen > DstCap - Out) {
      return FALSE;
    }

    if (LitLen > 0) {
      CopyMem (Dst + Out, Src + In, LitLen);
      In += LitLen;
      Out += LitLen;
    }

    if (In == SrcLen) {
      break;
    }

    if (SrcLen - In < 2U) {
      return FALSE;
    }
    Offset = (UINTN)Src[In] | ((UINTN)Src[In + 1U] << 8);
    In += 2U;
    if (Offset == 0 || Offset > Out) {
      return FALSE;
    }

    MatchLen = (UINTN)(Token & 0x0FU) + 4U;
    if ((Token & 0x0FU) == 15U) {
      UINT8 B;
      do {
        if (In >= SrcLen) {
          return FALSE;
        }
        B = Src[In++];
        if (MatchLen > MAX_UINTN - (UINTN)B) {
          return FALSE;
        }
        MatchLen += (UINTN)B;
      } while (B == 255U);
    }

    if (MatchLen > DstCap - Out) {
      return FALSE;
    }

    if (Offset >= MatchLen) {
      CopyMem (Dst + Out, Dst + Out - Offset, MatchLen);
      Out += MatchLen;
    } else if (Offset >= 8U) {
      UINTN Rem = MatchLen;
      while (Rem >= 8U) {
        CopyMem (Dst + Out, Dst + Out - Offset, 8U);
        Out += 8U;
        Rem -= 8U;
      }
      for (K = 0; K < Rem; K++) {
        Dst[Out + K] = Dst[Out - Offset + K];
      }
      Out += Rem;
    } else if (Offset == 1U) {
      SetMem (Dst + Out, MatchLen, Dst[Out - 1U]);
      Out += MatchLen;
    } else {
      for (K = 0; K < MatchLen; K++) {
        Dst[Out + K] = Dst[Out - Offset + K];
      }
      Out += MatchLen;
    }
  }

  *OutLen = Out;
  return TRUE;
}

STATIC BOOLEAN
ScanCpioForFirstStageFstab (
  IN  CONST UINT8 *Buf,
  IN  UINTN        BufLen,
  OUT CHAR8       *OutPath,
  IN  UINTN        OutPathCap,
  OUT UINT8      **OutData,
  OUT UINTN       *OutDataLen
  )
{
  UINTN Off = 0;

  if (Buf == NULL || OutPath == NULL || OutPathCap < 32U ||
      OutData == NULL || OutDataLen == NULL) {
    return FALSE;
  }

  while (Off + CPIO_NEWC_HEADER_SIZE <= BufLen) {
    UINT32 FileSize = 0;
    UINT32 NameSize = 0;
    UINTN NameOff;
    UINTN DataOff;
    UINTN NextOff;
    CONST CHAR8 *Name;

    if (CompareMem (Buf + Off, "070701", 6) != 0) {
      break;
    }

    if (!ParseCpioHex32 ((CONST CHAR8 *)(Buf + Off + 54U), &FileSize) ||
        !ParseCpioHex32 ((CONST CHAR8 *)(Buf + Off + 94U), &NameSize)) {
      break;
    }

    NameOff = Off + CPIO_NEWC_HEADER_SIZE;
    if (NameSize == 0 || NameSize > BufLen - NameOff) {
      break;
    }

    DataOff = (NameOff + (UINTN)NameSize + 3U) & ~(UINTN)3U;
    if (DataOff > BufLen || (UINTN)FileSize > BufLen - DataOff) {
      break;
    }
    NextOff = (DataOff + (UINTN)FileSize + 3U) & ~(UINTN)3U;

    Name = (CONST CHAR8 *)(Buf + NameOff);
    if (AsciiStrnCmp (Name, "TRAILER!!!", 10) == 0) {
      break;
    }

    if ((UINTN)NameSize <= OutPathCap &&
        Name[NameSize - 1U] == '\0' &&
        AsciiStrnCmp (Name, "first_stage_ramdisk/fstab.", 26) == 0 &&
        FileSize > 0 &&
        FileSize <= 65536U) {
      UINT8 *CopyBuf = AllocatePool ((UINTN)FileSize + 1U);
      if (CopyBuf == NULL) {
        return FALSE;
      }
      CopyMem (CopyBuf, Buf + DataOff, (UINTN)FileSize);
      CopyBuf[FileSize] = '\0';
      AsciiStrCpyS (OutPath, OutPathCap, Name);
      *OutData = CopyBuf;
      *OutDataLen = (UINTN)FileSize;
      return TRUE;
    }

    if (NextOff <= Off) {
      break;
    }
    Off = NextOff;
  }

  return FALSE;
}

STATIC BOOLEAN
ExtractFirstStageFstabFromVendorRamdisk (
  IN  CONST UINT8 *VendorRamdisk,
  IN  UINTN        VendorRamdiskSize,
  OUT CHAR8       *OutPath,
  IN  UINTN        OutPathCap,
  OUT UINT8      **OutData,
  OUT UINTN       *OutDataLen
  )
{
  UINT8 *BlockBuf;
  UINTN Pos;
  UINT32 FirstMagic = 0;

  if (VendorRamdisk == NULL || VendorRamdiskSize < 8U) {
    return FALSE;
  }

  if (CompareMem (VendorRamdisk, "070701", 6) == 0) {
    return ScanCpioForFirstStageFstab (
             VendorRamdisk, VendorRamdiskSize,
             OutPath, OutPathCap, OutData, OutDataLen);
  }

  CopyMem (&FirstMagic, VendorRamdisk, sizeof (FirstMagic));
  if (FirstMagic != LZ4_LEGACY_MAGIC) {
    return FALSE;
  }

  BlockBuf = AllocatePool (LZ4_MAX_BLOCK_UNCOMP_SIZE);
  if (BlockBuf == NULL) {
    return FALSE;
  }

  Pos = 4U;
  while (Pos + 4U <= VendorRamdiskSize) {
    UINT32 CompSize = 0;
    UINTN OutLen = 0;

    CopyMem (&CompSize, VendorRamdisk + Pos, sizeof (CompSize));
    if (CompSize == LZ4_LEGACY_MAGIC) {
      Pos += 4U;
      continue;
    }
    if (CompSize == 0 || (UINTN)CompSize > VendorRamdiskSize - Pos - 4U) {
      break;
    }

    if (!Lz4DecompressBlock (
           VendorRamdisk + Pos + 4U,
           (UINTN)CompSize,
           BlockBuf,
           LZ4_MAX_BLOCK_UNCOMP_SIZE,
           &OutLen)) {
      break;
    }

    if (ScanCpioForFirstStageFstab (
          BlockBuf, OutLen, OutPath, OutPathCap, OutData, OutDataLen)) {
      FreePool (BlockBuf);
      return TRUE;
    }

    Pos += 4U + (UINTN)CompSize;
  }

  FreePool (BlockBuf);
  return FALSE;
}

STATIC BOOLEAN
StripAvbFromFstab (
  IN  CONST CHAR8 *Orig,
  IN  UINTN        OrigLen,
  OUT CHAR8      **OutBuf,
  OUT UINTN       *OutLen,
  OUT UINT32      *PatchedLines,
  OUT UINT32      *CommentedEmmc
  )
{
  UINTN OutCap = OrigLen + 4096U;
  CHAR8 *Dst;
  UINTN DstLen = 0;
  UINTN Pos = 0;

  if (Orig == NULL || OutBuf == NULL || OutLen == NULL ||
      PatchedLines == NULL || CommentedEmmc == NULL) {
    return FALSE;
  }

  *PatchedLines = 0;
  *CommentedEmmc = 0;
  Dst = AllocateZeroPool (OutCap);
  if (Dst == NULL) {
    return FALSE;
  }

  while (Pos < OrigLen) {
    UINTN LineStart = Pos;
    UINTN LineEnd;
    UINTN LineLen;
    UINTN Cur;
    CONST CHAR8 *TokStart[5];
    UINTN TokLen[5];
    UINTN TokCnt = 0;
    BOOLEAN HasAvb = FALSE;
    BOOLEAN HasFirstStage = FALSE;
    BOOLEAN IsEmmc = FALSE;

    while (Pos < OrigLen && Orig[Pos] != '\n') {
      Pos++;
    }
    LineEnd = Pos;
    if (Pos < OrigLen && Orig[Pos] == '\n') {
      Pos++;
    }
    LineLen = LineEnd - LineStart;

    Cur = LineStart;
    while (Cur < LineEnd && (Orig[Cur] == ' ' || Orig[Cur] == '\t' || Orig[Cur] == '\r')) {
      Cur++;
    }

    if (Cur < LineEnd && Orig[Cur] != '#') {
      while (Cur < LineEnd && TokCnt < 5U) {
        while (Cur < LineEnd && (Orig[Cur] == ' ' || Orig[Cur] == '\t' || Orig[Cur] == '\r')) {
          Cur++;
        }
        if (Cur >= LineEnd) {
          break;
        }
        TokStart[TokCnt] = Orig + Cur;
        while (Cur < LineEnd && Orig[Cur] != ' ' && Orig[Cur] != '\t' && Orig[Cur] != '\r') {
          Cur++;
        }
        TokLen[TokCnt] = (UINTN)((Orig + Cur) - TokStart[TokCnt]);
        TokCnt++;
      }

      if (TokCnt >= 5U) {
        CONST CHAR8 *Flags = TokStart[4];
        UINTN FlagsLen = TokLen[4];
        UINTN FCur = 0;

        IsEmmc = (BOOLEAN)(TokLen[2] == 4U && AsciiStrnCmp (TokStart[2], "emmc", 4) == 0);
        while (FCur < FlagsLen) {
          UINTN FStart = FCur;
          UINTN FLen;
          while (FCur < FlagsLen && Flags[FCur] != ',') {
            FCur++;
          }
          FLen = FCur - FStart;
          if ((FLen == 3U && AsciiStrnCmp (Flags + FStart, "avb", 3) == 0) ||
              (FLen > 4U && AsciiStrnCmp (Flags + FStart, "avb=", 4) == 0) ||
              (FLen > 9U && AsciiStrnCmp (Flags + FStart, "avb_keys=", 9) == 0)) {
            HasAvb = TRUE;
          } else if (FLen == 17U &&
                     AsciiStrnCmp (Flags + FStart, "first_stage_mount", 17) == 0) {
            HasFirstStage = TRUE;
          }
          if (FCur < FlagsLen && Flags[FCur] == ',') {
            FCur++;
          }
        }
      }
    }

    if (TokCnt >= 5U && IsEmmc && HasAvb && HasFirstStage) {
      CONST CHAR8 *Prefix = "# [no-vbmeta] ";
      UINTN PrefLen = AsciiStrLen (Prefix);
      if (DstLen + PrefLen + LineLen + 2U > OutCap) {
        FreePool (Dst);
        return FALSE;
      }
      CopyMem (Dst + DstLen, Prefix, PrefLen);
      DstLen += PrefLen;
      CopyMem (Dst + DstLen, Orig + LineStart, LineLen);
      DstLen += LineLen;
      Dst[DstLen++] = '\n';
      (*CommentedEmmc)++;
    } else if (TokCnt >= 5U && HasAvb) {
      CHAR8 NewFlags[1024];
      UINTN NewFlagsLen = 0;
      CONST CHAR8 *Flags = TokStart[4];
      UINTN FlagsLen = TokLen[4];
      UINTN FCur = 0;
      UINTN Idx;

      while (FCur < FlagsLen) {
        UINTN FStart = FCur;
        UINTN FLen;
        BOOLEAN Drop;
        while (FCur < FlagsLen && Flags[FCur] != ',') {
          FCur++;
        }
        FLen = FCur - FStart;
        Drop = (BOOLEAN)(
                 (FLen == 3U && AsciiStrnCmp (Flags + FStart, "avb", 3) == 0) ||
                 (FLen > 4U && AsciiStrnCmp (Flags + FStart, "avb=", 4) == 0) ||
                 (FLen > 9U && AsciiStrnCmp (Flags + FStart, "avb_keys=", 9) == 0));
        if (!Drop && FLen > 0) {
          if (NewFlagsLen + (NewFlagsLen > 0 ? 1U : 0U) + FLen >= sizeof (NewFlags)) {
            FreePool (Dst);
            return FALSE;
          }
          if (NewFlagsLen > 0) {
            NewFlags[NewFlagsLen++] = ',';
          }
          CopyMem (NewFlags + NewFlagsLen, Flags + FStart, FLen);
          NewFlagsLen += FLen;
        }
        if (FCur < FlagsLen && Flags[FCur] == ',') {
          FCur++;
        }
      }
      if (NewFlagsLen == 0) {
        AsciiStrCpyS (NewFlags, sizeof (NewFlags), "defaults");
        NewFlagsLen = 8U;
      }

      if (DstLen + TokLen[0] + TokLen[1] + TokLen[2] + TokLen[3] + NewFlagsLen + 16U > OutCap) {
        FreePool (Dst);
        return FALSE;
      }
      for (Idx = 0; Idx < 4U; Idx++) {
        CopyMem (Dst + DstLen, TokStart[Idx], TokLen[Idx]);
        DstLen += TokLen[Idx];
        Dst[DstLen++] = '\t';
      }
      CopyMem (Dst + DstLen, NewFlags, NewFlagsLen);
      DstLen += NewFlagsLen;
      Dst[DstLen++] = '\n';
      (*PatchedLines)++;
    } else {
      if (DstLen + LineLen + 2U > OutCap) {
        FreePool (Dst);
        return FALSE;
      }
      if (LineLen > 0) {
        CopyMem (Dst + DstLen, Orig + LineStart, LineLen);
        DstLen += LineLen;
      }
      if (Pos > LineEnd) {
        Dst[DstLen++] = '\n';
      }
    }
  }

  Dst[DstLen] = '\0';
  *OutBuf = Dst;
  *OutLen = DstLen;
  return TRUE;
}

STATIC UINTN
AppendNewcEntry (
  IN OUT UINT8      *Dst,
  IN     UINT32      Ino,
  IN     UINT32      Mode,
  IN     CONST CHAR8 *Name,
  IN     CONST UINT8 *Data,
  IN     UINT32      FileSize
  )
{
  CHAR8 Hdr[128];
  UINT32 NameSize = (UINT32)(AsciiStrLen (Name) + 1U);
  UINTN Off = 0;
  UINTN NameEnd;
  UINTN DataEnd;

  AsciiSPrint (
    Hdr, sizeof (Hdr),
    "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
    Ino, Mode, 0U, 0U, 1U, 0U, FileSize, 0U, 0U, 0U, 0U, NameSize, 0U);
  CopyMem (Dst, Hdr, CPIO_NEWC_HEADER_SIZE);
  Off = CPIO_NEWC_HEADER_SIZE;
  CopyMem (Dst + Off, Name, NameSize);
  NameEnd = (Off + (UINTN)NameSize + 3U) & ~(UINTN)3U;
  Off = NameEnd;
  if (FileSize > 0 && Data != NULL) {
    CopyMem (Dst + Off, Data, FileSize);
  }
  DataEnd = (Off + (UINTN)FileSize + 3U) & ~(UINTN)3U;
  return DataEnd;
}

typedef struct {
  CONST CHAR8 *Path;
  CONST UINT8 *Data;
  UINTN        Size;
  UINT32       Mode;
} CPIO_OVERLAY_ENTRY;

STATIC BOOLEAN
BuildMultiNewcCpioOverlay (
  IN  CONST CPIO_OVERLAY_ENTRY *Entries,
  IN  UINTN                     EntryCount,
  OUT UINT8                   **OutCpio,
  OUT UINTN                    *OutCpioLen
  )
{
  UINTN TrailerLen;
  UINTN TotalLen = 0;
  UINT8 *Buf;
  UINTN Written = 0;
  UINTN Idx;

  if (Entries == NULL || EntryCount == 0 || OutCpio == NULL || OutCpioLen == NULL) {
    return FALSE;
  }

  for (Idx = 0; Idx < EntryCount; Idx++) {
    UINTN NameSize;
    if (Entries[Idx].Path == NULL) {
      return FALSE;
    }
    NameSize = AsciiStrLen (Entries[Idx].Path) + 1U;
    TotalLen += ((CPIO_NEWC_HEADER_SIZE + NameSize + 3U) & ~(UINTN)3U) +
                ((Entries[Idx].Size + 3U) & ~(UINTN)3U);
  }
  TrailerLen = (CPIO_NEWC_HEADER_SIZE + 11U + 3U) & ~(UINTN)3U;
  TotalLen += TrailerLen;

  Buf = AllocateZeroPool (TotalLen);
  if (Buf == NULL) {
    return FALSE;
  }

  for (Idx = 0; Idx < EntryCount; Idx++) {
    Written += AppendNewcEntry (
                 Buf + Written,
                 0x000F4240U + (UINT32)Idx,
                 Entries[Idx].Mode,
                 Entries[Idx].Path,
                 Entries[Idx].Data,
                 (UINT32)Entries[Idx].Size);
  }
  Written += AppendNewcEntry (
               Buf + Written, 0U, 0U, "TRAILER!!!", NULL, 0U);

  *OutCpio = Buf;
  *OutCpioLen = Written;
  return TRUE;
}

STATIC BOOLEAN
DecompressInitRamdiskCpio (
  IN  CONST UINT8 *CompBuf,
  IN  UINTN        CompSize,
  OUT UINT8      **OutCpio,
  OUT UINTN       *OutCpioLen,
  OUT BOOLEAN     *OutAllocated
  )
{
  CONST UINTN OutCap = 24U * 1024U * 1024U;
  UINT8 *OutBuf;
  UINT8 *BlockBuf;
  UINTN Pos;
  UINTN TotalOut = 0;
  UINT32 FirstMagic = 0;

  if (CompBuf == NULL || CompSize < 8U || OutCpio == NULL ||
      OutCpioLen == NULL || OutAllocated == NULL) {
    return FALSE;
  }

  *OutCpio = NULL;
  *OutCpioLen = 0;
  *OutAllocated = FALSE;

  if (CompareMem (CompBuf, "070701", 6) == 0) {
    *OutCpio = (UINT8 *)CompBuf;
    *OutCpioLen = CompSize;
    *OutAllocated = FALSE;
    return TRUE;
  }

  CopyMem (&FirstMagic, CompBuf, sizeof (FirstMagic));
  if (FirstMagic != LZ4_LEGACY_MAGIC) {
    return FALSE;
  }

  OutBuf = AllocatePool (OutCap);
  if (OutBuf == NULL) {
    return FALSE;
  }
  BlockBuf = AllocatePool (LZ4_MAX_BLOCK_UNCOMP_SIZE);
  if (BlockBuf == NULL) {
    FreePool (OutBuf);
    return FALSE;
  }

  Pos = 4U;
  while (Pos + 4U <= CompSize) {
    UINT32 CompBlockSize = 0;
    UINTN BlockOutLen = 0;

    CopyMem (&CompBlockSize, CompBuf + Pos, sizeof (CompBlockSize));
    if (CompBlockSize == LZ4_LEGACY_MAGIC) {
      Pos += 4U;
      continue;
    }
    if (CompBlockSize == 0 || (UINTN)CompBlockSize > CompSize - Pos - 4U) {
      break;
    }

    if (!Lz4DecompressBlock (
           CompBuf + Pos + 4U,
           (UINTN)CompBlockSize,
           BlockBuf,
           LZ4_MAX_BLOCK_UNCOMP_SIZE,
           &BlockOutLen)) {
      break;
    }

    if (BlockOutLen > OutCap - TotalOut) {
      FreePool (BlockBuf);
      FreePool (OutBuf);
      return FALSE;
    }

    if (BlockOutLen > 0) {
      CopyMem (OutBuf + TotalOut, BlockBuf, BlockOutLen);
      TotalOut += BlockOutLen;
    }
    Pos += 4U + (UINTN)CompBlockSize;
  }

  FreePool (BlockBuf);
  if (TotalOut == 0) {
    FreePool (OutBuf);
    return FALSE;
  }

  *OutCpio = OutBuf;
  *OutCpioLen = TotalOut;
  *OutAllocated = TRUE;
  return TRUE;
}

STATIC BOOLEAN
ScanCpioLastFile (
  IN  CONST UINT8  *CpioBuf,
  IN  UINTN         CpioLen,
  IN  CONST CHAR8  *TargetName,
  OUT CONST UINT8 **OutData,
  OUT UINTN        *OutSize
  )
{
  UINTN Off = 0;
  BOOLEAN Found = FALSE;

  if (CpioBuf == NULL || TargetName == NULL ||
      OutData == NULL || OutSize == NULL) {
    return FALSE;
  }

  *OutData = NULL;
  *OutSize = 0;

  while (Off + CPIO_NEWC_HEADER_SIZE <= CpioLen) {
    UINT32 FileSize = 0;
    UINT32 NameSize = 0;
    UINTN NameOff;
    UINTN DataOff;
    UINTN NextOff;
    CONST CHAR8 *Name;
    CONST CHAR8 *CmpName;

    if (CompareMem (CpioBuf + Off, "070701", 6) != 0) {
      break;
    }

    if (!ParseCpioHex32 ((CONST CHAR8 *)(CpioBuf + Off + 54U), &FileSize) ||
        !ParseCpioHex32 ((CONST CHAR8 *)(CpioBuf + Off + 94U), &NameSize)) {
      break;
    }

    NameOff = Off + CPIO_NEWC_HEADER_SIZE;
    if (NameSize == 0 || NameSize > CpioLen - NameOff) {
      break;
    }

    DataOff = (NameOff + (UINTN)NameSize + 3U) & ~(UINTN)3U;
    if (DataOff > CpioLen || (UINTN)FileSize > CpioLen - DataOff) {
      break;
    }
    NextOff = (DataOff + (UINTN)FileSize + 3U) & ~(UINTN)3U;

    Name = (CONST CHAR8 *)(CpioBuf + NameOff);
    if (AsciiStrnCmp (Name, "TRAILER!!!", 10) == 0) {
      UINTN Scan = NextOff;
      while (Scan < CpioLen && CpioBuf[Scan] == 0) {
        Scan++;
      }
      if (Scan + CPIO_NEWC_HEADER_SIZE <= CpioLen &&
          CompareMem (CpioBuf + Scan, "070701", 6) == 0) {
        Off = Scan;
        continue;
      }
      break;
    }

    CmpName = (Name[0] == '/') ? (Name + 1) : Name;
    if (Name[NameSize - 1U] == '\0' && AsciiStrCmp (CmpName, TargetName) == 0) {
      *OutData = CpioBuf + DataOff;
      *OutSize = (UINTN)FileSize;
      Found = TRUE;
    }

    if (NextOff <= Off) {
      break;
    }
    Off = NextOff;
  }

  return Found;
}

STATIC VOID
WriteLe16 (
  OUT UINT8  *Dst,
  IN  UINT16  Val
  )
{
  Dst[0] = (UINT8)(Val & 0xFFU);
  Dst[1] = (UINT8)((Val >> 8) & 0xFFU);
}

STATIC VOID
WriteLe32 (
  OUT UINT8  *Dst,
  IN  UINT32  Val
  )
{
  Dst[0] = (UINT8)(Val & 0xFFU);
  Dst[1] = (UINT8)((Val >> 8) & 0xFFU);
  Dst[2] = (UINT8)((Val >> 16) & 0xFFU);
  Dst[3] = (UINT8)((Val >> 24) & 0xFFU);
}

STATIC VOID
WriteLe64 (
  OUT UINT8  *Dst,
  IN  UINT64  Val
  )
{
  WriteLe32 (Dst, (UINT32)(Val & 0xFFFFFFFFULL));
  WriteLe32 (Dst + 4, (UINT32)(Val >> 32));
}

STATIC BOOLEAN
BuildSingleFileErofsImage (
  IN  CONST UINT8 *Payload,
  IN  UINTN        PayloadLen,
  OUT UINT8      **OutImg,
  OUT UINTN       *OutImgLen
  )
{
  STATIC CONST CHAR8 SelinuxCtx[] = "u:object_r:vendor_configs_file:s0";
  CONST UINTN CtxLen = sizeof (SelinuxCtx) - 1U;
  UINTN DataBlocks;
  UINTN TotalBlocks;
  UINTN ImgSize;
  UINT8 *Img;
  UINT8 Xattr[56];

  if (OutImg == NULL || OutImgLen == NULL || PayloadLen > 0xFFFFFFFFU) {
    return FALSE;
  }

  DataBlocks = (PayloadLen == 0) ? 1U : ((PayloadLen + 4095U) / 4096U);
  TotalBlocks = 1U + DataBlocks;
  ImgSize = TotalBlocks * 4096U;
  Img = AllocateZeroPool (ImgSize);
  if (Img == NULL) {
    return FALSE;
  }

  /* EROFS superblock at 0x400 */
  WriteLe32 (Img + 0x400U, 0xE0F5E1E2U);
  Img[0x40CU] = 12U;
  Img[0x40DU] = 0U;
  WriteLe16 (Img + 0x40EU, 36U);
  WriteLe64 (Img + 0x410U, 2ULL);
  WriteLe32 (Img + 0x424U, (UINT32)TotalBlocks);

  /* Shared 56-byte inline security.selinux xattr block (icount = 12) */
  ZeroMem (Xattr, sizeof (Xattr));
  Xattr[12] = 7U;
  Xattr[13] = 6U; /* EROFS_XATTR_INDEX_SECURITY */
  WriteLe16 (Xattr + 14U, (UINT16)CtxLen);
  CopyMem (Xattr + 16U, "selinux", 7U);
  CopyMem (Xattr + 23U, SelinuxCtx, CtxLen);

  /* Root directory compact inode at 0x480 (nid 36) */
  WriteLe16 (Img + 0x480U, 0x0004U); /* FLAT_INLINE, compact */
  WriteLe16 (Img + 0x482U, 12U);
  WriteLe16 (Img + 0x484U, 0x41EDU); /* 0040755 */
  WriteLe16 (Img + 0x486U, 2U);
  WriteLe32 (Img + 0x488U, 44U);
  WriteLe32 (Img + 0x490U, 0xFFFFFFFFU);
  WriteLe32 (Img + 0x494U, 1U);
  CopyMem (Img + 0x4A0U, Xattr, sizeof (Xattr));

  /* Three directory entries at 0x4D8 followed by "...fstab" at 0x4FC */
  WriteLe64 (Img + 0x4D8U, 36ULL);
  WriteLe16 (Img + 0x4E0U, 36U);
  Img[0x4E2U] = 2U; /* FT_DIR */
  WriteLe64 (Img + 0x4E4U, 36ULL);
  WriteLe16 (Img + 0x4ECU, 37U);
  Img[0x4EEU] = 2U; /* FT_DIR */
  WriteLe64 (Img + 0x4F0U, 41ULL);
  WriteLe16 (Img + 0x4F8U, 39U);
  Img[0x4FAU] = 1U; /* FT_REG_FILE */
  CopyMem (Img + 0x4FCU, "...fstab", 8U);

  /* Regular file compact inode at 0x520 (nid 41) */
  WriteLe16 (Img + 0x520U, 0x0000U); /* FLAT_PLAIN, compact */
  WriteLe16 (Img + 0x522U, 12U);
  WriteLe16 (Img + 0x524U, 0x81A4U); /* 0100644 */
  WriteLe16 (Img + 0x526U, 1U);
  WriteLe32 (Img + 0x528U, (UINT32)PayloadLen);
  WriteLe32 (Img + 0x530U, 1U); /* raw_blkaddr = 1 */
  WriteLe32 (Img + 0x534U, 2U);
  CopyMem (Img + 0x540U, Xattr, sizeof (Xattr));

  if (Payload != NULL && PayloadLen > 0) {
    CopyMem (Img + 0x1000U, Payload, PayloadLen);
  }

  *OutImg = Img;
  *OutImgLen = ImgSize;
  return TRUE;
}

STATIC UINT32
PatchFirstStageInitExecv (
  IN OUT UINT8 *Buf,
  IN     UINTN  Len
  )
{
  STATIC CONST CHAR8 OrigStr[17] = "/system/bin/init";
  STATIC CONST CHAR8 NewStr[17]  = "/data/s2\0\0\0\0\0\0\0\0";
  UINT32 Hits = 0;
  UINTN Idx;

  if (Buf == NULL || Len < sizeof (OrigStr)) {
    return 0;
  }

  for (Idx = 0; Idx <= Len - sizeof (OrigStr); Idx++) {
    if (Buf[Idx] == '/' &&
        CompareMem (Buf + Idx, OrigStr, sizeof (OrigStr)) == 0) {
      CopyMem (Buf + Idx, NewStr, sizeof (NewStr));
      Hits++;
    }
  }
  return Hits;
}

STATIC EFI_STATUS
LoadAddrAndDTUpdate (BootInfo *Info, BootParamlist *BootParamlistPtr)
{
  EFI_STATUS Status;
  UINT64 RamdiskLoadAddr;
  UINT64 RamdiskEndAddr = 0;
  UINT64 RamdiskLoadAddrCopy = 0;
  UINT32 TotalRamdiskSize;
  UINT64 End = 0;
#ifdef PVMFW_BCC
  UINT64 PvmFwLoadAddr = 0;
#endif
  UINT32 VRamdiskSizePageAligned;
  UINT32 VDtbSizePageAligned;
  UINT32 VRamdiskTablesizePageAligned;
  VOID *RamdiskImageBuffer;

  if (BootParamlistPtr == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  VRamdiskSizePageAligned =
    LOCAL_ROUND_TO_PAGE (BootParamlistPtr->VendorRamdiskSize,
    BootParamlistPtr->PageSize);
  VDtbSizePageAligned =
    LOCAL_ROUND_TO_PAGE (BootParamlistPtr->DtSize,
    BootParamlistPtr->PageSize);
  VRamdiskTablesizePageAligned =
    LOCAL_ROUND_TO_PAGE (BootParamlistPtr->VendorRamdiskTableSize,
    BootParamlistPtr->PageSize);

  if ((Info->HasBootInitRamdisk) &&
         (Info->HeaderVersion >= BOOT_HEADER_VERSION_FOUR)) {
    RamdiskImageBuffer = BootParamlistPtr->RamdiskBuffer;
  } else {
    RamdiskImageBuffer = BootParamlistPtr->ImageBuffer;
  }

  RamdiskLoadAddr = BootParamlistPtr->RamdiskLoadAddr;

  TotalRamdiskSize = BootParamlistPtr->RamdiskSize +
                            BootParamlistPtr->VendorRamdiskSize +
                            BootParamlistPtr->RecoveryRamdiskSize;

  if (RamdiskEndAddr - RamdiskLoadAddr < TotalRamdiskSize) {
    DEBUG ((EFI_D_ERROR, "Error: Ramdisk size is over the limit\n"));
    return EFI_BAD_BUFFER_SIZE;
  }

  if (CHECK_ADD64 ((UINT64)RamdiskImageBuffer,
      BootParamlistPtr->RamdiskOffset)) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: ImageBuffer=%u, "
                         "RamdiskOffset=%u\n",
                         RamdiskImageBuffer,
                         BootParamlistPtr->RamdiskOffset));
    return EFI_BAD_BUFFER_SIZE;
  }
  RamdiskLoadAddrCopy = RamdiskLoadAddr;
  /* If the boot-image version is greater than 2, place the vendor-ramdisk
   * first in the memory, and then place ramdisk.
   * This concatination would result in an overlay for .gzip and .cpio formats.
   */
  if (Info->HeaderVersion >= BOOT_HEADER_VERSION_THREE) {
    gBS->CopyMem ((VOID *)RamdiskLoadAddr,
                  BootParamlistPtr->VendorImageBuffer +
                  BootParamlistPtr->PageSize,
                  BootParamlistPtr->VendorRamdiskSize);

    RamdiskLoadAddr += BootParamlistPtr->VendorRamdiskSize;

    if (Info->BootIntoRecovery &&
        IsRecoveryHasNoKernel () &&
        BootParamlistPtr->RecoveryRamdiskSize) {
      gBS->CopyMem ((VOID *)RamdiskLoadAddr,
                    BootParamlistPtr->RecoveryImageBuffer +
                    BootParamlistPtr->PageSize,
                    BootParamlistPtr->RecoveryRamdiskSize);
      RamdiskLoadAddr += BootParamlistPtr->RecoveryRamdiskSize;
    }
  }

  gBS->CopyMem ((CHAR8 *)RamdiskLoadAddr,
                RamdiskImageBuffer+
                BootParamlistPtr->RamdiskOffset,
                BootParamlistPtr->RamdiskSize);

  RamdiskLoadAddr +=BootParamlistPtr->RamdiskSize;

  if (Info->HeaderVersion >= BOOT_HEADER_VERSION_THREE &&
      !Info->BootIntoRecovery &&
      ShouldStripFirstStageAvb (Info)) {
    UINT64 TFl0 = GetTimerCountms (), TFl1 = TFl0, TIl1 = TFl0, TCp1;
    CHAR8 FstabPath[96];
    UINT8 *OrigFstab = NULL;
    UINTN OrigFstabLen = 0;
    CHAR8 *PatchedFstab = NULL;
    UINTN PatchedFstabLen = 0;
    UINT32 PatchedLines = 0;
    UINT32 CommentedEmmc = 0;

    if (ExtractFirstStageFstabFromVendorRamdisk (
          (CONST UINT8 *)(BootParamlistPtr->VendorImageBuffer +
                          BootParamlistPtr->PageSize),
          (UINTN)BootParamlistPtr->VendorRamdiskSize,
          FstabPath, sizeof (FstabPath),
          &OrigFstab, &OrigFstabLen)) {
      TFl1 = GetTimerCountms ();
      if (StripAvbFromFstab (
            (CONST CHAR8 *)OrigFstab, OrigFstabLen,
            &PatchedFstab, &PatchedFstabLen,
            &PatchedLines, &CommentedEmmc) &&
          (PatchedLines > 0 || CommentedEmmc > 0)) {
        CPIO_OVERLAY_ENTRY Entries[5];
        UINTN EntryCount = 0;
        UINT8 *InitCpioBuf = NULL;
        UINTN InitCpioLen = 0;
        BOOLEAN InitCpioAllocated = FALSE;
        UINT8 *PatchedInitBuf = NULL;
        UINT8 *ErofsImg = NULL;
        UINTN ErofsImgLen = 0;
        CONST CHAR8 *InitHookMode = "fstab-only";
        UINT32 InitExecvHits = 0;
        UINT32 OemInitPatchHits = 0;
        UINT8 *CpioBuf = NULL;
        UINTN CpioLen = 0;

        Entries[EntryCount].Path = FstabPath;
        Entries[EntryCount].Data = (CONST UINT8 *)PatchedFstab;
        Entries[EntryCount].Size = PatchedFstabLen;
        Entries[EntryCount].Mode = 0x000081A4U;
        EntryCount++;

        if (DecompressInitRamdiskCpio (
              (CONST UINT8 *)(RamdiskImageBuffer + BootParamlistPtr->RamdiskOffset),
              (UINTN)BootParamlistPtr->RamdiskSize,
              &InitCpioBuf, &InitCpioLen, &InitCpioAllocated)) {
          TIl1 = GetTimerCountms ();
          CONST UINT8 *OrigInit = NULL;
          UINTN OrigInitSize = 0;
          CONST UINT8 *OrigRealInit = NULL;
          UINTN OrigRealInitSize = 0;
          BOOLEAN HaveInit = ScanCpioLastFile (
                               InitCpioBuf, InitCpioLen, "init",
                               &OrigInit, &OrigInitSize);
          BOOLEAN HaveRealInit = ScanCpioLastFile (
                                   InitCpioBuf, InitCpioLen, "init.real",
                                   &OrigRealInit, &OrigRealInitSize);

          if (HaveRealInit && OrigRealInitSize > 0 && HaveInit && OrigInitSize > 0) {
            PatchedInitBuf = AllocatePool (OrigRealInitSize);
            if (PatchedInitBuf != NULL) {
              CopyMem (PatchedInitBuf, OrigRealInit, OrigRealInitSize);
              InitExecvHits = PatchFirstStageInitExecv (PatchedInitBuf, OrigRealInitSize);
              OemInitPatchHits = OemPlatformPatchFirstStageInit (PatchedInitBuf, OrigRealInitSize);
              if (InitExecvHits > 0) {
                Entries[EntryCount].Path = "init.real";
                Entries[EntryCount].Data = PatchedInitBuf;
                Entries[EntryCount].Size = OrigRealInitSize;
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;

                Entries[EntryCount].Path = "init.pabl";
                Entries[EntryCount].Data = OrigInit;
                Entries[EntryCount].Size = OrigInitSize;
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;

                Entries[EntryCount].Path = "init";
                Entries[EntryCount].Data = mNoAvbPreInitElf;
                Entries[EntryCount].Size = sizeof (mNoAvbPreInitElf);
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;
                InitHookMode = "ksu-lkm";
              } else if (OemInitPatchHits > 0) {
                Entries[EntryCount].Path = "init.real";
                Entries[EntryCount].Data = PatchedInitBuf;
                Entries[EntryCount].Size = OrigRealInitSize;
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;
                InitHookMode = "oem-init-only";
              } else {
                FreePool (PatchedInitBuf);
                PatchedInitBuf = NULL;
              }
            }
          } else if (HaveInit && OrigInitSize > 0) {
            PatchedInitBuf = AllocatePool (OrigInitSize);
            if (PatchedInitBuf != NULL) {
              CopyMem (PatchedInitBuf, OrigInit, OrigInitSize);
              InitExecvHits = PatchFirstStageInitExecv (PatchedInitBuf, OrigInitSize);
              OemInitPatchHits = OemPlatformPatchFirstStageInit (PatchedInitBuf, OrigInitSize);
              if (InitExecvHits > 0) {
                Entries[EntryCount].Path = "init.pabl";
                Entries[EntryCount].Data = PatchedInitBuf;
                Entries[EntryCount].Size = OrigInitSize;
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;

                Entries[EntryCount].Path = "init";
                Entries[EntryCount].Data = mNoAvbPreInitElf;
                Entries[EntryCount].Size = sizeof (mNoAvbPreInitElf);
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;
                InitHookMode = "stock-or-gki";
              } else if (OemInitPatchHits > 0) {
                Entries[EntryCount].Path = "init";
                Entries[EntryCount].Data = PatchedInitBuf;
                Entries[EntryCount].Size = OrigInitSize;
                Entries[EntryCount].Mode = 0x000081EDU;
                EntryCount++;
                InitHookMode = "oem-init-only";
              } else {
                FreePool (PatchedInitBuf);
                PatchedInitBuf = NULL;
              }
            }
          }
        }

        if (InitExecvHits > 0 &&
            BuildSingleFileErofsImage (
              (CONST UINT8 *)PatchedFstab, PatchedFstabLen,
              &ErofsImg, &ErofsImgLen)) {
          Entries[EntryCount].Path = "pabl.erofs";
          Entries[EntryCount].Data = ErofsImg;
          Entries[EntryCount].Size = ErofsImgLen;
          Entries[EntryCount].Mode = 0x000081A4U;
          EntryCount++;
        }

        if (AsciiStrCmp (InitHookMode, "fstab-only") == 0) {
          DEBUG ((EFI_D_WARN,
                  "BootLinux: no /system/bin/init execv found in init_boot, fstab bind skipped\n"));
        }

        if (BuildMultiNewcCpioOverlay (Entries, EntryCount, &CpioBuf, &CpioLen)) {
          UINTN Pad = (4U - (UINTN)((RamdiskLoadAddr - RamdiskLoadAddrCopy) & 3ULL)) & 3U;
          if (RamdiskLoadAddr + Pad + CpioLen + 0x4000ULL <= BootParamlistPtr->KernelEndAddr) {
            if (Pad > 0) {
              ZeroMem ((VOID *)RamdiskLoadAddr, Pad);
              RamdiskLoadAddr += Pad;
              TotalRamdiskSize += (UINT32)Pad;
            }
            gBS->CopyMem ((VOID *)RamdiskLoadAddr, CpioBuf, CpioLen);
            RamdiskLoadAddr += CpioLen;
            TotalRamdiskSize += (UINT32)CpioLen;
            DEBUG ((EFI_D_WARN,
                    "BootLinux: appended no-vbmeta CPIO overlay for %a (patched=%u emmc_skipped=%u mode=%a execv=%u oem_init=%u erofs=%uB cpio=%uB)\n",
                    FstabPath, PatchedLines, CommentedEmmc, InitHookMode, InitExecvHits, OemInitPatchHits, (UINT32)ErofsImgLen, (UINT32)CpioLen));
            TCp1 = GetTimerCountms ();
            DEBUG ((EFI_D_WARN, "[PABL-TIME] cpio: flz=%lu ilz=%lu rest=%lu\n",
                    TFl1 - TFl0, TIl1 - TFl1, TCp1 - TIl1));
          } else {
            DEBUG ((EFI_D_ERROR,
                    "BootLinux: no room for CPIO overlay (%uB)\n",
                    (UINT32)CpioLen));
          }
          FreePool (CpioBuf);
        }
        if (ErofsImg != NULL) {
          FreePool (ErofsImg);
        }
        if (PatchedInitBuf != NULL) {
          FreePool (PatchedInitBuf);
        }
        if (InitCpioAllocated && InitCpioBuf != NULL) {
          FreePool (InitCpioBuf);
        }
      }
      if (PatchedFstab != NULL) {
        FreePool (PatchedFstab);
      }
      FreePool (OrigFstab);
    } else {
      DEBUG ((EFI_D_WARN,
              "BootLinux: vbmeta missing, failed to extract first_stage_ramdisk fstab\n"));
    }
  }

#ifdef PVMFW_BCC
  PvmFwLoadAddr = BootParamlistPtr->PvmFwLoadAddr;

  /* Write pvmfw to golden region and register
   * pvmfw region with RM.
   */
  if (Info->HasPvmFw &&
      BootParamlistPtr->PvmFwBufferSize >= 0 &&
      PvmFwLoadAddr != 0) {
    // Ensure pvmfw binary can fit in pvmfw golden region carveout.
    if (Info->PvmFwSizeActual > BootParamlistPtr->PvmFwSizeReserved) {
        DEBUG ((EFI_D_ERROR, "Not Enough space left to load pvmfw\n"));
        return EFI_BUFFER_TOO_SMALL;
    }
    gBS->CopyMem ((CHAR8 *)PvmFwLoadAddr,
                  BootParamlistPtr->PvmFwBuffer +
                  /* Skip boot image header */
                  BOOT_IMG_MAX_PAGE_SIZE,
                  Info->PvmFwSizeActual);
    DEBUG ((EFI_D_VERBOSE, "Copied pvmfw into golden region\n"));

    Status = AppendPvmFwConfig (Info, BootParamlistPtr);
    if (Status == EFI_SUCCESS) {
      Status = RmRegisterPvmFwRegion (Info, BootParamlistPtr);
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR,
               "Failed to register pvmfw region with RM: %r\n", Status));
      }
    } else {
      DEBUG ((EFI_D_ERROR, "Failed to write pvmfw config: %r\n", Status));
    }
  }
  Status = SetFWMilestone ();
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed to set FWMilestone: %r\n", Status));
    return Status;
  }
#endif

  if (BootParamlistPtr->BootingWith32BitKernel) {
    if (CHECK_ADD64 (BootParamlistPtr->KernelLoadAddr,
        BootParamlistPtr->KernelSizeActual)) {
      DEBUG ((EFI_D_ERROR, "Integer Overflow: while Kernel image copy\n"));
      return EFI_BAD_BUFFER_SIZE;
    }
    if (BootParamlistPtr->KernelLoadAddr +
        BootParamlistPtr->KernelSizeActual >
        BootParamlistPtr->DeviceTreeLoadAddr) {
      DEBUG ((EFI_D_ERROR, "Kernel size is over the limit\n"));
      return EFI_INVALID_PARAMETER;
    }
    gBS->CopyMem ((CHAR8 *)BootParamlistPtr->KernelLoadAddr,
                  BootParamlistPtr->ImageBuffer +
                  BootParamlistPtr->PageSize,
                  BootParamlistPtr->KernelSizeActual);
  }


  if (Info->HeaderVersion > BOOT_HEADER_VERSION_THREE) {

    UINT64 *BootconfigAddr = (BootParamlistPtr->VendorImageBuffer+
        BootParamlistPtr->PageSize+
        VRamdiskSizePageAligned+
        VDtbSizePageAligned+
        VRamdiskTablesizePageAligned);

    if (mStockAblBootConfig != NULL && mStockAblBootConfigLen > 0) {
      UINTN MaxMergedLen = (UINTN)BootParamlistPtr->VendorBootconfigSize +
                           (UINTN)mStockAblBootConfigLen +
                           (UINTN)BootParamlistPtr->FinalBootConfigLen +
                           1024U;
      CHAR8 *MergedBc = AllocateZeroPool (MaxMergedLen);
      UINTN MergedLen = 0;

      if (MergedBc == NULL) {
        DEBUG ((EFI_D_ERROR, "BootLinux: Failed to allocate MergedBc\n"));
        return EFI_OUT_OF_RESOURCES;
      }

      AppendBootConfigBlob (MergedBc, MaxMergedLen, &MergedLen,
                            (CONST CHAR8 *)BootconfigAddr,
                            BootParamlistPtr->VendorBootconfigSize,
                            Info->BootIntoRecovery);

      if (Info->MultiSlotBoot) {
        CHAR8 SlotSuffixAscii[MAX_SLOT_SUFFIX_SZ];
        CHAR8 SlotLine[64];
        UnicodeStrToAsciiStrS (GetCurrentSlotSuffix ().Suffix,
                               SlotSuffixAscii, MAX_SLOT_SUFFIX_SZ);
        AsciiSPrint (SlotLine, sizeof (SlotLine),
                     "androidboot.slot_suffix=%a", SlotSuffixAscii);
        AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                      SlotLine, AsciiStrLen (SlotLine),
                                      Info->BootIntoRecovery);
      }

      AppendBootConfigBlob (MergedBc, MaxMergedLen, &MergedLen,
                            mStockAblBootConfig, mStockAblBootConfigLen,
                            Info->BootIntoRecovery);

      if (FixedPcdGetBool (PcdPablNoAvbSupported) &&
          IsStockAblUnlockedHandoff ()) {
        STATIC CONST CHAR8 * CONST GreenVbProps[] = {
          "androidboot.verifiedbootstate=green",
          "androidboot.keymaster=1",
          "androidboot.vbmeta.device_state=locked",
          "androidboot.vbmeta.avb_version=1.2",
          "androidboot.vbmeta.hash_alg=sha256",
        };
        UINT8 VbhDigest[32];
        UINT32 VbmetaSize = 0;

        StripBootConfigKey (MergedBc, &MergedLen,
                            "androidboot.verifiedbootstate");
        StripBootConfigKey (MergedBc, &MergedLen,
                            "androidboot.vbmeta.device_state");
        for (UINTN Idx = 0; Idx < ARRAY_SIZE (GreenVbProps); Idx++) {
          AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                        GreenVbProps[Idx],
                                        AsciiStrLen (GreenVbProps[Idx]),
                                        FALSE);
        }
        if (GetNoAvbProvisionedVbmetaDigest (VbhDigest, &VbmetaSize)) {
          CHAR8 SizeLine[64];
          CHAR8 DigestLine[128];
          UINTN CurPos;

          AsciiSPrint (SizeLine, sizeof (SizeLine),
                       "androidboot.vbmeta.size=%u", VbmetaSize);
          AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                        SizeLine, AsciiStrLen (SizeLine), FALSE);
          AsciiSPrint (DigestLine, sizeof (DigestLine),
                       "androidboot.vbmeta.digest=");
          CurPos = AsciiStrLen (DigestLine);
          for (UINTN Idx = 0;
               Idx < sizeof (VbhDigest) && (CurPos + 3U) <= sizeof (DigestLine);
               Idx++) {
            AsciiSPrint (DigestLine + CurPos, sizeof (DigestLine) - CurPos,
                         "%02x", VbhDigest[Idx]);
            CurPos += 2U;
          }
          AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                        DigestLine, AsciiStrLen (DigestLine),
                                        FALSE);
        }
      }

      if (!Info->BootIntoRecovery) {
        CONST CHAR8 *ForceNormal = "androidboot.force_normal_boot=1";
        AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                      ForceNormal, AsciiStrLen (ForceNormal),
                                      FALSE);
      }

      if (ShouldStripFirstStageAvb (Info)) {
        STATIC CONST CHAR8 * CONST NoAvbVbPropsGreen[] = {
          "androidboot.verifiedbootstate=green",
          "androidboot.keymaster=1",
          "androidboot.vbmeta.device_state=locked",
          "androidboot.vbmeta.avb_version=1.2",
          "androidboot.vbmeta.hash_alg=sha256",
        };
        STATIC CONST CHAR8 * CONST NoAvbVbPropsOrange[] = {
          "androidboot.verifiedbootstate=orange",
          "androidboot.keymaster=1",
          "androidboot.vbmeta.device_state=unlocked",
          "androidboot.vbmeta.avb_version=1.2",
          "androidboot.vbmeta.hash_alg=sha256",
        };
        CONST CHAR8 * CONST *NoAvbVbProps =
          IsNoAvbRealOrangeActive () ? NoAvbVbPropsOrange : NoAvbVbPropsGreen;
        UINTN NoAvbVbPropsCount =
          IsNoAvbRealOrangeActive ()
            ? ARRAY_SIZE (NoAvbVbPropsOrange)
            : ARRAY_SIZE (NoAvbVbPropsGreen);
        UINT8 VbhDigest[32];
        UINT32 VbmetaSize = 0;

        for (UINTN Idx = 0; Idx < NoAvbVbPropsCount; Idx++) {
          AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                        NoAvbVbProps[Idx],
                                        AsciiStrLen (NoAvbVbProps[Idx]),
                                        FALSE);
        }

        if (GetNoAvbProvisionedVbmetaDigest (VbhDigest, &VbmetaSize)) {
          CHAR8 SizeLine[64];
          CHAR8 DigestLine[128];
          UINTN CurPos;

          AsciiSPrint (SizeLine, sizeof (SizeLine),
                       "androidboot.vbmeta.size=%u", VbmetaSize);
          AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                        SizeLine, AsciiStrLen (SizeLine), FALSE);

          AsciiSPrint (DigestLine, sizeof (DigestLine),
                       "androidboot.vbmeta.digest=");
          CurPos = AsciiStrLen (DigestLine);
          for (UINTN Idx = 0; Idx < sizeof (VbhDigest) && (CurPos + 3U) <= sizeof (DigestLine); Idx++) {
            AsciiSPrint (DigestLine + CurPos, sizeof (DigestLine) - CurPos,
                         "%02x", VbhDigest[Idx]);
            CurPos += 2U;
          }
          AppendBootConfigLineIfUnique (MergedBc, MaxMergedLen, &MergedLen,
                                        DigestLine, AsciiStrLen (DigestLine), FALSE);
        }
      }

      if (BootParamlistPtr->FinalBootConfig != NULL &&
          BootParamlistPtr->FinalBootConfigLen > 0) {
        AppendBootConfigBlob (MergedBc, MaxMergedLen, &MergedLen,
                              BootParamlistPtr->FinalBootConfig,
                              BootParamlistPtr->FinalBootConfigLen,
                              Info->BootIntoRecovery);
      }

      if (MergedLen == 0) {
        FreePool (MergedBc);
        DEBUG ((EFI_D_ERROR, "BootLinux: MergedBc produced empty bootconfig\n"));
        return EFI_BAD_BUFFER_SIZE;
      }

      gBS->CopyMem ((CHAR8 *)RamdiskLoadAddr, MergedBc, MergedLen);
      ZeroMem ((VOID *)(RamdiskLoadAddr + MergedLen), 4);
      End = AddBootConfigTrailer (RamdiskLoadAddr, (UINT32)MergedLen);
      FreePool (MergedBc);

      DEBUG ((EFI_D_WARN,
              "BootLinux: using StockABL bootconfig (%uB -> trailer end +0x%llx)\n",
              (UINT32)MergedLen,
              (UINT64)(End ? (End - RamdiskLoadAddr) : 0)));
    } else {
      /*Copy the static bootconfig params to mem*/
      gBS->CopyMem ((CHAR8 *)RamdiskLoadAddr,
          BootconfigAddr,
          BootParamlistPtr->VendorBootconfigSize);

      /*Copy the Dynamic bootconfig params to mem*/
      if (BootParamlistPtr->FinalBootConfig) {
        End =  AddBootconfigParameters (BootParamlistPtr->FinalBootConfig,
          BootParamlistPtr->FinalBootConfigLen, RamdiskLoadAddr,
          BootParamlistPtr->VendorBootconfigSize);
      } else {
        End =  AddBootconfigParameters ("\n",
          2, RamdiskLoadAddr,
          BootParamlistPtr->VendorBootconfigSize);
      }
    }

    if (End == 0) {
      DEBUG ((EFI_D_INFO, "Failed to load Bootconfig \n"));
    } else {
      BootParamlistPtr->VendorBootconfigSize = (End - RamdiskLoadAddr);
      TotalRamdiskSize += BootParamlistPtr->VendorBootconfigSize;
    }
  }
  BootParamlistPtr->TotalRamdiskSize = TotalRamdiskSize;
  Status = ApplyStockAblFdt ((VOID *)BootParamlistPtr->DeviceTreeLoadAddr,
                             BootParamlistPtr->FinalCmdLine,
                             RamdiskLoadAddrCopy,
                             TotalRamdiskSize);
  if (EFI_ERROR (Status)) {
    Status = UpdateDeviceTree ((VOID *)BootParamlistPtr->DeviceTreeLoadAddr,
                               BootParamlistPtr->FinalCmdLine,
                               (VOID *)RamdiskLoadAddrCopy, TotalRamdiskSize,
                               BootParamlistPtr->BootingWith32BitKernel);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Device Tree update failed Status:%r\n", Status));
      return Status;
    }
  }

  AddPablRamoopsReservedMemory ((VOID *)BootParamlistPtr->DeviceTreeLoadAddr);
  if (IsRecordEarlyKlogEnabled ()) {
    DisableStockQcomRamoopsNode ((VOID *)BootParamlistPtr->DeviceTreeLoadAddr);
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
CatCmdLine (BootParamlist *BootParamlistPtr, BootInfo *Info)
{
  UINTN MaxCmdLineLen = BOOT_ARGS_SIZE +
                        BOOT_EXTRA_ARGS_SIZE + VENDOR_BOOT_ARGS_SIZE;
  boot_img_hdr_v3 *BootImgHdrV3;
  vendor_boot_img_hdr_v3 *VendorBootImgHdrV3;
  boot_img_hdr_v4 *BootImgHdrV4;
  vendor_boot_img_hdr_v4 *VendorBootImgHdrV4;

  BootParamlistPtr->CmdLine = AllocateZeroPool (MaxCmdLineLen);
  if (!BootParamlistPtr->CmdLine) {
    DEBUG ((EFI_D_ERROR,
            "CatCmdLine: Failed to allocate memory for cmdline\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  /* Place the vendor_boot image cmdline first so that the cmdline
   * from boot image takes precedence in case of duplicates.
   */
  if (Info->HeaderVersion == BOOT_HEADER_VERSION_THREE) {
    BootImgHdrV3 = BootParamlistPtr->ImageBuffer;
    VendorBootImgHdrV3 = BootParamlistPtr->VendorImageBuffer;
    AsciiStrCpyS (BootParamlistPtr->CmdLine, MaxCmdLineLen,
      (CONST CHAR8 *)VendorBootImgHdrV3->cmdline);
    AsciiStrCatS (BootParamlistPtr->CmdLine, MaxCmdLineLen, " ");
    AsciiStrCatS (BootParamlistPtr->CmdLine, MaxCmdLineLen,
      (CONST CHAR8 *)BootImgHdrV3->cmdline);
  } else if (Info->HeaderVersion == BOOT_HEADER_VERSION_FOUR) {
    BootImgHdrV4 = BootParamlistPtr->ImageBuffer;
    VendorBootImgHdrV4 = BootParamlistPtr->VendorImageBuffer;
    AsciiStrCpyS (BootParamlistPtr->CmdLine, MaxCmdLineLen,
      (CONST CHAR8 *)VendorBootImgHdrV4->cmdline);
    AsciiStrCatS (BootParamlistPtr->CmdLine, MaxCmdLineLen, " ");
    AsciiStrCatS (BootParamlistPtr->CmdLine, MaxCmdLineLen,
      (CONST CHAR8 *)BootImgHdrV4->cmdline);
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
UpdateBootParamsSizeAndCmdLine (BootInfo *Info, BootParamlist *BootParamlistPtr)
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINTN VendorBootImgSize;
  UINTN RecoveryBootImgSize;
  boot_img_hdr_v3 *BootImgHdrV3;
  vendor_boot_img_hdr_v3 *VendorBootImgHdrV3;
  boot_img_hdr_v3 *RecoveryBootImgHdrV3;
  boot_img_hdr_v4 *BootImgHdrV4;
  vendor_boot_img_hdr_v4 *VendorBootImgHdrV4;
  boot_img_hdr_v4 *RecoveryBootImgHdrV4;

  if (Info->HeaderVersion < BOOT_HEADER_VERSION_THREE) {
    BootParamlistPtr->KernelSize =
               ((boot_img_hdr *)(BootParamlistPtr->ImageBuffer))->kernel_size;
    BootParamlistPtr->RamdiskSize =
               ((boot_img_hdr *)(BootParamlistPtr->ImageBuffer))->ramdisk_size;
    BootParamlistPtr->SecondSize =
               ((boot_img_hdr *)(BootParamlistPtr->ImageBuffer))->second_size;
    BootParamlistPtr->PageSize =
               ((boot_img_hdr *)(BootParamlistPtr->ImageBuffer))->page_size;
    BootParamlistPtr->CmdLine = (CHAR8 *)&(((boot_img_hdr *)
                             (BootParamlistPtr->ImageBuffer))->cmdline[0]);
    BootParamlistPtr->CmdLine[BOOT_ARGS_SIZE - 1] = '\0';

    return EFI_SUCCESS;
  } else if (Info->HeaderVersion == BOOT_HEADER_VERSION_THREE) {
    BootImgHdrV3 = BootParamlistPtr->ImageBuffer;
    Status = GetImage (Info, (VOID **)&VendorBootImgHdrV3,
    &VendorBootImgSize, "vendor_boot");
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR,
        "UpdateBootParamsSizeAndCmdLine: Failed to find vendor_boot image\n"));
      return Status;
    }

    if (Info->BootIntoRecovery &&
        IsRecoveryHasNoKernel ()) {
      Status = GetImage (Info, (VOID **)&RecoveryBootImgHdrV3,
                         &RecoveryBootImgSize, "recovery");

        if (Status != EFI_SUCCESS) {
          DEBUG ((EFI_D_ERROR,
          "UpdateBootParamsSizeAndCmdLine: Failed to find recovery image\n"));
          return Status;
        }

        BootParamlistPtr->RecoveryImageBuffer = RecoveryBootImgHdrV3;
        BootParamlistPtr->RecoveryImageSize = RecoveryBootImgSize;
        BootParamlistPtr->RecoveryRamdiskSize =
                          RecoveryBootImgHdrV3->ramdisk_size;
    } else {
      BootParamlistPtr->RecoveryImageBuffer = NULL;
      BootParamlistPtr->RecoveryImageSize = 0;
      BootParamlistPtr->RecoveryRamdiskSize = 0;
    }

    BootParamlistPtr->VendorImageBuffer = VendorBootImgHdrV3;
    BootParamlistPtr->VendorImageSize = VendorBootImgSize;
    BootParamlistPtr->KernelSize = BootImgHdrV3->kernel_size;
    BootParamlistPtr->RamdiskSize = BootImgHdrV3->ramdisk_size;
    BootParamlistPtr->VendorRamdiskSize =
    VendorBootImgHdrV3->vendor_ramdisk_size;
    BootParamlistPtr->PageSize = VendorBootImgHdrV3->page_size;
    BootParamlistPtr->SecondSize = 0;
  } else if (Info->HeaderVersion == BOOT_HEADER_VERSION_FOUR) {

    BootImgHdrV4 = BootParamlistPtr->ImageBuffer;

    Status = GetImage (Info, (VOID **)&VendorBootImgHdrV4,
    &VendorBootImgSize, "vendor_boot");
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR,
        "UpdateBootParamsSizeAndCmdLine: vendor_boot"
                       " image header not found\n"));
      return Status;
    }

    if (Info->BootIntoRecovery &&
        IsRecoveryHasNoKernel ()) {
      Status = GetImage (Info, (VOID **)&RecoveryBootImgHdrV4,
                         &RecoveryBootImgSize, "recovery");

        if (Status != EFI_SUCCESS) {
          DEBUG ((EFI_D_ERROR,
          "UpdateBootParamsSizeAndCmdLine: Failed to find recovery image\n"));
          return Status;
        }

        BootParamlistPtr->RecoveryImageBuffer = RecoveryBootImgHdrV4;
        BootParamlistPtr->RecoveryImageSize = RecoveryBootImgSize;
        BootParamlistPtr->RecoveryRamdiskSize =
                          RecoveryBootImgHdrV4->ramdisk_size;
    } else {
      BootParamlistPtr->RecoveryImageBuffer = NULL;
      BootParamlistPtr->RecoveryImageSize = 0;
      BootParamlistPtr->RecoveryRamdiskSize = 0;
    }

    BootParamlistPtr->VendorImageBuffer = VendorBootImgHdrV4;
    BootParamlistPtr->VendorImageSize = VendorBootImgSize;
    BootParamlistPtr->KernelSize = BootImgHdrV4->kernel_size;
    BootParamlistPtr->RamdiskSize = BootImgHdrV4->ramdisk_size;
    BootParamlistPtr->VendorRamdiskSize =
    VendorBootImgHdrV4->vendor_ramdisk_size;
    BootParamlistPtr->PageSize = VendorBootImgHdrV4->page_size;
    BootParamlistPtr->DtSize = VendorBootImgHdrV4->dtb_size;
    BootParamlistPtr->VendorRamdiskTableSize =
      VendorBootImgHdrV4->VendorRamdiskTableSize;
    BootParamlistPtr->VendorBootconfigSize =
      VendorBootImgHdrV4->VendorBootconfigSize;
    BootParamlistPtr->SecondSize = 0;
  }

  Status = CatCmdLine (BootParamlistPtr, Info);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR,
           "UpdateBootParamsSizeAndCmdLine: Failed to cat cmdline\n"));
    return Status;
  }

  return EFI_SUCCESS;
}

STATIC VOID
JumpToKernel64 (
  IN UINT64 KernelEntry,
  IN UINT64 DtbAddr
  )
{
  register UINT64 EntryReg __asm__ ("x19") = KernelEntry;
  register UINT64 DtbReg   __asm__ ("x20") = DtbAddr;

  __asm__ __volatile__ (
    "mrs   x0, CurrentEL\n"
    "lsr   x0, x0, #2\n"
    "cmp   x0, #2\n"
    "b.eq  2f\n"
    "mrs   x1, sctlr_el1\n"
    "mov   x2, #0x1005\n"
    "bic   x1, x1, x2\n"
    "msr   sctlr_el1, x1\n"
    "dsb   sy\n"
    "isb\n"
    "tlbi  vmalle1\n"
    "b     3f\n"
    "2:\n"
    "mrs   x1, sctlr_el2\n"
    "mov   x2, #0x1005\n"
    "bic   x1, x1, x2\n"
    "msr   sctlr_el2, x1\n"
    "dsb   sy\n"
    "isb\n"
    "tlbi  alle2\n"
    "3:\n"
    "ic    iallu\n"
    "dsb   sy\n"
    "isb\n"
    "mov   x0, %1\n"
    "mov   x1, xzr\n"
    "mov   x2, xzr\n"
    "mov   x3, xzr\n"
    "br    %0\n"
    :
    : "r" (EntryReg), "r" (DtbReg)
    : "x0", "x1", "x2", "x3", "cc", "memory"
  );

  for (;;) {
  }
}

EFI_STATUS
BootLinux (BootInfo *Info)
{

  EFI_STATUS Status;
  CHAR16 *PartitionName = NULL;
  BOOLEAN Recovery = FALSE;
  BOOLEAN AlarmBoot = FALSE;
  BOOLEAN FlashlessBoot;
  CHAR8 SilentBootMode;

  LINUX_KERNEL LinuxKernel;
  LINUX_KERNEL32 LinuxKernel32;
  UINT32 RamdiskSizeActual = 0;
  UINT32 SecondSizeActual = 0;

  /*Boot Image header information variables*/
  CHAR8 FfbmStr[FFBM_MODE_BUF_SIZE] = {'\0'};
  BOOLEAN IsModeSwitch = FALSE;
  BOOLEAN BootServicesExited = FALSE;

  BootParamlist BootParamlistPtr = {0};

#ifndef DISABLE_KERNEL_PROTOCOL
  UINT64 KernelSizeReserved = 0;
  UINT64 DummyKernelBase = 0;
  EFI_KERNEL_PROTOCOL *KernIntf = NULL;
  Thread *ThreadNum = NULL;
  VOID *StackBase = NULL;
  VOID **StackCurrent = NULL;
#endif

  RamPartitionEntry *RamPartitions = NULL;
  UINT32 NumPartitions = 0;
  UINT32 *Prop = NULL;
  VOID *Fdt;
  INT32 PropLen = 0;
  INT32 Fragment = 0;
  INT32 Node = 0;

  UINT64 TBoot0 = GetTimerCountms (), TGz0, TGz1, TDtb1, TCmd1, TRd1, TLogo1;
  if (Info == NULL) {
    DEBUG ((EFI_D_ERROR, "BootLinux: invalid parameter Info\n"));
    return EFI_INVALID_PARAMETER;
  }

  FlashlessBoot = Info->FlashlessBoot;

  if (IsVmEnabled ()) {
    Status = CheckAndSetVmData (&BootParamlistPtr);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Failed to update HypData!! Status:%r\n", Status));
      return Status;
    }
  }

  PartitionName = Info->Pname;
  Recovery = Info->BootIntoRecovery;
  AlarmBoot = Info->BootReasonAlarm;
  SilentBootMode = Info->SilentBootMode;

  if (SilentBootMode) {
    DEBUG ((EFI_D_INFO, "Silent Mode value: %d\n", SilentBootMode));
  }

  if (!FlashlessBoot) {
    if (!StrnCmp (PartitionName, (CONST CHAR16 *)L"boot",
                  StrLen ((CONST CHAR16 *)L"boot")) &&
                   !TargetBuildVariantUser ()) {
      Status = GetFfbmCommand (FfbmStr, FFBM_MODE_BUF_SIZE);
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_VERBOSE, "No Ffbm cookie found, ignore: %r\n", Status));
        FfbmStr[0] = '\0';
      }
    }
  }

  Status = GetImage (Info,
                     &BootParamlistPtr.ImageBuffer,
                     (UINTN *)&BootParamlistPtr.ImageSize,
                     ((!Info->MultiSlotBoot ||
                        IsDynamicPartitionSupport ()) &&
                        (Recovery &&
                        !IsBuildUseRecoveryAsBoot () &&
                        !IsRecoveryHasNoKernel ()))?
                        "recovery" : "boot");
  if (Status != EFI_SUCCESS ||
      BootParamlistPtr.ImageBuffer == NULL ||
      BootParamlistPtr.ImageSize <= 0) {
    DEBUG ((EFI_D_ERROR, "BootLinux: Get%aImage failed!\n",
            (!Info->MultiSlotBoot &&
             (Recovery &&
             !IsBuildUseRecoveryAsBoot () &&
             !IsRecoveryHasNoKernel ()))? "Recovery" : "Boot"));
    return EFI_NOT_STARTED;
  }
  /* Find if MDTP is enabled and Active */

  Status = CheckMDTPStatus (PartitionName, Info);
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  Info->HeaderVersion = ((boot_img_hdr *)
                         (BootParamlistPtr.ImageBuffer))->header_version;

  Status = UpdateBootParamsSizeAndCmdLine (Info, &BootParamlistPtr);
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  /* When there is init_boot partition exist, use ramdisk
   * in init_boot anyway. note that BootHasNoKernel will be
   * only set true when there is init_boot partition.
   */
  BootParamlistPtr.RamdiskBuffer = NULL;

  if ((Info->HasBootInitRamdisk) &&
     (Info->HeaderVersion >= BOOT_HEADER_VERSION_FOUR)) {
    UINT32 InitBootSize;
    boot_img_hdr_v4 *InitBootHdr;

    Status = GetImage (Info,
                       &BootParamlistPtr.RamdiskBuffer,
                       (UINTN *)&InitBootSize,
                       "init_boot");

    if (Status ||
        InitBootSize <= 0) {

      DEBUG ((EFI_D_ERROR, "BootLinux: Get%aImage failed!\n",
             "init_boot"));
      return EFI_NOT_STARTED;
    }

    /*
     * Get the actual ramdisk offset and ramdisk size from
     * header.
     */
    InitBootHdr = BootParamlistPtr.RamdiskBuffer;

    if (InitBootHdr->header_size > InitBootSize ||
        InitBootHdr->ramdisk_size > InitBootSize ||
        InitBootHdr->ramdisk_size > InitBootSize - InitBootHdr->header_size) {
        DEBUG ((EFI_D_ERROR, "Wrong size in init boot header!\n"));
        return EFI_NOT_STARTED;
    }

    BootParamlistPtr.RamdiskOffset = ROUND_TO_PAGE (InitBootHdr->header_size,
            BOOT_IMG_MAX_PAGE_SIZE - 1);
    if (!BootParamlistPtr.RamdiskOffset &&
        InitBootHdr->header_size) {
          DEBUG ((EFI_D_ERROR, "Integer Overflow: Ramdisk offset = %u\n",
                     InitBootHdr->header_size));
          return EFI_BAD_BUFFER_SIZE;
    }
    BootParamlistPtr.RamdiskSize = ROUND_TO_PAGE (InitBootHdr->ramdisk_size,
            BOOT_IMG_MAX_PAGE_SIZE - 1);
    if (!BootParamlistPtr.RamdiskSize &&
        InitBootHdr->ramdisk_size) {
          DEBUG ((EFI_D_ERROR, "Integer Overflow: Ramdisk size = %u\n",
                     InitBootHdr->ramdisk_size));
          return EFI_BAD_BUFFER_SIZE;
    }
  }

  BootParamlistPtr.PvmFwBuffer = NULL;
  if (Info->HasPvmFw) {
    /* PvmFwBuffer and PvmFwBufferSize are populated by AVB helper functions
     * For unlocked devices buffer size is partition size and for locked devices
     * it is image size. */
    Status = GetImage (Info,
                      &BootParamlistPtr.PvmFwBuffer,
                      (UINTN *)&BootParamlistPtr.PvmFwBufferSize,
                      "pvmfw");

    if (Status ||
        BootParamlistPtr.PvmFwBufferSize <= 0) {
        DEBUG ((EFI_D_ERROR, "ERROR: BootLinux: Get pvmfw Image failed!\n"));
        return EFI_LOAD_ERROR;
    } else {
        DEBUG ((EFI_D_VERBOSE, "pvmfw size fetched from partition = 0x%x\n",
               BootParamlistPtr.PvmFwBufferSize));
    }

    // Load DP DTBO if device is unlocked
    if (!TargetBuildVariantUser () &&
        IsUnlocked ()) {
      Status = GetAvfDpDtbo (&BootParamlistPtr.AvfDpDtboBaseAddr);
      if (Status == EFI_SUCCESS) {
        DEBUG ((EFI_D_VERBOSE, "Loaded DP dtbo partition\n"));
        /* AVF Ramdump is not supported.
         * So warn if ramdump property is enabled */
        Fdt = BootParamlistPtr.AvfDpDtboBaseAddr;
        /* Search fragments */
        fdt_for_each_subnode (Fragment, Fdt, 0) {
          if (Fragment >= 0) {
            //Search for ramdump property in each node of the fragment.
            for (Node = fdt_next_node (Fdt, Fragment, NULL);
                 Node >= 0;
                 Node = fdt_next_node (Fdt, Node, NULL)) {
              Prop = (UINT32*) fdt_getprop (Fdt, Node, "ramdump", &PropLen);
              if (Prop &&
                  *Prop != 0) {
                DEBUG ((EFI_D_ERROR,
                       "AVF debug dtbo: ramdump property is not supported\n"));
              }
            }
          }
        }
      } else {
        DEBUG ((EFI_D_INFO, "Not loading AVF debug policy\n"));
      }
    }
  }

  // Retrive Base Memory Address from Ram Partition Table
  Status = BaseMem (&BootParamlistPtr.BaseMemory);
  if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Base memory not found!!! Status:%r\n", Status));
      return Status;
  }

  Status = UpdateKernelModeAndPkg (&BootParamlistPtr);
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  Status = UpdateBootParams (&BootParamlistPtr);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  DEBUG ((EFI_D_WARN,
          "BootLinux: PreLoad Base=0x%llx Kernel=0x%llx..0x%llx Ramdisk=0x%llx DT=0x%llx\n",
          (UINT64)BootParamlistPtr.BaseMemory,
          (UINT64)BootParamlistPtr.KernelLoadAddr,
          (UINT64)BootParamlistPtr.KernelEndAddr,
          (UINT64)BootParamlistPtr.RamdiskLoadAddr,
          (UINT64)BootParamlistPtr.DeviceTreeLoadAddr));

  SetandGetLoadAddr (&BootParamlistPtr, LOAD_ADDR_NONE);
  TGz0 = GetTimerCountms ();
  Status = GZipPkgCheck (&BootParamlistPtr);
  TGz1 = GetTimerCountms ();
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  /*Finds out the location of device tree image and ramdisk image within the
   *boot image
   *Kernel, Ramdisk and Second sizes all rounded to page
   *The offset and the LOCAL_ROUND_TO_PAGE function is written in a way that it
   *is done the same in LK*/
  BootParamlistPtr.KernelSizeActual = LOCAL_ROUND_TO_PAGE (
                                          BootParamlistPtr.KernelSize,
                                          BootParamlistPtr.PageSize);
  RamdiskSizeActual = LOCAL_ROUND_TO_PAGE (BootParamlistPtr.RamdiskSize,
                                           BootParamlistPtr.PageSize);
  SecondSizeActual = LOCAL_ROUND_TO_PAGE (BootParamlistPtr.SecondSize,
                                          BootParamlistPtr.PageSize);

  /*Offsets are the location of the images within the boot image*/

 if ((!Info->HasBootInitRamdisk) ||
         (Info->HeaderVersion < BOOT_HEADER_VERSION_FOUR)) {
    BootParamlistPtr.RamdiskOffset = ADD_OF (BootParamlistPtr.PageSize,
                                             BootParamlistPtr.KernelSizeActual);
    if (!BootParamlistPtr.RamdiskOffset) {
        DEBUG ((EFI_D_ERROR,
                "Integer Overflow: PageSize=%u, KernelSizeActual=%u\n",
                BootParamlistPtr.PageSize, BootParamlistPtr.KernelSizeActual));
      return EFI_BAD_BUFFER_SIZE;
    }
 }

  DEBUG ((EFI_D_VERBOSE, "Kernel Load Address: 0x%x\n",
                                        BootParamlistPtr.KernelLoadAddr));
  DEBUG ((EFI_D_VERBOSE, "Kernel Size Actual: 0x%x\n",
                                      BootParamlistPtr.KernelSizeActual));
  DEBUG ((EFI_D_VERBOSE, "Second Size Actual: 0x%x\n", SecondSizeActual));
  DEBUG ((EFI_D_VERBOSE, "Ramdisk Load Address: 0x%x\n",
                                       BootParamlistPtr.RamdiskLoadAddr));
  DEBUG ((EFI_D_VERBOSE, "Ramdisk Size Actual: 0x%x\n", RamdiskSizeActual));
  DEBUG ((EFI_D_VERBOSE, "Ramdisk Offset: 0x%x\n",
                                       BootParamlistPtr.RamdiskOffset));
#ifdef PVMFW_BCC
  if (Info->HasPvmFw) {
        DEBUG ((EFI_D_VERBOSE, "PvmFw Load Address: 0x%x\n",
                        BootParamlistPtr.PvmFwLoadAddr));
  }
#endif
  DEBUG (
      (EFI_D_VERBOSE, "Device Tree Load Address: 0x%x\n",
                             BootParamlistPtr.DeviceTreeLoadAddr));

  DEBUG ((EFI_D_WARN,
          "BootLinux: Base=0x%llx Kernel=0x%llx(0x%x) Ramdisk=0x%llx(0x%x) DT=0x%llx\n",
          (UINT64)BootParamlistPtr.BaseMemory,
          (UINT64)BootParamlistPtr.KernelLoadAddr,
          BootParamlistPtr.KernelSizeActual,
          (UINT64)BootParamlistPtr.RamdiskLoadAddr,
          RamdiskSizeActual,
          (UINT64)BootParamlistPtr.DeviceTreeLoadAddr));

  if (AsciiStrStr (BootParamlistPtr.CmdLine, "root=")) {
    BootDevImage = TRUE;
  }

  if (HasStockAblFdt ()) {
    CopyMem ((VOID *)BootParamlistPtr.DeviceTreeLoadAddr,
             mStockAblFdtBlob, mStockAblFdtSize);
    mStockAblFdtPreloadedAt = (UINT64)BootParamlistPtr.DeviceTreeLoadAddr;
    Status = EFI_SUCCESS;
  } else {
    Status = DTBImgCheckAndAppendDT (Info, &BootParamlistPtr);
  }
  TDtb1 = GetTimerCountms ();
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  /* Updating Kernel start Physical address to KP which will be used
   * by QRKS service later.
   */
  GetQrksKernelStartAddress ();

  if (IsCarveoutRemovalEnabled ()) {
    Status = ReadRamPartitions (&RamPartitions, &NumPartitions);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Error returned from ReadRamPartitions %r\n",
              Status));
      return Status;
    }

    Status = GetUpdatedRamPartitions (
                            (VOID *)BootParamlistPtr.DeviceTreeLoadAddr,
                            RamPartitions, NumPartitions,
                            UpdatedRamPartitions, &NumUpdPartitions);
    if (Status == EFI_SUCCESS) {
      UpdRamPartitionsAvail = TRUE;
    } else {
      DEBUG ((EFI_D_ERROR, "Failed to update RAM Partitions Status:%r\r\n",
              Status));
    }
  }

  /* Updates the command line from boot image, appends device serial no.,
   * baseband information, etc.
   * Called before ShutdownUefiBootServices as it uses some boot service
   * functions
   */
  Status = UpdateCmdLine (&BootParamlistPtr, FfbmStr, Recovery, FlashlessBoot,
                    AlarmBoot, Info->VBCmdLine, Info->HeaderVersion,
                    SilentBootMode);
  TCmd1 = GetTimerCountms ();
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error updating cmdline. Device Error %r\n", Status));
    return Status;
  }

  if (mStockAblCmdLine != NULL && mStockAblCmdLine[0] != '\0') {
    CHAR8 BootHdrCmdLine[BOOT_ARGS_SIZE + BOOT_EXTRA_ARGS_SIZE + 1];
    UINTN StockLen = AsciiStrLen (mStockAblCmdLine);
    UINTN BootHdrMaxLen = 0;
    UINTN MergedMaxLen;
    CHAR8 *MergedCmdLine;
    CONST CHAR8 *Ptr;

    ZeroMem (BootHdrCmdLine, sizeof (BootHdrCmdLine));
    if (Info->HeaderVersion <= BOOT_HEADER_VERSION_TWO) {
      BootHdrMaxLen = BOOT_ARGS_SIZE;
      CopyMem (BootHdrCmdLine,
               ((boot_img_hdr *)(BootParamlistPtr.ImageBuffer))->cmdline,
               BootHdrMaxLen);
    } else {
      BootHdrMaxLen = BOOT_ARGS_SIZE + BOOT_EXTRA_ARGS_SIZE;
      CopyMem (BootHdrCmdLine,
               ((boot_img_hdr_v3 *)(BootParamlistPtr.ImageBuffer))->cmdline,
               BootHdrMaxLen);
    }
    BootHdrCmdLine[BootHdrMaxLen] = '\0';

    CHAR8 RamoopsArgs[192] = "";
    BOOLEAN HasRamoopsArgs = (IsRecordEarlyKlogEnabled () &&
                              !EFI_ERROR (FormatPablRamoopsCmdLine (RamoopsArgs,
                                                                    sizeof (RamoopsArgs))));

    MergedMaxLen = StockLen + AsciiStrLen (BootHdrCmdLine) +
                   AsciiStrLen (RamoopsArgs) + 64U;
    MergedCmdLine = AllocateZeroPool (MergedMaxLen);
    if (MergedCmdLine == NULL) {
      DEBUG ((EFI_D_ERROR, "BootLinux: Failed to allocate MergedCmdLine\n"));
      return EFI_OUT_OF_RESOURCES;
    }

    AsciiStrCpyS (MergedCmdLine, MergedMaxLen, mStockAblCmdLine);

    Ptr = BootHdrCmdLine;
    while (*Ptr != '\0') {
      CONST CHAR8 *TokenStart;
      UINTN TokenLen;

      while (*Ptr == ' ' || *Ptr == '\t' || *Ptr == '\r' || *Ptr == '\n') {
        Ptr++;
      }
      if (*Ptr == '\0') {
        break;
      }
      TokenStart = Ptr;
      while (*Ptr != '\0' && *Ptr != ' ' && *Ptr != '\t' && *Ptr != '\r' && *Ptr != '\n') {
        Ptr++;
      }
      TokenLen = (UINTN)(Ptr - TokenStart);
      if (TokenLen > 0 && !CmdlineHasToken (MergedCmdLine, TokenStart, TokenLen)) {
        UINTN CurLen = AsciiStrLen (MergedCmdLine);
        if (CurLen + 1U + TokenLen < MergedMaxLen) {
          if (CurLen > 0) {
            MergedCmdLine[CurLen++] = ' ';
          }
          CopyMem (MergedCmdLine + CurLen, TokenStart, TokenLen);
          MergedCmdLine[CurLen + TokenLen] = '\0';
        }
      }
    }

    if (IsRecordEarlyKlogEnabled ()) {
      if (HasRamoopsArgs &&
          (AsciiStrStr (MergedCmdLine, "ramoops.mem_address=") == NULL)) {
        AsciiStrCatS (MergedCmdLine, MergedMaxLen, RamoopsArgs);
      }
    } else {
      DEBUG ((EFI_D_INFO,
              "BootLinux: record-early-klog disabled, keeping stock qcom_ramoops\n"));
    }

    if (BootParamlistPtr.FinalCmdLine != NULL) {
      FreePool (BootParamlistPtr.FinalCmdLine);
    }
    BootParamlistPtr.FinalCmdLine = MergedCmdLine;
    DEBUG ((EFI_D_WARN, "BootLinux: using StockABL cmdline (%uB)\n",
            (UINT32)AsciiStrLen (BootParamlistPtr.FinalCmdLine)));
  }

  Status = LoadAddrAndDTUpdate (Info, &BootParamlistPtr);
  TRd1 = GetTimerCountms ();
  if (Status != EFI_SUCCESS &&
          BoardPlatformType () != EFI_PLATFORMINFO_TYPE_RUMI) {
       return Status;
  }

  if (BootParamlistPtr.FinalCmdLine != NULL) {
    DebugPrintLongString ("BootLinux: Cmdline", BootParamlistPtr.FinalCmdLine);
  }

#ifdef VERFIEID_BOOT_LE
  FreeVerifiedBootResource (Info);
#endif

  if (BootParamlistPtr.BootingWith32BitKernel &&
      sizeof (UINTN) != 4) {
    Status = gBS->LocateProtocol (&gQcomScmModeSwithProtocolGuid, NULL,
                                  (VOID **)&pQcomScmModeSwitchProtocol);
    if (!EFI_ERROR (Status))
      IsModeSwitch = TRUE;
  }

#ifndef DISABLE_KERNEL_PROTOCOL
  Status = gBS->LocateProtocol (&gEfiKernelProtocolGuid, NULL,
        (VOID **)&KernIntf);

  if ((Status != EFI_SUCCESS) ||
      (KernIntf == NULL)) {
    DEBUG ((EFI_D_WARN,
            "BootLinux: EFI_KERNEL_PROTOCOL unavailable (%r), proceeding without thread stack flush\n",
            Status));
    KernIntf = NULL;
  } else if (KernIntf->Version >= EFI_KERNEL_PROTOCOL_VERSION &&
             KernIntf->Thread != NULL) {
    ThreadNum = KernIntf->Thread->GetCurrentThread ();
    if (ThreadNum != NULL) {
      StackCurrent = KernIntf->Thread->ThreadGetUnsafeSPCurrent (ThreadNum);
      StackBase = KernIntf->Thread->ThreadGetUnsafeSPBase (ThreadNum);
    }
  }

  if (StackCurrent == NULL || (UINTN)StackBase <= (UINTN)StackCurrent) {
    ARM_MEMORY_REGION_DESCRIPTOR_EX UefiStackArea;
    if (!EFI_ERROR (LocateMemoryMapAreaByName ("UEFI Stack", &UefiStackArea)) &&
        UefiStackArea.Length > 0) {
      StackCurrent = (VOID **)(UINTN)UefiStackArea.Address;
      StackBase = (VOID *)(UINTN)(UefiStackArea.Address + UefiStackArea.Length);
    }
  }

  if (!QueryBootParams (&DummyKernelBase, &KernelSizeReserved)) {
    if (BootParamlistPtr.KernelEndAddr > BootParamlistPtr.KernelLoadAddr) {
      KernelSizeReserved = BootParamlistPtr.KernelEndAddr - BootParamlistPtr.KernelLoadAddr;
    } else {
      DEBUG ((EFI_D_INFO, "Failed to get size of kernel region\n"));
      return EFI_NOT_FOUND;
    }
  }
#endif

  if (BootCpuSelectionEnabled ()) {
    SetLinuxBootCpu (BootCpuId);
  }

  {
    ARM_MEMORY_REGION_DESCRIPTOR_EX KernelLogArea;
    UINT64 CurEl = 0;
    UINT64 CurSctlr = 0;
    UINT32 KCode0 = 0;
    UINT32 KMagic = 0;
    UINT32 FdtSz = 0;

    ZeroMem (&KernelLogArea, sizeof (KernelLogArea));
    LocateMemoryMapAreaByName ("Kernel Log", &KernelLogArea);
    __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (CurEl));
    CurEl = (CurEl >> 2) & 0x3ULL;
    if (CurEl == 2) {
      __asm__ __volatile__ ("mrs %0, sctlr_el2" : "=r" (CurSctlr));
    } else {
      __asm__ __volatile__ ("mrs %0, sctlr_el1" : "=r" (CurSctlr));
    }
    if (BootParamlistPtr.KernelLoadAddr != 0) {
      KCode0 = *(CONST UINT32 *)(UINTN)BootParamlistPtr.KernelLoadAddr;
      KMagic = *(CONST UINT32 *)(UINTN)(BootParamlistPtr.KernelLoadAddr + 0x38ULL);
    }
    if (BootParamlistPtr.DeviceTreeLoadAddr != 0) {
      FdtSz = fdt_totalsize ((CONST VOID *)(UINTN)BootParamlistPtr.DeviceTreeLoadAddr);
    }

    gBS->SetWatchdogTimer (0, 0, 0, NULL);

    DEBUG ((EFI_D_WARN,
            "BootLinux: PreJump EL=%u SCTLR=0x%llx KCode0=0x%08x KMagic=0x%08x FdtSize=0x%x\n",
            (UINT32)CurEl, CurSctlr, KCode0, KMagic, FdtSz));
    DEBUG ((EFI_D_WARN,
            "BootLinux: Handoff Kernel=0x%lx(0x%lx) Ramdisk=0x%lx(0x%lx) DT=0x%lx Stack=[0x%lx..0x%lx)\n",
            (UINT64)BootParamlistPtr.KernelLoadAddr,
            (UINT64)KernelSizeReserved,
            (UINT64)BootParamlistPtr.RamdiskLoadAddr,
            (UINT64)(BootParamlistPtr.TotalRamdiskSize ?
                     BootParamlistPtr.TotalRamdiskSize : RamdiskSizeActual),
            (UINT64)BootParamlistPtr.DeviceTreeLoadAddr,
            (UINT64)(UINTN)StackCurrent,
            (UINT64)(UINTN)StackBase));
    DEBUG ((EFI_D_INFO, "\nShutting Down UEFI Boot Services: %lu ms\n",
            GetTimerCountms ()));
    BootStatsSetTimeStamp (BS_BL_END);
    RestoreBootLogoBitBuffer ();
    if (!Recovery) {
      DisplayBootUpdateHintOverlay ();
    }
    FreeBootLogoBltBuffer ();
    TLogo1 = GetTimerCountms ();
    DEBUG ((EFI_D_WARN,
            "[PABL-TIME] boot: gz=%lu dtb=%lu cmd=%lu rd=%lu logo=%lu tot=%lu\n",
            TGz1 - TGz0, TDtb1 - TGz1, TCmd1 - TDtb1,
            TRd1 - TCmd1, TLogo1 - TRd1, TLogo1 - TBoot0));
    /*Shut down UEFI boot services*/
    Status = ShutdownUefiBootServices ();
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR,
              "ERROR: Can not shutdown UEFI boot services. Status=0x%X\n",
              Status));
      goto Exit;
    }
    BootServicesExited = TRUE;

    //
    // Start the Linux Kernel
    //

    if (BootParamlistPtr.BootingWith32BitKernel) {
#ifdef DISABLE_KERNEL_PROTOCOL
      PreparePlatformHardware ();
#else
      PreparePlatformHardware (KernIntf, (VOID *)BootParamlistPtr.KernelLoadAddr,
                      (UINTN)KernelSizeReserved,
                      (VOID *)BootParamlistPtr.RamdiskLoadAddr,
                      (UINTN)(BootParamlistPtr.TotalRamdiskSize ?
                              BootParamlistPtr.TotalRamdiskSize : RamdiskSizeActual),
                      (VOID *)BootParamlistPtr.DeviceTreeLoadAddr, DT_SIZE_2MB,
                      (VOID *)StackCurrent, (UINTN)StackBase);
#endif
      if (IsModeSwitch) {
        Status = SwitchTo32bitModeBooting (
                       (UINT64)BootParamlistPtr.KernelLoadAddr,
                       (UINT64)BootParamlistPtr.DeviceTreeLoadAddr);
        if (EFI_ERROR (Status)) {
          goto Exit;
        }
      }

      // Booting into 32 bit kernel.
      LinuxKernel32 = (LINUX_KERNEL32) (UINT64)BootParamlistPtr.KernelLoadAddr;
      LinuxKernel32 (0, 0, (UINTN)BootParamlistPtr.DeviceTreeLoadAddr);

      // Should never reach here. After life support is not available
      goto Exit;
    }

    {
      UINT64 KernelEntry = (UINT64)BootParamlistPtr.KernelLoadAddr;
      UINT64 DtbAddr     = (UINT64)BootParamlistPtr.DeviceTreeLoadAddr;
      UINTN  RamdiskFlushSize = (UINTN)(BootParamlistPtr.TotalRamdiskSize ?
                                        BootParamlistPtr.TotalRamdiskSize : RamdiskSizeActual);

      ArmDisableBranchPrediction ();
      ArmDisableInterrupts ();
      ArmDisableAsynchronousAbort ();

      if (KernelEntry != 0 && KernelSizeReserved > 0) {
        UINT64 KMax = (DtbAddr > KernelEntry) ? (DtbAddr - KernelEntry) : KernelSizeReserved;
        UINT64 KFlush = BootParamlistPtr.KernelLoadedBytes
                            ? (UINT64)BootParamlistPtr.KernelLoadedBytes
                            : (UINT64)BootParamlistPtr.KernelSizeActual;
        KFlush = (KFlush + 4095ULL) & ~4095ULL;
        if (KFlush == 0 || KFlush > KMax) {
          KFlush = KMax;
        }
        WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)KernelEntry, (UINTN)KFlush);
      }
      if (BootParamlistPtr.RamdiskLoadAddr != 0 && RamdiskFlushSize > 0) {
        WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)BootParamlistPtr.RamdiskLoadAddr,
                                           (RamdiskFlushSize + 4095U) & ~4095U);
      }
      if (DtbAddr != 0) {
        UINTN DtFlush = (FdtSz > 0 && FdtSz < DT_SIZE_2MB)
                            ? ((UINTN)(FdtSz + 4095U) & ~4095U)
                            : DT_SIZE_2MB;
        WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)DtbAddr, DtFlush);
      }
      if (KernelLogArea.Address != 0 && KernelLogArea.Length > 0) {
        if (IsRecordEarlyKlogEnabled () || KernelLogArea.Length < 0x120000ULL) {
          WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)KernelLogArea.Address,
                                             (UINTN)KernelLogArea.Length);
        } else {
          WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)(KernelLogArea.Address + 0x100000ULL),
                                             0x20000U);
        }
      }
      WriteBackDataCacheRange ((VOID *)(UINTN)JumpToKernel64, 4096U);
      ArmInvalidateInstructionCache ();
      ArmDataSynchronizationBarrier ();

      JumpToKernel64 (KernelEntry, DtbAddr);
    }
  }

  (VOID)LinuxKernel;

// Kernel should never exit
// After Life services are not provided

Exit:
  if (!BootServicesExited) {
    DEBUG ((EFI_D_ERROR, "BootLinux: exiting with failure before EBS: %r\n", Status));
    FlushMuRingLogToLogFs ("boot-linux-exit");
  }
  // Only be here if we fail to start Linux
  CpuDeadLoop ();
  return EFI_NOT_STARTED;
}

/**
  Check image header
  @param[in]  ImageHdrBuffer  Supplies the address where a pointer to the image
header buffer.
  @param[in]  ImageHdrSize    Supplies the address where a pointer to the image
header size.
  @param[in]  VendorImageHdrBuffer  Supplies the address where a pointer to
the image header buffer.
  @param[in]  VendorImageHdrSize    Supplies the address where a pointer to
the image header size.
  @param[out] ImageSizeActual The Pointer for image actual size.
  @param[out] PageSize        The Pointer for page size..
  @retval     EFI_SUCCESS     Check image header successfully.
  @retval     other           Failed to check image header.
**/
EFI_STATUS
CheckImageHeader (VOID *ImageHdrBuffer,
                  UINT32 ImageHdrSize,
                  VOID *VendorImageHdrBuffer,
                  UINT32 VendorImageHdrSize,
                  UINT32 *ImageSizeActual,
                  UINT32 *PageSize,
                  BOOLEAN BootIntoRecovery,
                  VOID *RecoveryHdrBuffer)
{
  EFI_STATUS Status = EFI_SUCCESS;

  struct boot_img_hdr_v2 *BootImgHdrV2;
  boot_img_hdr_v3 *BootImgHdrV3;
  vendor_boot_img_hdr_v3 *VendorBootImgHdrV3;
  boot_img_hdr_v3 *RecoveryImgHdrV3 = NULL;
  boot_img_hdr_v4 *BootImgHdrV4;
  vendor_boot_img_hdr_v4 *VendorBootImgHdrV4;
  boot_img_hdr_v4 *RecoveryImgHdrV4 = NULL;

  UINT32 KernelSizeActual = 0;
  UINT32 DtSizeActual = 0;
  UINT32 RamdiskSizeActual = 0;
  UINT32 VendorRamdiskSizeActual = 0;
  UINT32 RecoveryRamdiskSizeActual = 0;

  // Boot Image header information variables
  UINT32 HeaderVersion = 0;
  UINT32 KernelSize = 0;
  UINT32 RamdiskSize = 0;
  UINT32 VendorRamdiskSize = 0;
  UINT32 SecondSize = 0;
  UINT32 DtSize = 0;
  UINT32 tempImgSize = 0;
  UINT32 RecoveryRamdiskSize = 0;

  if (CompareMem ((VOID *)((boot_img_hdr *)(ImageHdrBuffer))->magic, BOOT_MAGIC,
                  BOOT_MAGIC_SIZE)) {
    DEBUG ((EFI_D_ERROR, "Invalid boot image header\n"));
    return EFI_NO_MEDIA;
  }

  HeaderVersion = ((boot_img_hdr *)(ImageHdrBuffer))->header_version;
  if (HeaderVersion < BOOT_HEADER_VERSION_THREE) {
    KernelSize = ((boot_img_hdr *)(ImageHdrBuffer))->kernel_size;
    RamdiskSize = ((boot_img_hdr *)(ImageHdrBuffer))->ramdisk_size;
    SecondSize = ((boot_img_hdr *)(ImageHdrBuffer))->second_size;
    *PageSize = ((boot_img_hdr *)(ImageHdrBuffer))->page_size;
  } else if (HeaderVersion == BOOT_HEADER_VERSION_THREE) {
    if (CompareMem ((VOID *)((vendor_boot_img_hdr_v3 *)
                     (VendorImageHdrBuffer))->magic,
                     VENDOR_BOOT_MAGIC, VENDOR_BOOT_MAGIC_SIZE)) {
      DEBUG ((EFI_D_ERROR, "Invalid vendor_boot image header\n"));
      return EFI_NO_MEDIA;
    }

    BootImgHdrV3 = ImageHdrBuffer;
    VendorBootImgHdrV3 = VendorImageHdrBuffer;

    KernelSize = BootImgHdrV3->kernel_size;
    RamdiskSize = BootImgHdrV3->ramdisk_size;
    VendorRamdiskSize = VendorBootImgHdrV3->vendor_ramdisk_size;
    *PageSize = VendorBootImgHdrV3->page_size;
    DtSize = VendorBootImgHdrV3->dtb_size;

    if (*PageSize > BOOT_IMG_MAX_PAGE_SIZE) {
      DEBUG ((EFI_D_ERROR, "Invalid vendor image pagesize. "
                           "MAX: %u. PageSize: %u and VendorImageHdrSize: %u\n",
                        BOOT_IMG_MAX_PAGE_SIZE, *PageSize, VendorImageHdrSize));
      return EFI_BAD_BUFFER_SIZE;
    }

    VendorRamdiskSizeActual = ROUND_TO_PAGE (VendorRamdiskSize, *PageSize - 1);
    if (VendorRamdiskSize &&
        !VendorRamdiskSizeActual) {
      DEBUG ((EFI_D_ERROR, "Integer Overflow: Vendor Ramdisk Size = %u\n",
              RamdiskSize));
      return EFI_BAD_BUFFER_SIZE;
    }

    if (BootIntoRecovery &&
        RecoveryHdrBuffer) {
      RecoveryImgHdrV3 = RecoveryHdrBuffer;
      RecoveryRamdiskSize = RecoveryImgHdrV3->ramdisk_size;
      RecoveryRamdiskSizeActual = ROUND_TO_PAGE (RecoveryRamdiskSize,
                      *PageSize - 1);
      if (RecoveryRamdiskSize &&
          !RecoveryRamdiskSizeActual) {
        DEBUG ((EFI_D_ERROR, "Integer Overflow checking Recovery Ramdisk\n"));
        return EFI_BAD_BUFFER_SIZE;
      }
    }
  } else if (HeaderVersion == BOOT_HEADER_VERSION_FOUR) {
    if (CompareMem ((VOID *)((vendor_boot_img_hdr_v4 *)
                    (VendorImageHdrBuffer))->magic,
                    VENDOR_BOOT_MAGIC, VENDOR_BOOT_MAGIC_SIZE)) {
      DEBUG ((EFI_D_ERROR, "Invalid vendor_boot image header\n"));
      return EFI_NO_MEDIA;
    }
    BootImgHdrV4 = ImageHdrBuffer;
    VendorBootImgHdrV4 = VendorImageHdrBuffer;

    KernelSize = BootImgHdrV4->kernel_size;
    RamdiskSize = BootImgHdrV4->ramdisk_size;
    VendorRamdiskSize = VendorBootImgHdrV4->vendor_ramdisk_size;
    *PageSize = VendorBootImgHdrV4->page_size;
    DtSize = VendorBootImgHdrV4->dtb_size;

    if (*PageSize > BOOT_IMG_MAX_PAGE_SIZE) {
      DEBUG ((EFI_D_ERROR, "Invalid vendor-img pagesize. "
                           "MAX: %u. PageSize: %u and VendorImageHdrSize: %u\n",
                        BOOT_IMG_MAX_PAGE_SIZE, *PageSize, VendorImageHdrSize));
      return EFI_BAD_BUFFER_SIZE;
    }

    VendorRamdiskSizeActual = ROUND_TO_PAGE (VendorRamdiskSize, *PageSize - 1);
    if (VendorRamdiskSize &&
        !VendorRamdiskSizeActual) {
      DEBUG ((EFI_D_ERROR, "Integer Overflow: Vendor Ramdisk Size = %u\n",
              RamdiskSize));
      return EFI_BAD_BUFFER_SIZE;
    }

    if (BootIntoRecovery &&
        RecoveryHdrBuffer) {
      RecoveryImgHdrV4 = RecoveryHdrBuffer;
      RecoveryRamdiskSize = RecoveryImgHdrV4->ramdisk_size;
      RecoveryRamdiskSizeActual = ROUND_TO_PAGE (RecoveryRamdiskSize,
                      *PageSize - 1);
      if (RecoveryRamdiskSize &&
          !RecoveryRamdiskSizeActual) {
        DEBUG ((EFI_D_ERROR, "Integer Overflow checking Recovery Ramdisk\n"));
        return EFI_BAD_BUFFER_SIZE;
      }
    }
  }

  if (!KernelSize || !*PageSize) {
    DEBUG ((EFI_D_ERROR, "Invalid image Sizes\n"));
    DEBUG (
        (EFI_D_ERROR, "KernelSize: %u, PageSize=%u\n", KernelSize, *PageSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((*PageSize != ImageHdrSize) && (*PageSize > BOOT_IMG_MAX_PAGE_SIZE)) {
    DEBUG ((EFI_D_ERROR, "Invalid image pagesize\n"));
    DEBUG ((EFI_D_ERROR, "MAX: %u. PageSize: %u and ImageHdrSize: %u\n",
            BOOT_IMG_MAX_PAGE_SIZE, *PageSize, ImageHdrSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  KernelSizeActual = ROUND_TO_PAGE (KernelSize, *PageSize - 1);
  if (!KernelSizeActual) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: Kernel Size = %u\n", KernelSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  RamdiskSizeActual = ROUND_TO_PAGE (RamdiskSize, *PageSize - 1);
  if (RamdiskSize && !RamdiskSizeActual) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: Ramdisk Size = %u\n", RamdiskSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  if (HeaderVersion == BOOT_HEADER_VERSION_TWO) {
    BootImgHdrV2 = (struct boot_img_hdr_v2 *)
        ((UINT64) ImageHdrBuffer +
        BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET +
        BOOT_IMAGE_HEADER_V2_OFFSET);

     DtSize = BootImgHdrV2->dtb_size;
  }

  // DT size doesn't apply to header versions 0 and 1
  if (HeaderVersion >= BOOT_HEADER_VERSION_TWO) {
     DtSizeActual = ROUND_TO_PAGE (DtSize, *PageSize - 1);
      if (DtSize &&
          !DtSizeActual) {
        DEBUG ((EFI_D_ERROR, "Integer Overflow: dt Size = %u\n", DtSize));
        return EFI_BAD_BUFFER_SIZE;
     }
  }

  *ImageSizeActual = ADD_OF (*PageSize, KernelSizeActual);
  if (!*ImageSizeActual) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: Actual Kernel size = %u\n",
            KernelSizeActual));
    return EFI_BAD_BUFFER_SIZE;
  }

  tempImgSize = *ImageSizeActual;
  *ImageSizeActual = ADD_OF (*ImageSizeActual, RamdiskSizeActual);
  if (!*ImageSizeActual) {
    DEBUG ((EFI_D_ERROR,
            "Integer Overflow: ImgSizeActual=%u, RamdiskActual=%u\n",
            tempImgSize, RamdiskSizeActual));
    return EFI_BAD_BUFFER_SIZE;
  }

  tempImgSize = *ImageSizeActual;

  /*
   * As the DTB is not not a part of boot-images with header versions greater
   * than two, ignore considering its size for calculating the total image size
   */
  if (HeaderVersion < BOOT_HEADER_VERSION_THREE) {
    *ImageSizeActual = ADD_OF (*ImageSizeActual, DtSizeActual);
    if (!*ImageSizeActual) {
      DEBUG ((EFI_D_ERROR, "Integer Overflow: ImgSizeActual=%u,"
             " DtSizeActual=%u\n", tempImgSize, DtSizeActual));
      return EFI_BAD_BUFFER_SIZE;
    }
  }

  if (BootIntoRecovery &&
      HeaderVersion > BOOT_HEADER_VERSION_ZERO &&
      HeaderVersion < BOOT_HEADER_VERSION_THREE) {

    struct boot_img_hdr_v1 *Hdr1 =
      (struct boot_img_hdr_v1 *) (ImageHdrBuffer + sizeof (boot_img_hdr));
    UINT32 RecoveryDtboActual = 0;

    if (HeaderVersion == BOOT_HEADER_VERSION_ONE) {
        if ((Hdr1->header_size !=
          sizeof (struct boot_img_hdr_v1) + sizeof (boot_img_hdr))) {
           DEBUG ((EFI_D_ERROR,
             "Invalid boot image header: %d\n", Hdr1->header_size));
           return EFI_BAD_BUFFER_SIZE;
        }
    }
    else {
        UINT32 DtbActual = 0;
        struct boot_img_hdr_v2 *Hdr2 = (struct boot_img_hdr_v2 *)
            (ImageHdrBuffer +
            BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET +
            BOOT_IMAGE_HEADER_V2_OFFSET);
        DtbActual = ROUND_TO_PAGE (Hdr2->dtb_size,
                                        *PageSize - 1);
        if ((Hdr1->header_size !=
                        BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET +
                        BOOT_IMAGE_HEADER_V2_OFFSET +
                        sizeof (struct boot_img_hdr_v2))) {
           DEBUG ((EFI_D_ERROR,
              "Invalid boot image header: %d\n", Hdr1->header_size));
           return EFI_BAD_BUFFER_SIZE;
        }
        if (Hdr2->dtb_size && !DtbActual) {
           DEBUG ((EFI_D_ERROR,
               "DTB Image not present: DTB Size = %u\n", Hdr2->dtb_size));
           return EFI_BAD_BUFFER_SIZE;
        }
        tempImgSize = *ImageSizeActual;
        *ImageSizeActual = ADD_OF (*ImageSizeActual, DtbActual);
        if (!*ImageSizeActual) {
           DEBUG ((EFI_D_ERROR, "Integer Overflow: ImgSizeActual=%u,"
              " DtbActual=%u\n", tempImgSize, DtbActual));
           return EFI_BAD_BUFFER_SIZE;
        }
    }
    RecoveryDtboActual = ROUND_TO_PAGE (Hdr1->recovery_dtbo_size,
                                        *PageSize - 1);

    if (RecoveryDtboActual > DTBO_MAX_SIZE_ALLOWED) {
      DEBUG ((EFI_D_ERROR, "Recovery Dtbo Size too big %x, Allowed size %x\n",
              RecoveryDtboActual, DTBO_MAX_SIZE_ALLOWED));
      return EFI_BAD_BUFFER_SIZE;
    }

    if (CHECK_ADD64 (Hdr1->recovery_dtbo_offset, RecoveryDtboActual)) {
      DEBUG ((EFI_D_ERROR, "Integer Overflow: RecoveryDtboOffset=%u "
             "RecoveryDtboActual=%u\n",
             Hdr1->recovery_dtbo_offset, RecoveryDtboActual));
      return EFI_BAD_BUFFER_SIZE;
    }

    tempImgSize = *ImageSizeActual;
    *ImageSizeActual = ADD_OF (*ImageSizeActual, RecoveryDtboActual);
    if (!*ImageSizeActual) {
      DEBUG ((EFI_D_ERROR, "Integer Overflow: ImgSizeActual=%u,"
              " RecoveryDtboActual=%u\n", tempImgSize, RecoveryDtboActual));
      return EFI_BAD_BUFFER_SIZE;
    }
  }
  DEBUG ((EFI_D_VERBOSE, "Boot Image Header Info...\n"));
  DEBUG ((EFI_D_VERBOSE, "Image Header version     : 0x%x\n", HeaderVersion));
  DEBUG ((EFI_D_VERBOSE, "Kernel Size 1            : 0x%x\n", KernelSize));
  DEBUG ((EFI_D_VERBOSE, "Kernel Size 2            : 0x%x\n", SecondSize));
  DEBUG ((EFI_D_VERBOSE, "Ramdisk Size             : 0x%x\n", RamdiskSize));
  DEBUG ((EFI_D_VERBOSE, "DTB Size                 : 0x%x\n", DtSize));

  if (HeaderVersion >= BOOT_HEADER_VERSION_THREE) {
    DEBUG ((EFI_D_VERBOSE, "Vendor Ramdisk Size      : 0x%x\n",
            VendorRamdiskSize));
    if (BootIntoRecovery &&
        (RecoveryImgHdrV3 ||
         RecoveryImgHdrV4)) {
      DEBUG ((EFI_D_VERBOSE, "Recovery Ramdisk Size    : 0x%x\n",
              RecoveryRamdiskSize));
    }
  }

  return Status;
}

/**
  Load image header from partition
  @param[in]  Pname           Partition name.
  @param[out] ImageHdrBuffer  Supplies the address where a pointer to the image
buffer.
  @param[out] ImageHdrSize    The Pointer for image actual size.
  @retval     EFI_SUCCESS     Load image from partition successfully.
  @retval     other           Failed to Load image from partition.
**/
EFI_STATUS
LoadImageHeader (CHAR16 *Pname, VOID **ImageHdrBuffer, UINT32 *ImageHdrSize)
{
  if (ImageHdrBuffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (!ADD_OF (BOOT_IMG_MAX_PAGE_SIZE, ALIGNMENT_MASK_4KB - 1)) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: in ALIGNMENT_MASK_4KB addition\n"));
    return EFI_BAD_BUFFER_SIZE;
  }

  *ImageHdrBuffer =
      AllocatePages (ALIGN_PAGES (BOOT_IMG_MAX_PAGE_SIZE, ALIGNMENT_MASK_4KB));
  if (!*ImageHdrBuffer) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate for Boot image Hdr\n"));
    return EFI_BAD_BUFFER_SIZE;
  }

  *ImageHdrSize = BOOT_IMG_MAX_PAGE_SIZE;
  return LoadImageFromPartition (*ImageHdrBuffer, ImageHdrSize, Pname);
}

/**
  Load image from partition
  @param[in]  Pname           Partition name.
  @param[in] ImageBuffer      Supplies the address where a pointer to the image
buffer.
  @param[in] ImageSizeActual  Actual size of the Image.
  @param[in] PageSize         The page size
  @retval     EFI_SUCCESS     Load image from partition successfully.
  @retval     other           Failed to Load image from partition.
**/
EFI_STATUS
LoadImage (CHAR16 *Pname, VOID **ImageBuffer,
           UINT32 ImageSizeActual, UINT32 PageSize)
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 ImageSize = 0;

  // Check for invalid ImageBuffer
  if (ImageBuffer == NULL) {
    return EFI_INVALID_PARAMETER;
  } else {
    *ImageBuffer = NULL;
  }

  ImageSize =
      ADD_OF (ROUND_TO_PAGE (ImageSizeActual, (PageSize - 1)), PageSize);
  if (!ImageSize) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: ImgSize=%u\n", ImageSizeActual));
    return EFI_BAD_BUFFER_SIZE;
  }

  if (!ADD_OF (ImageSize, ALIGNMENT_MASK_4KB - 1)) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: in ALIGNMENT_MASK_4KB addition\n"));
    return EFI_BAD_BUFFER_SIZE;
  }

  /* In case of fastboot continue command, data buffer are already allocated
   * and checked by fastboot, so just use this buffer for image buffer.
   */
  *ImageBuffer = FastbootDloadBuffer ();
  if (!*ImageBuffer) {
    *ImageBuffer = AllocatePages (ALIGN_PAGES (ImageSize, ALIGNMENT_MASK_4KB));
    if (!*ImageBuffer) {
      DEBUG ((EFI_D_ERROR, "No resources available for ImageBuffer\n"));
      return EFI_OUT_OF_RESOURCES;
    }
  }

  BootStatsSetTimeStamp (BS_KERNEL_LOAD_BOOT_START);
  Status = LoadImageFromPartition (*ImageBuffer, &ImageSize, Pname);
  BootStatsSetTimeStamp (BS_KERNEL_LOAD_BOOT_END);

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed Kernel Size   : 0x%x\n", ImageSize));
    return Status;
  }

  return Status;
}

EFI_STATUS
GetImage (CONST BootInfo *Info,
          VOID **ImageBuffer,
          UINTN *ImageSize,
          CHAR8 *ImageName)
{
  if (Info == NULL || ImageBuffer == NULL || ImageSize == NULL ||
      ImageName == NULL) {
    DEBUG ((EFI_D_ERROR, "GetImage: invalid parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  for (UINTN LoadedIndex = 0; LoadedIndex < Info->NumLoadedImages;
       LoadedIndex++) {
    if (!AsciiStrnCmp (Info->Images[LoadedIndex].Name, ImageName,
                       AsciiStrLen (ImageName))) {
      *ImageBuffer = Info->Images[LoadedIndex].ImageBuffer;
      *ImageSize = Info->Images[LoadedIndex].ImageSize;
      return EFI_SUCCESS;
    }
  }
  return EFI_NOT_FOUND;
}

/* Return Build variant */
#ifdef USER_BUILD_VARIANT
BOOLEAN TargetBuildVariantUser (VOID)
{
  return TRUE;
}
#else
BOOLEAN TargetBuildVariantUser (VOID)
{
  return FALSE;
}
#endif

#ifdef ENABLE_LE_VARIANT
BOOLEAN IsLEVariant (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsLEVariant (VOID)
{
  return FALSE;
}
#endif

BOOLEAN IsBuildAsSystemRootImage (BootParamlist *BootParamlistPtr)
{
   return BootParamlistPtr->RamdiskSize == 0;
}

#ifdef ENABLE_EARLY_SERVICES
BOOLEAN EarlyServicesEnabled (VOID)
{
  return TRUE;
}
#else
BOOLEAN EarlyServicesEnabled (VOID)
{
  return FALSE;
}
#endif

#ifdef BUILD_USES_RECOVERY_AS_BOOT
BOOLEAN IsBuildUseRecoveryAsBoot (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsBuildUseRecoveryAsBoot (VOID)
{
  return FALSE;
}
#endif

VOID SetRecoveryHasNoKernel (VOID)
{
  RecoveryHasNoKernel = TRUE;
}

BOOLEAN IsRecoveryHasNoKernel (VOID)
{
  return RecoveryHasNoKernel;
}

VOID
ResetBootDevImage (VOID)
{
  BootDevImage = FALSE;
}

VOID
SetBootDevImage (VOID)
{
  BootDevImage = TRUE;
}

BOOLEAN IsBootDevImage (VOID)
{
  return BootDevImage;
}

#ifdef AB_RETRYCOUNT_DISABLE
BOOLEAN IsABRetryCountDisabled (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsABRetryCountDisabled (VOID)
{
  return FALSE;
}
#endif

BOOLEAN IsSuperPartitionExist (VOID)
{
  UINT32 PtnCount;
  INT32 PtnIdx;

  GetPartitionCount (&PtnCount);

  PtnIdx = GetPartitionIndex ((CHAR16 *)L"super");

  if (PtnIdx < PtnCount &&
      PtnIdx != INVALID_PTN) {
    return TRUE;
  } else {
    return FALSE;
  }
}
BOOLEAN IsDynamicPartitionSupport (VOID)
{
#if SUPPORT_AB_BOOT_LXC
  return FALSE;
#else
  return IsSuperPartitionExist ();
#endif
}

#if NAND_SQUASHFS_SUPPORT
BOOLEAN IsNANDSquashFsSupport (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsNANDSquashFsSupport (VOID)
{
  return FALSE;
}
#endif

#if TARGET_BOARD_TYPE_AUTO
BOOLEAN IsEnableDisplayMenuFlagSupported (VOID)
{
  return FALSE;
}

BOOLEAN IsTargetAuto (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsEnableDisplayMenuFlagSupported (VOID)
{
  return TRUE;
}

BOOLEAN IsTargetAuto (VOID)
{
  return FALSE;
}
#endif

#if HIBERNATION_SUPPORT_NO_AES
BOOLEAN IsHibernationEnabled (VOID)
{
  UINT32 PtnCount;
  INT32 PtnIdx;

  GetPartitionCount (&PtnCount);

  PtnIdx = GetPartitionIndex ((CHAR16 *)SWAP_PARTITION_NAME);

  if (PtnIdx < PtnCount &&
      PtnIdx != INVALID_PTN) {
    return TRUE;
  } else {
    return FALSE;
  }
}
#else
BOOLEAN IsHibernationEnabled (VOID)
{
  return FALSE;
}
#endif

#ifdef DDR_SUPPORTS_SCT_CONFIG
BOOLEAN IsDDRSupportsSCTConfig (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsDDRSupportsSCTConfig (VOID)
{
  return FALSE;
}
#endif
