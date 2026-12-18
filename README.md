# UniXNU-opd2515

OPPO Pad mini（`OPD2515` / `OP6548L1`，骁龙 8 Gen 5 `SM8845P` “Alor”，12 GiB RAM / 256 GiB UFS）的 **UniXNU 格式 2（`schema_version = 2`）** 开源研究设备仓库，主目标为 **iPadOS 27.0.1（`arm64e`，`ipados-27.0.1-24A446`）**，并保留 `ipados-17.7.11-21H461`（`arm64`）作为对照回退配置。

> **项目关系说明**：本仓库专注于开源 **iPadOS 27.0.1** 移植研究；日常主力 **原生 macOS 27.3** 请前往独立仓库 [`nansi00/OPPO-Pad-Mini-macOS-Release`](https://github.com/nansi00/OPPO-Pad-Mini-macOS-Release)（fork 自 `GuangYiDing/OPPO-Pad-Mini-macOS-Release`）。
>
> **完整进度与接续指南**：请直接阅读 **[HANDOVER.md](HANDOVER.md)** 与 **[porting.toml](porting.toml)**。

## 当前移植进度（截至 2026-12-18）

| 阶段 / 子系统 | 状态 | 实机 / CI 验证摘要 |
| --- | --- | --- |
| Stage 1–2：BDS Fastboot + `UniXNU.efi` + `DarwinBoot.efi` | **已实机验证** | 208 MiB RAMDisk 内存引导（0 写盘）加载 `kernel.macho` + ADT + v2 TrustCache + `root-policies.bin` + `scratch-data.img` |
| Stage 3–4：arm64e EL1 PAC + 6 GiB DRAM MMU + GICv3 | **已实机验证** | Gunyah EL2 下 5 组 PAC 寄存器不陷入；`use_contiguous_hint=0` 通过 `arm_vm_prot_finalize` |
| Stage 5：8 核 Oryon SMP + CoreCrypto POST + AMFI + APFS | **已实机验证** | 配合 `UniXNU-sm8845-common` `sm8845-mpidr-aff2.patch` 达成 **`topo=8 real=8 online=8/8`**，每核定时器与 SGI IPI 均活跃 |
| Stage 5.5：GOP 滚动文本控制台 + `IOMobileFramebufferLegacy` | **已实机验证** | 去除 `offline-mobile-graphics-client=1` 后通过 `IOMobileFramebufferLegacy::start()`，`opd2515-fb` 创建 **`1680×2520` 默认 Surface（`status 0x0 valid 1`）** |
| Stage 6a：SM8845P UFS 4.0 只读全链路 + 36-bit HLOS DMA | **已实机验证** | `DME_HIBER_EXIT (0x18)` + `IS.UHXS` 唤醒 HS-G5，采用固件 `SMR[0]->cb0`（VA64 bypass 无 `SBFES`），读出 `SAMSUNG KLUEG4RHKF-F0H1`、`CAP16`、`LBA 1 EFI PART` 及 `0x8c4969000` 36-bit DMA `ocs=0x0` |
| Stage 6b/7：`ShengUfs` + `SourceStorage` + 16 KiB VA 对齐 | **CI 绿灯待实机** | 已合入 `opd2515-source-storage.patch`、`&ufs` 启用及 `opd2515-vm-align-16k-user-va.patch`（`macos-26` CI Run `#50042518892` 绿灯通过）；当前暂停实机挂载以将 256 GB 平板空间优先让给 macOS 27.3，后续随时可接续 |

## 安全红线

- **Bring-up 阶段仅允许内存引导 `fastboot boot`**，禁止对 `boot_*`、`abl_*`、`xbl_*`、`sde88`、`persist`、`userdata` 执行 `fastboot flash` / `erase` / `format`。
- 禁止向仓库提交 `UNIXNU_UNIQUE_CHIP_ID`、`owner.pem` 私钥、Apple IPSW/DMG、`kernelcache`、`trustcache` 或厂商闭源固件。

## 实机硬件清单（从本机 live FDT / sysfs 实测）

| 项目 | 实测值 |
| --- | --- |
| 机型 / 代号 | `OPD2515` / `OP6548L1` |
| SoC | `SM8845P`（`ALORP`，`soc_id = 727`，rev `1.0`） |
| CPU | 8x Oryon（Cluster 0: 6x `0x0..0x500`，Cluster 1: 2x `0x10000..0x10100`），PSCI `smc`，19.2 MHz 定时器 |
| 中断控制器 | GICv3 @ `0x17000000` / `0x17080000`（stride `0x40000`，`#interrupt-cells = 3`） |
| 内存 | 12 GiB LPDDR5X；Bring-up 窗口 `0x980000000`–`0xB00000000`（6 GiB，已核对 69 个 `reserved-memory` 无重叠） |
| 显示 | 1680×2520 BOE `XN254_P_D_A0040`，`cont_splash_region` @ `0xFC800000` + `0x2B00000` |
| 存储 | UFS 4.0 `0x1d84000` + PHY `0x1d80000` + APPS SMMU `0x15000000`（SID `0x60` -> `cb0`） |
| 触控 / 无线 / 音频 / GPU | Goodix `GT9966` (SPI) / `WCN7750` (ICNSS) / `WCD9378` / Adreno 829 (`gen8-9-0` @ `0x3d00000`, GMU `0x3d37000`) |

完整硬件记录见 [docs/evidence/live-hardware-inventory.txt](docs/evidence/live-hardware-inventory.txt)、[porting.toml](porting.toml) 与 [HANDOVER.md](HANDOVER.md)。

## 目录结构与构建

与上游仓库和共享 SoC 仓库同级放置：

```text
unios/
  UniXNU/                      # 上游 UniXNU 主仓库
  UniXNU-sm8845-common/        # 共享 SM8845 SoC 仓库 (nansi00/UniXNU-sm8845-common)
  UniXNU-opd2515/              # 本设备仓库 (nansi00/UniXNU-opd2515)
```

本地（WSL2 Ubuntu / Linux / macOS）校验配置与 DTS：

```sh
cd ../UniXNU
./unixnu defconfig opd2515_ipados27_defconfig -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
./unixnu status --json -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
python3 scripts/porting-record.py check --device ../UniXNU-opd2515
```

使用 GitHub Actions（`macos-26` Runner）构建 XNU 内核：
1. 手动触发 Actions 中的 **OPD2515 macOS kernel build**（默认 `os = 27`，产出 `kernel.macho` + `root-policies.bin`）。
2. 如需重建 iPadOS 27 Data 种子，手动触发 **Build iPadOS 27 Data Seed (22 GiB)**（`macos-15` Runner）。
3. 本地用 `UNIXNU_UNIQUE_CHIP_ID=<8位十六进制> bash tools/pack-ipados27-bootimg.sh` 组装 208 MiB `out/boot-ipados27.img`。
