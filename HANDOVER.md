# UniXNU-opd2515 技术交接与复现手册（iPadOS 27.0.1 / SM8845P）

本文档记录 OPPO Pad mini（`OPD2515` / `OP6548L1`，Qualcomm `SM8845P` “Alor”）移植开源 **UniXNU Format 2 iPadOS 27.0.1（`24A446`，arm64e）** 的全部实机进展、关键踩坑与修复结论，以及更换工作环境后如何一键接续推进。

---

## 一、仓库分工（已彻底分离）

| 仓库 | 用途 | 当前状态 |
| --- | --- | --- |
| [`nansi00/UniXNU-sm8845-common`](https://github.com/nansi00/UniXNU-sm8845-common) | 共享 SM8845P SoC 设备树与 XNU 补丁（`sm8845-mpidr-aff2.patch` 等） | 已推 `main`（`50a5a67`），8 核 SMP 实机验证 |
| [`nansi00/UniXNU-opd2515`](https://github.com/nansi00/UniXNU-opd2515) | 本仓库：开源 iPadOS 27.0.1（`24A446`）Format-2 移植研究 | 已推 `main`，Stage 6b/7 CI 绿灯就绪 |
| [`nansi00/OPPO-Pad-Mini-macOS-Release`](https://github.com/nansi00/OPPO-Pad-Mini-macOS-Release) | Fork 自 `GuangYiDing/OPPO-Pad-Mini-macOS-Release`，日常主力 macOS 27.3 `v0.2.1` | 独立维护，256 GB 机型已扩容 96 GiB 持久盘 |

---

## 二、已完成的实机验证与最新代码状态

### 已在真机上跑通的里程碑（证据均在 `docs/evidence/`）
1. **BDS/GBL Fastboot 内存引导链**：`UniXNU.efi`（RAMDisk 优先版）+ `DarwinBoot.efi` + 208 MiB FAT32 载荷（`docs/evidence/bds-*.jpg`、`xnu-darwinboot-handoff-3squares.jpg`）。
2. **arm64e EL1 PAC & 6 GiB DRAM MMU**：6 GiB 窗口 `0x980000000..0xB00000000` 经核对避开全部 69 个 `reserved-memory`；通过 `use_contiguous_hint=0` 越过 `arm_vm_prot_finalize` 断言（`docs/evidence/xnu-ipados27-iofindbsdroot-stage5-pass.jpg`）。
3. **8 核 Oryon SMP**：合入 `UniXNU-sm8845-common` 的 `sm8845-mpidr-aff2.patch` 后达成 **`OPD2515 SMP: topo=8 real=8 online=8/8`**，全部 8 核定时器与 GICv3 SGI IPI 正常（`docs/evidence/xnu-ipados27-smp8-online-all8-cores.jpg`）。
4. **滚动帧缓冲控制台 + `IOMobileFramebufferLegacy`**：
   - `opd2515-framebuffer-console.patch` 实机输出完整 `-v` 滚动日志；
   - 移除 `offline-mobile-graphics-client=1` 后，成功跑过 **`IOMobileFramebufferLegacy::start()`** 并创建 `1680×2520` 默认 Surface：**`opd2515-fb: default surface ... status 0x0 valid 1 1680x2520 stride 6784 bytes 17096704`**（`docs/evidence/xnu-ipados27-iomfb-legacy-surface-pass.jpg`）。
5. **SM8845P UFS 4.0 HS-G5 只读全链路 + 36-bit HLOS DMA**：
   - 实机验证 `UIC_CMD_DME_HIBER_EXIT (0x18)` + `IS.UHXS (0x20)` 唤醒 HS-G5（`g=5/5`）；
   - `START STOP UNIT` 将 `SAMSUNG KLUEG4RHKF-F0H1` 从 `0x33` 唤醒至 `0x11`；
   - `CAP16` 读出 `last_lba=61853695 blk=4096`，`LBA 1` 读出 `EFI PART`，且在 `0x8c4969000`（36-bit HLOS 内存）完成 DMA `ocs=0x0, gfsr=0x0`（`docs/evidence/xnu-ipados27-ufs-gpt-readonly-pass.jpg`）。

### 已合入仓库且 CI 绿灯（待下一次实机挂载验证）
- **SM8845P 适配版 `drivers/ShengUfs/`**：
  - `RootLayout.h` 锁定独立分区名 `"unixnu_ipados"`（不碰 Android `userdata` 或 macOS `unixnu`）；
  - `SmmuTakeover.h` 直接复用固件的 `SMR[0]=0x80000060 -> cb0`（VA64 Stage-1 bypass，`CBA2R=1, SCTLR.M=0`），不重写 SMMU 寄存器以规避 `SBFES`；
  - `NativeUfs.cpp` 启动队列前自动发 `DME_HIBER_EXIT (0x18)`，默认显式 cache 维护。
- **XNU 启动钩子与设备树**：
  - `patches/xnu-12377/opd2515-source-storage.patch` 在 `bsd_init()` 的 `vfsinit()` 之后弱引用调用 `native_source_storage_start()`；
  - `dts/opd2515.dts` 已启用 `&ufs { status = "okay"; };`。
- **16 KiB 64-bit 用户态 VA / ASLR 对齐补丁**：
  - `patches/xnu-12377/opd2515-vm-align-16k-user-va.patch`（移植自 `yzddmr6/onepluspad-2pro-macos`），保持 4 KiB 硬件页表同时让 64 位用户态动态映射与 Mach-O/dyld 基址对齐 16 KiB。
- **VerifiedRoot 策略与 Data 种子**：
  - `scripts/policies/ipados-27.0.1-24A446/{OS,SystemOS}/` 已提交公开锚点与已签名策略头（私钥永不入仓）；
  - `.github/workflows/make-ipados-data-seed.yml` 可一键在 `macos-15` Runner 生成 22 GiB iPadOS APFS Data 种子（UUID `283E275C-7F70-4D41-BFE9-B54AF488EB9A` 已钉在 `configs/opd2515_ipados27_defconfig`）；
  - `.github/workflows/macos-build.yml` Run **`#50042518892`**（commit `abc3987`）已全绿通过，产出 `kernel.macho` + `root-policies.bin`。

---

## 三、关键踩坑记录（避免新环境重复踩雷）

1. **`use_contiguous_hint=0` 必选**：4 KiB 页表 + `native-4k-block-split.patch` 若不带此参数，会在 `arm_vm_init.c:1107` 触发 `ARM_PTE_HINT` 断言。
2. **SM8845P MPIDR Aff2 掩码**：大核 Cluster 1 的 MPIDR 为 `0x10000 / 0x10100`（Aff2=1），必须依赖 `UniXNU-sm8845-common` 的 `sm8845-mpidr-aff2.patch`。
3. **SMMU `SBFES` 陷阱**：把 `SMR[0]` 从 `cb0` 改绑到其他 context bank 而未全局 `TLBIALLNSNH` 会触发 `SBFES (0x20000)`；直接沿用固件 `cb0`（VA64 bypass）最安全。
4. **`offline-mobile-graphics-client=1` 在 iPadOS 27 上必崩**：`offline-component-load-probes.patch` 会对升级为 `IOUserClient2022` 的 `IOMobileFramebufferUserClient` 调用旧版 6 参数 `externalMethod` 触发 `wrong externalMethod for IOUserClient2022`。只需保留 `offline-mobile-graphics-load=1` + `offline-legacy-register=1`，切勿开启 `offline-mobile-graphics-client=1`。
5. **必须使用 RAMDisk 优先版 `UniXNU.efi`**：若磁盘 `p17 unixnu_esp` 已存在 `unixnu.toml`，联机 `fastboot boot` 测试时必须打包带 RAMDisk 优先补丁的 `UniXNU.efi`，否则会误读磁盘上的旧配置。
6. **Windows 下严禁使用 `adb exec-in` 写大块设备**：Windows `adb.exe exec-in` 在多 GB 管道写入时会静默丢尾或错位损坏块数据；写 `SHNGROOT` 必须使用 `adb forward tcp:...` + 4 MiB 对齐 TCP 接收端 + 多点 SHA-256 回读校验（或 Linux/macOS 环境）。
7. **208 MiB BDS Fastboot 会话复用**：每次 `fastboot boot` 208 MiB 镜像都应进入全新的 GBL/BDS Fastboot 会话，避免旧会话 USB 掉线触发 900E。

---

## 四、后续如何从新环境接续 iPadOS 27.0.1 移植

当前 256 GB 平板已将全部非 Android 空间交给 macOS 27.3（`p16 = 118.2 GiB`）。未来若在 512 GB 机型或重新划出 `>= 40 GiB` 分区 `unixnu_ipados` 时接续推进：

1. **拉取三仓库**：
   ```sh
   git clone https://github.com/UniXNU/UniXNU.git
   git clone https://github.com/nansi00/UniXNU-sm8845-common.git
   git clone https://github.com/nansi00/UniXNU-opd2515.git
   ```
2. **获取内核与 Data 种子**：
   - 下载最新绿灯 `OPD2515 macOS kernel build` 产物中的 `kernel.macho` 与 `root-policies.bin` 放入 `UniXNU-opd2515/out/`；
   - 运行或下载 `Build iPadOS 27 Data Seed (22 GiB)` 产物放入 `UniXNU-opd2515/out/scratch-data-ipados27-22g.img`；
   - 准备 `out/UniXNU-bds.efi`（RAMDisk 优先版）和 `out/DarwinBoot.efi`。
3. **打包并上机实测 Stage 6b/7 挂盘与 `launchd`**：
   ```sh
   UNIXNU_UNIQUE_CHIP_ID=<8位十六进制本机种子> bash tools/pack-ipados27-bootimg.sh
   fastboot boot out/boot-ipados27.img
   ```
   - 预期第一步：屏幕打印 `SourceStorage: UFS started through public IOStorageFamily interface`、`SourceStorage: Data disk started`，挂载 `OS` / `SystemOS` / `22 GiB Data` 并拉起 `launchd` + `SpringBoard`（GOP CPU 呈现）；
   - 如遇 UFS/VerifiedRoot 异常，默认已附带 `native-ufs-diagnostics=1` 打印完整寄存器与阶段快照；
   - 跑通 `launchd` 后，可参考刚开源的 [`GuangYiDing/OPPO-Pad-Mini-macOS-Release`](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release) 中的 `board/opd2515/package/` 逐步接入 Goodix GT9966 触控、DPU 直接扫频、Adreno 829 GPU 与 WCN7750 无线。
