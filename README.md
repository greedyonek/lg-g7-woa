# LG G7 ThinQ (`judyln`) — Windows 11 ARM64 (WoA) Bring-up

本项目记录并开源了在 **LG G7 ThinQ (`judyln`, Qualcomm SDM845)** 上运行原生 **Windows 11 ARM64** 过程中完成的全套底层适配成果，包括 **自定义 UEFI DSDT 补丁**、**从零编写的 SiliconWorks SW49410 10 点 SPI 触控驱动**、**原生高通 WCN3990 Wi-Fi/蓝牙子系统启动** 以及 **3.5mm 耳机 + 底部 Boombox 扬声器（NXP TFA9872）完整音频栈与音量控制修复**。

---

## 功能支持现状

| 模块 | 状态 | 技术方案 |
|---|---|---|
| **UEFI / ACPI 启动** | 正常 | 基于 `edk2-msm` + [patch_judyln_dsdt.py](scripts/patch_judyln_dsdt.py) + [fix_bootshim_judyln.py](scripts/fix_bootshim_judyln.py) |
| **显示输出** | 正常 | 1440×3120 原生分辨率（`SimpleFb` / Adreno 630） |
| **10 点触控 + 息屏唤醒** | 正常 | 自研 KMDF + VHF + SPB 驱动 [sw49410_touch.c](drivers/sw49410/sw49410_touch.c)（`SPI6`） |
| **原生 Wi-Fi (WCN3990)** | 正常 | 提取 LG OEM 签名固件 + `qcpil850` 160 MiB 补丁 + [qcsubsys850.inf](drivers/subsystems/qcsubsys850.inf) |
| **原生蓝牙 & 蓝牙音频** | 正常 | WCN3990 蓝牙 + 高通 ADSP Offload |
| **3.5mm 耳机孔 + 音量调节** | 正常 | WCD9341 (Tavil) + PEP0 激活 ES9218P Low Power Bypass 物理直通开关 |
| **Boombox 底部外放 + 音量调节** | 正常 | `IC11` (`SE10` I2C) + `AMP0` (`TFA9872 @ 0x34`) + `QUAD MI2S` + 31 级 ACDB 音量表修补 |
| **内置麦克风** | 正常 | WCD9341 AMIC 采集通道 |

---

## 核心技术突破与踩坑记录

### 1. UEFI & DSDT 关键修复（`scripts/patch_judyln_dsdt.py` & `scripts/fix_bootshim_judyln.py`）
- **ABL 引导修复**：`edk2-msm` 默认 `BootShim` 的伪 Linux ARM64 头 `text_offset` 和 `image_size` 为 `0`，会被 LG G7 ABL 拒绝并退回 Fastboot。通过 [fix_bootshim_judyln.py](scripts/fix_bootshim_judyln.py) 修补为 `0x80000` / `0x800000`、对齐 4KB UFS 扇区并打包兼容 DTB。
- **DSDT AML 占位符溢出修复**：修复 `MsPlatformDevicesLib` 运行时回填导致的 `INACCESSIBLE_BOOT_DEVICE` 蓝屏。
- **`qcspi850.sys` SPI 描述符版本坑**：经反汇编确认 SDM845 原生 `qcspi850.sys` 严格要求 ACPI `SpiSerialBus` **v1（`RevisionId = 0x01`）**，会直接拒绝 `SpiSerialBusV2`。我们对 `TSC1`（`\_SB.SPI6`）与 `AUDD`（`\_SB.SPI9`）均统一使用 `SpiSerialBus` v1。

### 2. 从零编写 SiliconWorks SW49410 10 点 SPI 触控驱动（`drivers/sw49410/`）
- 在 DSDT 中新增 `Device (SPI6)`（`QUPV3 SE5`, `0x00894000`, IRQ `0x027E`, GPIO 85–88）与 `PEP0` 时钟/总线仲裁表，并将 `TSC1`（`ACPI\LGSW1234`）绑定到 `\_SB.SPI6`（6 MHz, Mode 0）+ GPIO 31 中断 + GPIO 32 复位。
- 驱动 [sw49410_touch.c](drivers/sw49410/sw49410_touch.c) 基于 WDF + SPB + Microsoft Virtual HID Framework (VHF) 实现完整 10 指多点触控上报，并通过 `PoRegisterPowerSettingCallback(GUID_CONSOLE_DISPLAY_STATE)` + 2 秒看门狗 + 启动自愈机制彻底解决 Modern Standby 息屏后触控掉线问题。

### 3. 原生 WCN3990 Wi-Fi 与子系统拉起（`scripts/extract_lg_fw.py` & `scripts/patch_qcpil850_160m.py`）
- 使用 [extract_lg_fw.py](scripts/extract_lg_fw.py) 从本机 `modem_a` 分区提取并重打包 6 个 LG OEM 签名 Hexagon/WLAN 固件（`qcadsp850.mbn`、`qccdsp850.mbn`、`qcdsp1v2850.mbn`、`qcdsp2850.mbn`、`qcslpi850.mbn`、`wlanmdsp.mbn`）。
- 解决 `PAGE_FAULT_IN_NONPAGED_AREA (0x50)` 蓝屏的两大根因：
  1. 在 [qcsubsys850.inf](drivers/subsystems/qcsubsys850.inf) 中禁用与系统内存 `HLOS 4 (0x99100000)` 冲突的 `ACPI\QCOM02B9`（`QSM_`），并直接匹配 `ACPI\QCOM023E`（`AMSS`）与 `ACPI\QCOM023D`（`ADSP`）。
  2. LG G7 的 `qcdsp2850.mbn` 虚拟地址跨度为 **137 MiB（`0x08900000`）**，超出高通 `qcpil850.sys` 硬编码的 **125 MiB（`0x07D00000`）** 上限。[patch_qcpil850_160m.py](scripts/patch_qcpil850_160m.py) 自动将全部 8 处 ARM64 `MOVZ wN, #0x07D0, LSL #16` 修补为 **160 MiB（`0x0A000000`）** 并重算 PE 校验和。

### 4. 完整音频栈：3.5mm 耳机孔 + Boombox 外放 + 音量控制
- **修正 DSDT 音频设备树**：将 `Device (AUDD)` 子设备 ID 由三星残留的 `SAMM0803`/`SAMM0801` 改为高通标准 `QCOM0277`/`QCOM0262`，并将 `SPI9` 描述符改为 v1。
- **3.5mm 耳机孔直通**：LG G7 的 3.5mm 耳机孔串接在 ESS ES9218P 内部模拟开关之后，默认处于关断态。在 `PEP0` `AUDD FSTATE 0` 中加入 LG G7 专属上电序列（`LDO19A = 3.3V`、`PMI8998 GPIO 2 = Low`、`TLMM GPIO 40 = High`、`PM8998 GPIO 12 = High`），激活 **Low Power Bypass** 直通 WCD9341。
- **Boombox 底部外放（NXP TFA9872）**：
  - 在 DSDT 中新增 `Device (IC11)`（`QUPV3 SE10` I2C, `0x00A88000`, IRQ `0x0183`, GPIO 55/56）与 `Device (AMP0)`（`ACPI\GTFA9872`, I2C `0x34`），并在 `PEP0 AUDD COMPONENT 0x0D` 启用 **QUAD MI2S Rx**（GPIO 61/58/59/57）。
  - 搭配 `TFA987x_amp` 功放驱动并将 `TopologySpeaker` 指向 `DeviceID = 0x49`（`QUAT_MI2S_RX`, 48 kHz / 16-bit）。
- **修复外放“锁死最大音量无法调节”**：
  - 拆包分析高通参考 `General_cal.acdb` 发现，`DeviceID 0x49` 的 `AVOLLUT0` 31 级音量表全部写死了 `0x2000 (0 dB)`，且 `DPROPLUT` 声道映射 `0x12a4b` 全为 `0`、`0x12eed` 为 `0`。
  - [patch_general_acdb_vol.py](scripts/patch_general_acdb_vol.py) 为 `0x49` 注入标准 **31 级立体声音量曲线（-45.0 dB → 0.0 dB）**，并将 `0x12a4b` 设为 `[1, 2]`、`0x12eed` 设为 `[1, 48000, 0x1da]`，实现外放与 3.5mm 耳机一致的丝滑音量调节。

---

## 仓库目录结构

```text
.
├── .github/workflows/
│   ├── build-uefi.yml               # GitHub Actions 云端自动编译 LG G7 UEFI (edk2-msm + DSDT 补丁)
│   └── build-touch-driver.yml       # GitHub Actions 云端自动编译并签名 SW49410 ARM64 触控驱动
├── drivers/
│   ├── sw49410/                     # 自研 SiliconWorks SW49410 10 点 SPI 触控驱动源码与 INF
│   ├── subsystems/                  # 修改后的 qcsubsys850.inf（修复 QCOM02B9 内存冲突）
│   └── audio/                       # 适配 LG G7 的音频扩展 INF（qcauddev_ext / Miniport_ext / tfa987x_amp）
└── scripts/
    ├── patch_judyln_dsdt.py         # LG G7 完整 DSDT 补丁与 iasl 校验脚本
    ├── fix_bootshim_judyln.py       # LG G7 ABL BootShim 头与 DTB 修补脚本
    ├── extract_lg_fw.py             # 从本机 modem_a 提取 6 个 OEM 签名 .mbn 固件
    ├── patch_qcpil850_160m.py       # qcpil850.sys 125 MiB -> 160 MiB 补丁脚本
    ├── patch_general_acdb_vol.py    # General_cal.acdb DeviceID 0x49 音量曲线与声道映射补丁
    └── install_cert.py              # 离线向 Windows SOFTWARE 注册表注入测试签名证书
```

---

## 快速使用（Release 成品包）

完整预编译产物已发布在 **GitHub Releases (`v1.0.0`)**：

1. **刷入 UEFI**：将 `boot-judyln-2026-audio-v6-fixed.img` 刷入 `boot_a` / `boot_b`。
2. **开启测试签名**：在 Windows BCD 中启用 `testsigning Yes` 与 `nointegritychecks Yes`，并用 `scripts/install_cert.py` 导入测试证书（`sw49410_test.cer`、`qcpil850_test.cer`）。
3. **注入驱动**（离线 DISM）：
   - 先注入基础驱动包（`woa-lge/LGE-Drivers` `judyln`）
   - 注入 `sw49410-touch-v3.zip`（触控）
   - 运行 `scripts/extract_lg_fw.py` 提取本机 `modem_a` 固件，部署 `qcpil850_160m.zip`（Wi-Fi/蓝牙/子系统）
   - 注入 `audio-judyln-pack.zip`（完整音频 + 功放 + 修补好的 `General_cal.acdb`）

---

## 致谢

- [edk2-porting/edk2-msm](https://github.com/edk2-porting/edk2-msm) & [edk2-porting/WOA-Drivers](https://github.com/edk2-porting/WOA-Drivers)
- [woa-lge/LGE-Drivers](https://github.com/woa-lge/LGE-Drivers)
- [Project-Aloha/tfa987X_win](https://github.com/Project-Aloha/tfa987X_win)
- [LineageOS/android_kernel_lge_sdm845](https://github.com/LineageOS/android_kernel_lge_sdm845)（硬件引脚与设备树参考）
