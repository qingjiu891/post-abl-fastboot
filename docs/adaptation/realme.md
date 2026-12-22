# 真我 / 欧加设备适配速查

[返回 README](../../README.md) | [新设备适配完整指南](new-device-guide.md) | [一加设备适配速查](oneplus.md)

首个目标机型：真我 GT7 Pro 竞速版（`RMX5090` / `piloti`，SM8750 / `PakalaPkg`，1264x2780）。当前状态：声明式档案草案 `config/devices/sm8750/realme-piloti.json` 已建立，原厂固件逆向、设备目录与编译校验均未完成，尚未产出可刷镜像。

## 平台基线

- SoC 与平台包：SM8750（骁龙 8 至尊版，第一代 8 Elite）对应 `PakalaPkg`，`silicon_seed_from: "Silicon/QC/Sm8850/QcomPkg"`，可复用 `Silicon/QC/Sm8750` 与通用 Core。
- 厂商库：欧加（OPPO / 真我 / 一加）不继承联想 `oemowninfo`、`BoardIdDxe`、RPMB `OemRegion` 或 `BL_UNLOCK_SN1/2` 体系，Dsc 绑定保持 `OemPlatformLibNull.inf`。
- 私有分区：`persist`、`modemst1`、`modemst2`、`fsg`、`fsc`、`param`、`oplusreserve*`、`devinfo` 只允许只读备份，适配过程不改写。
- OTA Bridge：未建档机型 `gpt_holes=auto` 默认为 `0` 洞，无需 LUN4 三洞映射；若无需钉住修改版 `abl`/`xbl`，可在 `/data/adb/pabl_ota/config.conf` 将 `pinned_partitions` 设为 `none`。

## 「类似 8E5 假回锁」的路线辨析

社区所谓「8E5 假回锁」（GBL Root Canoe）依赖 SM8850 / SM8845 的 `efisp` 分区与 ABL 中未修复的 GBL 漏洞，将 `BDS.efi` 裸写入 `efisp` 并以打补丁的 `boot.efi` 向上层报告 `locked`。SM8750（`piloti` 所属平台）不是该漏洞的适用平台，**不可直接套用 efisp / GBL 方案**。

在 SM8750 上，PABL-FB 实现 `green` / `locked` 效果的机制是 `docs/android-no-avb-boot.md` 中的 NO_AVB 路径：

- 从活动槽位 `gpt_main4` 移除 `vbmeta_a`（及 `pvmfw_a` / `pvmfw_b`，若存在），使 `GetAVBVersion() == NO_AVB`；
- `ProvisionKeyMintForNoAvb()` 从 `vbmeta_system_<slot>` / `vbmeta_<slot>` 解析 OEM `AVB0` 公钥作为 RoT，以 `Data.Color = GREEN`、`Data.IsUnlocked = FALSE` 调用 `KeyMasterSetRotAndBootState()` 与 `SetVerifiedBootHash()`，联动 `ShareKeyMintInfoWithSPU()`，并调用 `KeyMasterGetFRSAndUDS()`（`0x219`）与 `VBSendMilestone()` 对齐 FRS；
- 一阶段 CPIO 去 `avb` + 二阶段只读 EROFS bind mount 覆盖 `/vendor/etc/fstab.qcom`，保证 `/dataext` 与全部 vendor 分区正常挂载；
- `bootconfig` 写入 `androidboot.verifiedbootstate=green`、`androidboot.vbmeta.device_state=locked` 及动态 `vbmeta.digest`。

两条路线互斥，必须先只读确认硬条件再选择：

| 路线 | 前提 | 效果 | 设备档案 |
| --- | --- | --- | --- |
| NO_AVB `green/locked` | `vbmeta_a` 可移除且原厂 ABL 允许以 NO_AVB 移交 | 用户空间与 KeyMint/SPU/FRS 均为 `green/locked`；保留 `/data` 加解密 | `supports_no_avb: true`，`PcdPablNoAvbSupported\|TRUE` |
| AVB2 透传 | 原厂 ABL 移交前已封锁 TZ，`vbmeta_a` 不可移除 | 保持 `orange/unlocked`，可引导无签名内核与 DSU，但**不是假回锁** | `supports_no_avb: false`，`PcdPablNoAvbSupported\|FALSE`（参考 `sm8475/xiaomi-mayfly`） |

已知限制：即便 NO_AVB `green/locked` 打通，硬件密钥证明（Key Attestation）仍反映底层硬件熔丝与早期引导链，依赖服务端校验原厂签名链的高级别远程证明不会因此改变；同时只读系统分区的 dm-verity 块级完整性保护会关闭。

## 只读检测清单（在任何写入之前）

在已解锁 BL 且已 root 的设备上，先只收集信息，不做任何写入：

```bash
adb shell 'getprop ro.product.device; getprop ro.product.model; getprop ro.boot.verifiedbootstate; getprop ro.boot.vbmeta.device_state; getprop ro.boot.slot_suffix'
adb shell 'ls -l /dev/block/by-name/ | grep -Ei "efisp|vbmeta|pvmfw|abl|xbl|boot|gpt|oplus"'
adb shell 'for p in boot_a init_boot_a vendor_boot_a vbmeta_a vbmeta_system_a abl_a gpt_main4; do echo "== $p"; blockdev --getsize64 /dev/block/by-name/$p 2>/dev/null; done'
```

将结果交给 `scripts/analyze_target_firmware.py` 对原厂线刷包（`uefi.elf`、`xbl_config.elf`、`boot.img`、`vendor_boot.img`、`gpt_main4.bin`、`rawprogram*.xml`）做离线勘察，产出 `firmware_survey.json` / `firmware_survey.md` 与关键 DXE 二进制。

## 实机只读采集结果（RMX5090_16.0.3.500(CN01)）

以下来自 adb 只读查询，未对设备做任何写入：

- 标识：`ro.product.device=RE602CL1`、`ro.product.model=RMX5090`、`ro.product.brand=realme`；因此设备档案 `aliases` 必须包含 `RE602CL1`。
- 系统：`Android 16`（SDK 36），`ro.build.display.id=RMX5090_16.0.3.500(CN01)`，fingerprint `realme/RMX5090/RE602CL1:16/BP2A.250605.015/V.43cab0e-21c86e9-221977d:user/release-keys`。原厂固件基线须与此版本一致。
- 锁态：首次采集时 `ro.boot.flash.locked=1`、`ro.boot.verifiedbootstate=green`、`ro.boot.vbmeta.digest` 有值；用户说明系 TEE 模拟类模块在起作用，现已关闭该类模块，需在重启后重新只读复核真实锁态，再据此决定路线（用户态 root 与底层锁态是两回事）。
- 分区表关键事实：无 `efisp` 分区，故 8E5 GBL Root Canoe 方案在本机不适用；存在 `vbmeta_a/b`、`pvmfw_a/b`、`vbmeta_system_a/b`、`vbmeta_vendor_a/b`、`featenabler_a/b`、`oplus_sec_a/b`、`oplusstanvbk_a/b`、`oplusreserve1..5`、`oplusdycnvbk`、`uefi_a/b`、`xbl_config_a/b`、`logfs`、`misc`、`devinfo`、`persist`。
- `ro.product.ab_ota_partitions` 包含 `abl`、`boot`、`featenabler`、`init_boot`、`oplus_sec`、`oplusstanvbk`、`pvmfw`、`uefi`、`uefisecapp`、`vbmeta`、`vbmeta_system`、`vbmeta_vendor`、`vendor_boot`、`xbl`、`xbl_config` 等，OTA Bridge 钉住分区策略需据此配置。
- 权限现状：开启 ADB Root 后 `adb shell` 为 `uid=0(root)`（`u:r:ksu:s0`），已通过 `scripts/read_only_dump.sh` 只读提取活动槽位关键分区与 LUN4 GPT 主表；关闭 TEE 模拟类模块后复核 `ro.boot.flash.locked=1`、`ro.boot.verifiedbootstate=green`、`ro.boot.vbmeta.digest` 为空，真实底层锁态仍需结合 `fastboot getvar unlocked` 与后续 NO_AVB 可行性一并判断。

## 离线固件勘察结果

由 `scripts/analyze_target_firmware.py` 对只读提取的原厂分区分析生成，完整数据见 `survey_piloti/firmware_survey.json` 与 `survey_piloti/firmware_survey.md`。

- `xbl_config_a.img`：解析出 27 个 MEM 区域与完整 `/sw/uefi/int_param`，其中 `DloadCookieAddr=0x01FD9000`、`DRAM_CLK_PERIOD_ADDR=0x240BA050`、`SharedIMEMBaseAddr=0x14680000`（与 SM8750 通用值一致）。`DXE_Heap` 为 `0xBE360000 + 0x19CA0000`（到 `0xD8000000`），`Display_Demura` 为 `0xA3500000 + 0x02C80000`，`UEFI_FD` 为 `0xA7000000 + 0x00400000`，`UEFI_Stack` 为 `0xA760D000 + 0x00040000`。
- `vendor_boot_a.img`：BootImg v4，含 43 个 `/reserved-memory` 区域；无任何区域与 `DXE_Heap` 重叠。高位区域为 `tz_merged_region@d8000000`、`trust_ui_vm_region@f3800000`、`oem_vm_region@f7c00000`（no-map）、`llcc_lpi_region@ff800000`（no-map）。因此 `"Kernel Log"` 选用 `0xF3000000 + 0x00200000` 空闲窗口，自编译 `"UEFI FD"` 选用 `0xFF300000 + 0x00400000`，均避开上述保留区。
- `gpt_main4`（LUN4，GPT 头在 LBA 8、条目从 LBA 16 起）：87 个有效分区，无 `efisp`；`vbmeta_a` 为 LBA `138970..138985`（16 sectors），`vbmeta_b` 为 `434168..434183`，`pvmfw_a` 为 `294718..294973`（256 sectors），`pvmfw_b` 为 `582236..582491`，`uefi_a` 为 `6..1285`。
- `uefi_a.img`：210 个 FFS 模块、93 个 RawFiles、14 个关键 DXE（`ClockDxe`、`SPMIDxe`、`QcomWDogDxe`、`UFSDxe`、`UsbConfigDxe`、`PmicDxe`、`QcomChargerDxeLA`、`TzDxeLA`、`EXFG` 相关等），已提取至 `survey_piloti/dxe/`。**14 个关键 DXE 的 SHA256 与仓库已建档机型均无完全一致指纹，所有补丁偏移必须重新逆向，禁止套用任何其他机型偏移。**
- 以上内存映射已写入 `config/devices/sm8750/realme-piloti.json` 的 `verify.memory_map_checks`；`dxe_binary_patches`、`apriori_order`、`required_raw_files` 保持为空，待逆向完成后补齐。

## 逆向与建档顺序

1. 对齐 `xbl_config.elf` 的 `/soc/memorymap`、`/soc/registermap` 与 `/sw/uefi/int_param`（`DloadCookieAddr`），核对 `vendor_boot` DTB 的 `/reserved-memory` 是否与 `DXE Heap` 冲突，确定 `"UEFI FD"`（SM8750 常用 `0xFF300000`）、`"Kernel Log"` 与 `"HWFence Shmem"` 区域。
2. 从 `uefi.elf` 解包 FFS，按 `APRIORI` 顺序生成 `APRIORI.inc`、`DXE.dsc.inc`、`DXE.inc`，提取 `Panel_*.xml`、`sprconfig_*.xml`、`logo1.bmp` 与 `*.cfg` 到 `Binaries/RawFiles/`，按面板 `HorizontalActive` / `VerticalActive` 设置分辨率与字符行列数（`width / 8`、`height / 19` 向下取整）。
3. 用 `llvm-objdump` / Ghidra 逐一定位 `ClockDxe`、`SPMIDxe`、`QcomWDogDxe`、`UFSDxe`、`UsbConfigDxe`、`PmicDxe`、`QcomChargerDxeLA`、`TzDxeLA`、`EXFG` 的补丁偏移，核对 `.reloc` 表零冲突。若勘察报告显示某驱动 SHA256 与仓库已建档机型完全一致，方可复用该机型偏移；否则必须重新逆向。
4. 补全 `config/devices/sm8750/realme-piloti.json` 的 `verify` 断言，删除 `_status`，确认路线后再定 `supports_no_avb`；仅在通过校验后把 `release.generate_update_json` 设为 `true`。
5. 执行 `bash scripts/build.sh --device sm8750/realme-piloti --clean` 与 `python3 scripts/verify_rebuilt_images.py --device-spec sm8750/realme-piloti`，确认 `ALL VERIFICATION CHECKS PASSED.`。

## 安全红线

> [!CAUTION]
> **未经对本机当前系统版本原厂固件逆向验证前，严禁套用其他机型或版本的 `SPMIDxe`、`PmicDxe`、`ClockDxe`、`QcomChargerDxeLA` 补丁偏移或内存映射地址；错误的 SPMI / 充电 / 温控写入可能永久损坏硬件或引发电池热失控。**
>
> **在完成 `boot_a/b`、`init_boot_a/b`、`vendor_boot_a/b`、`dtbo_a/b`、`vbmeta*`、`gpt_main*`、`persist`、`modemst1/2`、`fsg`、`fsc`、`devinfo` 与 `oplusreserve*` 完整只读备份，并确认能刷回对应版本完整原厂签名镜像前，严禁回锁 Bootloader 或格式化 `userdata` / `metadata`。**
>
> **NO_AVB `green/locked` 路径下绝不可向 `KeyMasterSetRotAndBootState()` 传入非 `GREEN` 颜色；在 `efuse=1` 设备上可能触发不可逆的硬件/安全状态篡改熔丝。**
>
> **因 `QcomChargerDxeLA` 温度采样被替换为恒定值，严禁在高温、低温、散热不良或无人值守状态下长时间停留在 Post-ABL UEFI / Fastboot 界面连接电源充电。**

## 非破坏性试机顺序

1. 完整只读备份上述关键分区（EDL 或 root 下 `dd`），校验备份哈希。
2. 在原厂 Fastboot 下仅执行 `fastboot boot output/target/product/sm8750/realme-piloti/nosb_debug/images/uefi_piloti_nosb_v4.img` 从内存引导，不写任何分区。
3. 逐项确认：面板显示无灰屏/花屏、按键与 USB Fastboot 枚举正常、电池电压读数正常、`fastboot getvar noavb-supported` 与 `oem-rot-*` 状态符合所选路线、`logfs` 日志留存正常、可重启回 Android。
4. 全部稳定后再考虑写入 `boot` 分区与安装 `pabl_ota_bridge.zip`；完成一次全量 OTA 以便模块准备增量 OTA。
