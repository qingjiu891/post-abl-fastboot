[PcdsFixedAtBuild.common]
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x300000000        # 12GB baseline (RamPartitionDxe probes full RAM)

  # Generated from read-only survey. Resolution 1264x2780.
  gAndromedaPkgTokenSpaceGuid.PcdMipiFrameBufferWidth|1264
  gAndromedaPkgTokenSpaceGuid.PcdMipiFrameBufferHeight|2780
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
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosBoardModel|"piloti"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosProcessorModel|"Snapdragon (TM) 8 Elite"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosProcessorRetailModel|"SM8750"
  gAndromedaPkgTokenSpaceGuid.PcdABLProduct|"piloti"

[PcdsDynamicDefault.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoHorizontalResolution|1264
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoVerticalResolution|2780
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|1264
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|2780
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|158  # 1264 / 8
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|146     # 2780 / 19
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|158       # 1264 / 8
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|146          # 2780 / 19
