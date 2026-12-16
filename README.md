# UniXNU-opd2515

OPPO Pad mini（`OPD2515` / `OP6548L1`，骁龙 8 Gen 5 `SM8845P` “Alor”，12 GiB RAM / 256 GiB UFS）的 **UniXNU 格式 2（`schema_version = 2`）** 设备仓库，主目标为 **iPadOS 27.0.1（`arm64e`，`ipados-27.0.1-24A446`）**，并保留 `ipados-17.7.11-21H461`（`arm64`）作为对照回退配置。

## 安全红线

- **Bring-up 阶段仅允许 `fastboot boot`**，禁止对任何分区执行 `fastboot flash`、`erase` 或 `format`。
- 禁止向仓库提交 `UNIXNU_UNIQUE_CHIP_ID`、Apple IPSW、kernelcache、trust cache 或厂商闭源固件。

## 实机硬件清单（从本机 live FDT / sysfs 实测）

| 项目 | 实测值 |
| --- | --- |
| 机型 / 代号 | `OPD2515` / `OP6548L1` |
| SoC | `SM8845P`（`ALORP`，`soc_id = 727`，rev `1.0`） |
| CPU | 8x Oryon（Cluster 0: 6x `0x0..0x500`，Cluster 1: 2x `0x10000..0x10100`），PSCI `smc`，19.2 MHz 定时器 |
| arm64e / PAC | 全部 8 核在 Linux EL1 下报告 `paca`、`pacg`（XNU EL1 五组密钥寄存器不陷入需首轮实机验证） |
| 中断控制器 | GICv3 @ `0x17000000` / `0x17080000`（stride `0x40000`，`#interrupt-cells = 3`） |
| 内存 | 12 GiB LPDDR5X；Bring-up 窗口 `0x980000000`–`0xB00000000`（6 GiB，已核对 69 个 `reserved-memory` 无重叠） |
| 显示 | 1680×2520 BOE `XN254_P_D_A0040`，`cont_splash_region` @ `0xFC800000` + `0x2B00000` |
| 存储 | UFS `0x1d84000` + PHY `0x1d80000`；`userdata` (`/dev/block/sda15`) 4K LBA `4379372`..`61853690`（256 GiB 机型） |
| 触控 / 无线 / 音频 / GPU | Goodix `GT9966` (SPI) / `WCN7750` (ICNSS) / `WCD9378` / Adreno 829 (`gen8-9-0` @ `0x3d00000`, GMU `0x3d37000`) |

完整记录见 [live-hardware-inventory.txt](docs/evidence/live-hardware-inventory.txt) 与 [porting.toml](porting.toml)。

## 目录结构与构建

与上游仓库同级放置：

```text
unios/
  UniXNU/                # 上游 UniXNU 主仓库
  UniXNU-sm8845-common/  # 共享 SM8845 SoC 仓库
  UniXNU-opd2515/        # 本设备仓库
```

本地（WSL2 Ubuntu / Linux / macOS）校验配置与 DTS：

```sh
cd ../UniXNU
./unixnu defconfig opd2515_ipados27_defconfig -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
./unixnu fetch -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
./unixnu status --json -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
./unixnu tree -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
python3 scripts/porting-record.py check --device ../UniXNU-opd2515
```

使用 GitHub Actions（`macos-26` Runner）构建 XNU 内核：
1. 将 `UniXNU-sm8845-common` 与 `UniXNU-opd2515` 推送到你的 GitHub 账号；
2. 将 `feeds.toml` 与 `.github/workflows/macos-build.yml` 中的 `REPLACE` 替换为你的 GitHub 用户名，并为 `UniXNU-opd2515` 添加仓库 Topic `unixnu`；
3. 在仓库 Settings → Secrets 添加 `UNIXNU_UNIQUE_CHIP_ID`（8 位十六进制平台种子）；
4. 手动触发 Actions 中的 **OPD2515 macOS kernel build**。
