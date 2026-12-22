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
 *
 */

/*
 *  Changes from Qualcomm Innovation Center are provided under the following license:
 *
 *  Copyright (c) 2022 - 2025 Qualcomm Innovation Center, Inc. All rights
 *  reserved.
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
 *  WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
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

#include "AutoGen.h"
#include "BootLinux.h"
#include "BootStats.h"
#include "KeyPad.h"
#include "LinuxLoaderLib.h"
#include <FastbootLib/FastbootMain.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/ShutdownServices.h>
#include <Library/StackCanary.h>
#include "Library/ThreadStack.h"
#include <Library/HypervisorMvCalls.h>
#include <Library/UpdateCmdLine.h>
#include <Protocol/EFICardInfo.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/DevicePathLib.h>
#include <Library/FastbootMenu.h>
#include <Library/MenuKeysDetection.h>
#include <Library/OemPlatformLib.h>
#include <Library/PablHwWdog.h>
#include <Library/TrailingBoot.h>
#include <Library/UefiLib.h>
#include <Library/UnlockMenu.h>

#define MAX_APP_STR_LEN 64
#define MAX_NUM_FS 10
#define DEFAULT_STACK_CHK_GUARD 0xc0c0c0c0

#if HIBERNATION_SUPPORT_NO_AES
VOID BootIntoHibernationImage (BootInfo *Info,
                               BOOLEAN *SetRotAndBootStateAndVBH);
#endif

#ifndef USE_DUMMY_BCC
BccParams_t BccParamsRecvdFromAVB = {{0}};
#endif
STATIC BOOLEAN BootReasonAlarm = FALSE;
STATIC BOOLEAN BootIntoFastboot = FALSE;
STATIC BOOLEAN BootIntoRecovery = FALSE;
UINT64 FlashlessBootImageAddr = 0;
STATIC UINT32 BootDeviceType = EFI_MAX_FLASH_TYPE;

// This function is used to Deactivate MDTP by entering recovery UI
STATIC EFI_STATUS MdtpDisable (VOID)
{
  BOOLEAN MdtpActive = FALSE;
  EFI_STATUS Status = EFI_SUCCESS;
  QCOM_MDTP_PROTOCOL *MdtpProtocol;

  if (FixedPcdGetBool (EnableMdtpSupport)) {
    Status = IsMdtpActive (&MdtpActive);

    if (EFI_ERROR (Status))
      return Status;

    if (MdtpActive) {
      Status = gBS->LocateProtocol (&gQcomMdtpProtocolGuid, NULL,
                                    (VOID **)&MdtpProtocol);
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "Failed to locate MDTP protocol, Status=%r\n",
                Status));
        return Status;
      }
      /* Perform Local Deactivation of MDTP */
      Status = MdtpProtocol->MdtpDeactivate (MdtpProtocol, FALSE);
    }
  }

  return Status;
}

STATIC UINT8
GetRebootReason (UINT32 *ResetReason)
{
  EFI_RESETREASON_PROTOCOL *RstReasonIf;
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gEfiResetReasonProtocolGuid, NULL,
                                (VOID **)&RstReasonIf);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error locating the reset reason protocol\n"));
    return Status;
  }

  RstReasonIf->GetResetReason (RstReasonIf, ResetReason, NULL, NULL);
  if (RstReasonIf->Revision >= EFI_RESETREASON_PROTOCOL_REVISION)
    RstReasonIf->ClearResetReason (RstReasonIf);
  return Status;
}

BOOLEAN IsABRetryCountUpdateRequired (VOID)
{
 BOOLEAN BatteryStatus;

 /* Check power off charging */
 TargetPauseForBatteryCharge (&BatteryStatus);

 /* Do not decrement bootable retry count in below states:
 * fastboot, fastbootd, charger, recovery
 */
 if ((BatteryStatus &&
 IsChargingScreenEnable ()) ||
 BootIntoFastboot ||
 BootIntoRecovery) {
  return FALSE;
 }
  return TRUE;
}

/**
  This function is used to check for boot type:
    FlashlessBoot, NetworkBoot, Fastboot.
 **/

UINT32 GetBootDeviceType ()
{
  UINTN  DataSize = sizeof (BootDeviceType);
  EFI_STATUS Status = EFI_SUCCESS;

  if (BootDeviceType == EFI_MAX_FLASH_TYPE) {
    Status = gRT->GetVariable (L"SharedImemBootCfgVal",
               &gQcomTokenSpaceGuid, NULL, &DataSize, &BootDeviceType);
    if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Failed to get boot device type, %r\n", Status));
    }
  }

  return BootDeviceType;
}

/**
  Linux Loader Application EntryPoint

  @param[in] ImageHandle    The firmware allocated handle for the EFI image.
  @param[in] SystemTable    A pointer to the EFI System Table.

  @retval EFI_SUCCESS       The entry point is executed successfully.
  @retval other             Some error occurs when executing this entry point.

 **/

STATIC EFI_STATUS
BootFromEsp (IN EFI_HANDLE ParentImageHandle)
{
  EFI_STATUS Status;
  UINTN HandleCount = 0;
  EFI_HANDLE *Handles = NULL;
  UINTN Index;
  CONST CHAR16 *EspPath = L"\\EFI\\BOOT\\BOOTAA64.EFI";

  if (PablGhWdogIsEnabled ()) {
    PablGhWdogDisarm ();
    DEBUG ((EFI_D_WARN, "BootFromEsp: HW WDOG guard disarmed\n"));
  }

  DEBUG ((EFI_D_WARN, "\f"));
  gST->ConOut->ClearScreen (gST->ConOut);
  Print (L"PABL-FB UEFI: Connecting block & filesystem devices...\r\n");

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL,
                                    &HandleCount, &Handles);
  if (!EFI_ERROR (Status) && Handles != NULL) {
    for (Index = 0; Index < HandleCount; Index++) {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }
    gBS->FreePool (Handles);
    Handles = NULL;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                    NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status) || Handles == NULL || HandleCount == 0) {
    Print (L"PABL-FB UEFI: No SimpleFileSystem partitions found.\r\n");
    Print (L"Returning to UEFI Boot Manager / Shell...\r\n");
    gBS->Stall (1500000);
    return EFI_NOT_FOUND;
  }

  /* Two passes: removable media (USB/SD) first, then internal storage (UFS) */
  for (UINTN Pass = 0; Pass < 2; Pass++) {
    for (Index = 0; Index < HandleCount; Index++) {
      EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
      EFI_FILE_PROTOCOL *Root = NULL;
      EFI_FILE_PROTOCOL *File = NULL;
      EFI_DEVICE_PATH_PROTOCOL *FilePath = NULL;
      EFI_HANDLE ChildHandle = NULL;
      BOOLEAN IsRemovable = FALSE;

      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index],
                                           &gEfiBlockIoProtocolGuid,
                                           (VOID **)&BlkIo)) &&
          BlkIo != NULL && BlkIo->Media != NULL) {
        IsRemovable = BlkIo->Media->RemovableMedia;
      }
      if ((Pass == 0 && !IsRemovable) || (Pass == 1 && IsRemovable)) {
        continue;
      }

      Status = gBS->HandleProtocol (Handles[Index],
                                    &gEfiSimpleFileSystemProtocolGuid,
                                    (VOID **)&Fs);
      if (EFI_ERROR (Status) || Fs == NULL) {
        continue;
      }
      Status = Fs->OpenVolume (Fs, &Root);
      if (EFI_ERROR (Status) || Root == NULL) {
        continue;
      }
      Status = Root->Open (Root, &File, (CHAR16 *)EspPath, EFI_FILE_MODE_READ, 0);
      if (!EFI_ERROR (Status) && File != NULL) {
        File->Close (File);
        Root->Close (Root);

        Print (L"Found %s (pass %u, handle %u). Booting...\r\n",
               EspPath, (UINT32)Pass, (UINT32)Index);
        FilePath = FileDevicePath (Handles[Index], EspPath);
        if (FilePath != NULL) {
          Status = gBS->LoadImage (FALSE, ParentImageHandle, FilePath, NULL, 0,
                                   &ChildHandle);
          gBS->FreePool (FilePath);
          if (!EFI_ERROR (Status) && ChildHandle != NULL) {
            FlushMuRingLogToLogFs ("boot-esp");
            Status = gBS->StartImage (ChildHandle, NULL, NULL);
          } else {
            Print (L"LoadImage failed: %r\r\n", Status);
          }
        }
        gBS->FreePool (Handles);
        return Status;
      }
      Root->Close (Root);
    }
  }

  gBS->FreePool (Handles);
  Print (L"No %s found on any FAT32 ESP/USB volume.\r\n", EspPath);
  Print (L"Dropping to UEFI Boot Manager / Shell...\r\n");
  gBS->Stall (1500000);
  return EFI_NOT_FOUND;
}

STATIC EFI_STATUS
BootFromTrailingKernel (
  IN BOOLEAN IntoRecovery,
  IN CHAR8   SilentBootMode,
  IN BOOLEAN AlarmBoot
  )
{
  EFI_STATUS              Status;
  CHAR16                  BootPartName[MAX_GPT_NAME_SIZE];
  VOID                    *ImageBuf = NULL;
  UINT32                  ImageSize = 0;
  PABL_TRAILING_BOOT_META Meta;
  BootInfo                Info = {0};
  UINT64                  T0;
  UINT64                  TTrail;
  UINT64                  TAuth;

  ZeroMem (BootPartName, sizeof (BootPartName));
  Status = ResolveBootPartitionForSlot (NULL, BootPartName,
                                        ARRAY_SIZE (BootPartName));
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "BootFromTrailingKernel: failed to resolve boot slot: %r\n",
            Status));
    Print (L"Trailing boot: failed to resolve active boot slot (%r)\r\n", Status);
    return Status;
  }

  T0 = GetTimerCountms ();
  Status = LoadTrailingBootImage (BootPartName, &ImageBuf, &ImageSize, &Meta);
  TTrail = GetTimerCountms () - T0;
  if (EFI_ERROR (Status) || (ImageBuf == NULL) || (ImageSize == 0)) {
    DEBUG ((EFI_D_ERROR,
            "BootFromTrailingKernel: LoadTrailingBootImage(%s) failed: %r\n",
            BootPartName, Status));
    Print (L"Trailing boot image unavailable on %s (%r)\r\n",
           BootPartName, Status);
    return EFI_ERROR (Status) ? Status : EFI_LOAD_ERROR;
  }

  DEBUG ((EFI_D_WARN,
          "BootFromTrailingKernel: loaded %u bytes (hv=%u) from %s @ 0x%lx\n",
          ImageSize, Meta.HeaderVersion, BootPartName, Meta.PayloadOffset));

  if (IsBootHwWdogEnabled ()) {
    PablGhWdogArm (FixedPcdGet32 (PcdBootHwWdogTimeoutMs), NULL, NULL);
  }

  ResetBootDevImage ();
  Info.Images[0].ImageBuffer = ImageBuf;
  Info.Images[0].ImageSize = ImageSize;
  Info.Images[0].Name = "boot";
  Info.NumLoadedImages = 1;
  Info.MultiSlotBoot = PartitionHasMultiSlot (L"boot");
  Info.BootIntoRecovery = IntoRecovery;
  Info.BootReasonAlarm = AlarmBoot;
  Info.SilentBootMode = SilentBootMode;

  if (Info.MultiSlotBoot) {
    Status = ClearUnbootable ();
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR,
              "BootFromTrailingKernel: ClearUnbootable failed (non-fatal): %r\n",
              Status));
    }
  }

  T0 = GetTimerCountms ();
  Status = LoadImageAndAuth (&Info, FALSE, FALSE
#ifndef USE_DUMMY_BCC
                            , &BccParamsRecvdFromAVB
#endif
                            );
  TAuth = GetTimerCountms () - T0;
  DEBUG ((EFI_D_WARN, "[PABL-TIME] tk: trail=%lu auth=%lu\n", TTrail, TAuth));
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "BootFromTrailingKernel: LoadImageAndAuth failed: %r\n",
            Status));
    Print (L"Trailing boot LoadImageAndAuth failed: %r\r\n", Status);
    goto out;
  }

  if (Info.Images[0].ImageSize > ImageSize) {
    DEBUG ((EFI_D_ERROR,
            "BootFromTrailingKernel: incomplete image (%lu > %u)\n",
            (UINT64)Info.Images[0].ImageSize, ImageSize));
    Status = EFI_BAD_BUFFER_SIZE;
    goto out;
  }

  if (PablGhWdogIsEnabled ()) {
    PablGhWdogPet ();
  }

  Status = BootLinux (&Info);
  DEBUG ((EFI_D_ERROR,
          "BootFromTrailingKernel: BootLinux returned %r\n",
          Status));

out:
  if (PablGhWdogIsEnabled ()) {
    PablGhWdogDisarm ();
  }
  FreePages (ImageBuf,
             EFI_SIZE_TO_PAGES (ALIGN_VALUE (ImageSize, BOOT_IMG_MAX_PAGE_SIZE)));
  return Status;
}

STATIC VOID
ConnectAllBlockDevices (VOID)
{
  EFI_STATUS Status;
  UINTN HandleCount = 0;
  EFI_HANDLE *Handles = NULL;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL,
                                    &HandleCount, &Handles);
  if (!EFI_ERROR (Status) && Handles != NULL) {
    for (UINTN Index = 0; Index < HandleCount; Index++) {
      EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
      Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid,
                                    (VOID **)&BlkIo);
      if (!EFI_ERROR (Status) && BlkIo != NULL && BlkIo->Media != NULL &&
          BlkIo->Media->LogicalPartition) {
        continue;
      }
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }
    gBS->FreePool (Handles);
  }
}

EFI_STATUS EFIAPI  __attribute__ ( (no_sanitize ("safe-stack")))
LinuxLoaderEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  UINT32 BootReason = FASTBOOT_MODE;
  UINT32 KeyPressed = SCAN_NULL;
  UINT32 FastbootHotkey = SCAN_DOWN;
  UINT8 OneShotAction = POST_ABL_ONESHOT_NONE;
  /* SilentMode Boot */
  CHAR8 SilentBootMode = NON_SILENT_MODE;
  /* MultiSlot Boot */
  BOOLEAN MultiSlotBoot = FALSE;

  UINT64 T0, TC, TCfg, TBan, TDev, TPtn, TBrd, TPrev;

  DEBUG ((EFI_D_WARN, "Loader Build Info: %a %a\n", __DATE__, __TIME__));

  if (PablGhWdogIsEnabled ()) {
    PablGhWdogPet ();
  }

  BootStatsSetInitTimeStamp ();

  Status = InitThreadUnsafeStack ();

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Allocate memory for Unsafe Stack: %r\n",
            Status));
    goto fastboot;
  }

  StackGuardChkSetup ();

  BootStatsSetTimeStamp (BS_BL_START);
  T0 = GetTimerCountms ();

  ConnectAllBlockDevices ();
  TC = GetTimerCountms ();

  ConsumePostAblOneShotAndInitCfg (&OneShotAction);
  TCfg = GetTimerCountms ();
  if (IsBootHwWdogEnabled ()) {
    UINT32 WdogMs = FixedPcdGet32 (PcdBootHwWdogTimeoutMs);
    UINT64 SetRet = 0;
    UINT64 EnRet  = 0;

    PablGhWdogArm (WdogMs, &SetRet, &EnRet);
    DEBUG ((EFI_D_WARN,
            "LinuxLoader: HW WDOG guard active (%u ms, set=0x%x en=0x%x)\n",
            WdogMs,
            (UINT32)SetRet,
            (UINT32)EnRet));
  } else if (PablGhWdogIsEnabled ()) {
    PablGhWdogDisarm ();
    DEBUG ((EFI_D_WARN,
            "LinuxLoader: HW WDOG guard disarmed (misc override off)\n"));
  }
  DisplayBootExecutingOverlay ();
  TBan = GetTimerCountms ();

  CaptureStockAblHandoff ();

  // Initialize verified boot & Read Device Info (non-fatal)
  Status = DeviceInfoInit ();
  TDev = GetTimerCountms ();
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Initialize the device info failed (non-fatal): %r\n", Status));
  }

  Status = EnumeratePartitions ();
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "LinuxLoader: Could not enumerate partitions (non-fatal): %r\n",
            Status));
  } else {
    UpdatePartitionEntries ();
    MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");
    if (MultiSlotBoot) {
      DEBUG ((EFI_D_VERBOSE, "Multi Slot boot is supported\n"));
      FindPtnActiveSlot ();
      Status = MarkCurrentSlotSuccessful ();
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR,
                "LinuxLoader: MarkCurrentSlotSuccessful failed (non-fatal): %r\n",
                Status));
      }
    }
  }
  TPtn = GetTimerCountms ();

  FastbootHotkey = OemPlatformGetFastbootHotkey ();

  if (OneShotAction == POST_ABL_ONESHOT_FASTBOOT_MENU) {
    DEBUG ((EFI_D_WARN,
            "LinuxLoader: Post-ABL Fastboot one-shot flag detected\n"));
    BootIntoFastboot = TRUE;
  } else if ((OneShotAction == POST_ABL_ONESHOT_ANDROID) ||
             (OneShotAction == POST_ABL_ONESHOT_ESP)) {
    DEBUG ((EFI_D_WARN,
            "LinuxLoader: Post-ABL one-shot target detected (%u)\n",
            OneShotAction));
    Status = GetKeyPress (&KeyPressed);
    if (Status == EFI_SUCCESS && KeyPressed == FastbootHotkey) {
      BootIntoFastboot = TRUE;
    } else {
      BootIntoFastboot = FALSE;
    }
  } else if (GetPrimaryBootTarget () != POST_ABL_PRIMARY_BOOT_FASTBOOT) {
    Status = GetKeyPress (&KeyPressed);
    if (Status == EFI_SUCCESS && KeyPressed == FastbootHotkey) {
      BootIntoFastboot = TRUE;
    } else {
      BootIntoFastboot = FALSE;
    }
  } else {
    BootIntoFastboot = TRUE;
  }

  // Check for reboot mode (non-fatal; keep FASTBOOT_MODE on error)
  Status = GetRebootReason (&BootReason);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed to get Reboot reason (non-fatal): %r\n", Status));
    BootReason = FASTBOOT_MODE;
  }

  switch (BootReason) {
  case FASTBOOT_MODE:
    /* Bring-up aid: an explicit one-shot Android/ESP request stored in misc
       overrides the "entered fastboot" reset reason. This lets bring-up
       proceed on devices whose physical key path is not adapted yet. */
    if (OneShotAction != POST_ABL_ONESHOT_ANDROID &&
        OneShotAction != POST_ABL_ONESHOT_ESP) {
      BootIntoFastboot = TRUE;
    }
    break;
  case RECOVERY_MODE:
    BootIntoRecovery = TRUE;
    if (OneShotAction != POST_ABL_ONESHOT_FASTBOOT_MENU) {
      if (KeyPressed == SCAN_NULL) {
        GetKeyPress (&KeyPressed);
      }
      if (KeyPressed != FastbootHotkey) {
        BootIntoFastboot = FALSE;
      }
    }
    break;
  case ALARM_BOOT:
    BootReasonAlarm = TRUE;
    break;
  case DM_VERITY_ENFORCING:
    Status = EnableEnforcingMode (TRUE);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "EnableEnforcingMode(TRUE) failed: %r\n", Status));
    }
    break;
  case DM_VERITY_LOGGING:
    Status = MdtpDisable ();
    if (EFI_ERROR (Status) && Status != EFI_NOT_FOUND) {
      DEBUG ((EFI_D_ERROR, "MdtpDisable Returned error: %r\n", Status));
    }
    Status = EnableEnforcingMode (FALSE);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "EnableEnforcingMode(FALSE) failed: %r\n", Status));
    }
    break;
  case DM_VERITY_KEYSCLEAR:
    Status = ResetDeviceState ();
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "VB Reset Device State error: %r\n", Status));
    }
    break;
  case SILENT_MODE:
    SilentBootMode = SILENT_MODE;
    break;
  case NON_SILENT_MODE:
    SilentBootMode = NON_SILENT_MODE;
    break;
  case FORCED_SILENT:
    SilentBootMode = FORCED_SILENT;
    break;
  case FORCED_NON_SILENT:
    SilentBootMode = FORCED_NON_SILENT;
    break;
  default:
    if (BootReason != NORMAL_MODE) {
      DEBUG ((EFI_D_ERROR,
             "Boot reason: 0x%x not handled, defaulting to Fastboot\n",
             BootReason));
    }
    break;
  }

  Status = RecoveryInit (&BootIntoRecovery);
  if (Status != EFI_SUCCESS)
    DEBUG ((EFI_D_VERBOSE, "RecoveryInit failed ignore: %r\n", Status));

  /* Populate board data required for fastboot, dtb selection and cmd line (non-fatal) */
  Status = BoardInit ();
  TBrd = GetTimerCountms ();
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error finding board information (non-fatal): %r\n", Status));
  }

  CaptureStockAblHandoff ();

  if (!BootIntoRecovery && IsStockAblRecoveryHandoff ()) {
    DEBUG ((EFI_D_WARN,
            "LinuxLoader: detected Recovery boot from StockABL handoff\n"));
    BootIntoRecovery = TRUE;
  }

  if (BootIntoRecovery && (OneShotAction != POST_ABL_ONESHOT_FASTBOOT_MENU)) {
    if (KeyPressed == SCAN_NULL) {
      GetKeyPress (&KeyPressed);
    }
    if (KeyPressed != FastbootHotkey) {
      BootIntoFastboot = FALSE;
    }
  }

  DEBUG ((EFI_D_WARN, "KeyPress:%u, FastbootHotkey:%u, BootReason:%u, SilentBoot:%u\n",
          KeyPressed, FastbootHotkey, BootReason, SilentBootMode));
  DEBUG ((EFI_D_WARN, "Fastboot=%d, Recovery:%d\n",
          BootIntoFastboot, BootIntoRecovery));

  FlushPrevLogsToLogFs ();
  TPrev = GetTimerCountms ();
  DEBUG ((EFI_D_WARN,
          "[PABL-TIME] ll: e=%lu c=%lu cfg=%lu b=%lu d=%lu p=%lu brd=%lu prv=%lu\n",
          T0, TC - T0, TCfg - TC, TBan - TCfg, TDev - TBan,
          TPtn - TDev, TBrd - TPtn, TPrev - TBrd));

  if (!IsLicenseTermsAccepted () && IsEnableDisplayMenuFlagSupported ()) {
    DEBUG ((EFI_D_WARN,
            "LinuxLoader: first-boot license terms not yet accepted; showing prompt\n"));
    if (PablGhWdogIsEnabled ()) {
      PablGhWdogDisarm ();
      DEBUG ((EFI_D_WARN, "LinuxLoader: HW WDOG guard disarmed for license terms\n"));
    }
    Status = DisplayLicenseTermsMenu (FALSE);
    if (!EFI_ERROR (Status)) {
      WaitForExitKeysDetection ();
    }
    if (IsLicenseTermsDeclined ()) {
      DEBUG ((EFI_D_WARN,
              "LinuxLoader: license terms declined; entering stock-restore-only Fastboot\n"));
      BootIntoFastboot = TRUE;
    } else if (IsLicenseTermsAccepted () && !BootIntoFastboot && IsBootHwWdogEnabled ()) {
      PablGhWdogArm (FixedPcdGet32 (PcdBootHwWdogTimeoutMs), NULL, NULL);
    }
  }

  if (!BootIntoFastboot) {
    if (OneShotAction == POST_ABL_ONESHOT_ESP) {
      Status = BootFromEsp (ImageHandle);
      DEBUG ((EFI_D_ERROR,
              "One-shot BootFromEsp returned: %r, entering Fastboot...\n",
              Status));
    } else if (OneShotAction == POST_ABL_ONESHOT_ANDROID) {
      Status = BootFromTrailingKernel (FALSE, SilentBootMode, BootReasonAlarm);
      DEBUG ((EFI_D_ERROR,
              "One-shot BootFromTrailingKernel returned: %r, entering Fastboot...\n",
              Status));
    } else if (BootIntoRecovery) {
      Status = BootFromTrailingKernel (TRUE, SilentBootMode, BootReasonAlarm);
      DEBUG ((EFI_D_ERROR,
              "Recovery BootFromTrailingKernel returned: %r, entering Fastboot...\n",
              Status));
    } else if (GetPrimaryBootTarget () == POST_ABL_PRIMARY_BOOT_ESP) {
      Status = BootFromEsp (ImageHandle);
      DEBUG ((EFI_D_ERROR,
              "Primary BootFromEsp returned: %r, entering Fastboot...\n",
              Status));
    } else if (GetPrimaryBootTarget () == POST_ABL_PRIMARY_BOOT_ANDROID) {
      Status = BootFromTrailingKernel (FALSE, SilentBootMode, BootReasonAlarm);
      DEBUG ((EFI_D_ERROR,
              "Primary BootFromTrailingKernel returned: %r, entering Fastboot...\n",
              Status));
    }
  }

fastboot:
  {
    BOOLEAN FastbootLogFlushed = FALSE;
    while (TRUE) {
      ClearBootToEspRequest ();
      ClearBootToAndroidRequest ();
      ClearBootToRecoveryRequest ();

      DEBUG ((EFI_D_WARN, "Launching fastboot UI...\n"));
      if (PablGhWdogIsEnabled ()) {
        PablGhWdogDisarm ();
        DEBUG ((EFI_D_WARN, "LinuxLoader: HW WDOG guard disarmed for Fastboot UI\n"));
      }
      if (!FastbootLogFlushed) {
        FlushMuRingLogToLogFs ("fastboot-init");
        FastbootLogFlushed = TRUE;
      }
      Status = FastbootInitialize ();
    if (IsBootToEspRequested ()) {
      ClearBootToEspRequest ();
      Status = BootFromEsp (ImageHandle);
      DEBUG ((EFI_D_ERROR, "BootFromEsp returned: %r, returning to Fastboot...\n", Status));
      gBS->Stall (2000000);
      continue;
    }
    if (IsBootToAndroidRequested ()) {
      ClearBootToAndroidRequest ();
      DisplayBootExecutingOverlay ();
      Status = BootFromTrailingKernel (FALSE, SilentBootMode, BootReasonAlarm);
      DEBUG ((EFI_D_ERROR,
              "BootFromTrailingKernel returned: %r, returning to Fastboot...\n",
              Status));
      gBS->Stall (2000000);
      continue;
    }
    if (IsBootToRecoveryRequested ()) {
      ClearBootToRecoveryRequest ();
      DisplayBootExecutingOverlay ();
      Status = BootFromTrailingKernel (TRUE, SilentBootMode, BootReasonAlarm);
      DEBUG ((EFI_D_ERROR,
              "Recovery BootFromTrailingKernel returned: %r, returning to Fastboot...\n",
              Status));
      gBS->Stall (2000000);
      continue;
    }

      DEBUG ((EFI_D_ERROR, "FastbootInitialize returned: %r, restarting Fastboot...\n", Status));
      gBS->Stall (1000000);
    }
  }

  /* Unreachable */
  __stack_chk_guard = DEFAULT_STACK_CHK_GUARD;
  DeInitThreadUnsafeStack ();
  return EFI_SUCCESS;
}
