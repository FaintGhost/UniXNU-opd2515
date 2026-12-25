# OPD2515 iPadOS 27 移植交接（2026-12-26）

## 目标与约束

- 目标设备：OPPO Pad mini `OPD2515` / `OP6548L1`，SM8845P “Alor”，12 GiB / 256 GiB。
- 目标系统：iPadOS 27.0.1 `24A446`，arm64e，XNU `12377.121.6`。
- 最终目标：可日常使用的完整移植，包括稳定 UI 合成、壁纸/负一屏、120 Hz 刷新、触控与 Home Gesture、GPU 加速、后台服务治理、电池和休眠。
- 只允许 `fastboot boot` 测试；禁止 `fastboot flash`、`erase`、`format`。
- 每次 RAM boot 前做两次身份检查：serial `0000000000000000`、state `fastboot`、product `canoe`。
- 禁止使用 stock ABL serial `66517258` 给 UniXNU 镜像。
- 保留现有 GPT、generation-1 Data、22 GiB Data seed、诊断区和已知可用镜像。
- `data-persist=2` 不变；默认 `board.toml` 启动参数不变。
- DPU 寄存器写必须由显式 boot argument 打开。
- GPU 只能走 SM8845 Adreno 829 Gen8 路径，不能复用 A740 寄存器定义，也不能只凭 bootarg 启用 `gpu-owned-coherent`。
- 专有 GPU 固件在本地 `inputs/gpu-firmware/`，不得进入 Git。
- 沟通语言：中文。硬件测试由用户执行。

## 工作树与关键提交

- 设备仓库：`refs/UniXNU-opd2515`
- 当前分支：`codex/opd2515-ls-refresh`
- 当前 HEAD：`9809f6a opd2515: port Stage 4.3 3D core bring-up`
- Core 仓库：`refs/UniXNU`，最新上游 `ccd2dc1b4e25d518e007812f39ce375164c8cebe`；CI 通过 `core_ref` 使用上游提交。
- 参考实现：`refs/OPPO-Pad-Mini-macOS-Release`
- 最新上游构建：CI run `51814826014`（core `ccd2dc1`，成功）；本机 Mac mini Stage 4.3 构建 kernel SHA-256 `8674fb9f5fd1a151b82ce8921e68c98077eda5f9d55913b85af8ad67e94b9e30`；详见 `docs/evidence/gpu-stage42-20261226.md`、`docs/evidence/gpu-stage43-20261226.md`。
- Mac mini 本地构建环境：`mac-mini`（Apple M4，macOS 27.3.1，Xcode 27.3），工作区 `~/unixnu`，脚本 `~/unixnu/build.sh`；已装 Homebrew `dtc llvm lld cmake ninja unifdef mtools ipsw python`。首次冷构建比 CI 慢（无缓存 + 完整 LTO），产物已通过 `check_kernel.py`。
- 最新上游兼容修复：移除与上游 `arm64-aff2-mpidr-and-16cpus.patch` 冲突的 SoC MPIDR 补丁；新增 `opd2515-armcpu-idle-hooks.patch`；为最新 GopFramebuffer/ArmCpu 弱符号补齐安全默认值；补齐最新 AppleKeyStoreState 诊断钩子。
- 显示内容采样器已编译进新内核：`opd-fb-content=1` 启用 64×64 稀疏采样与 `[fb content]` SHLOG 行，默认关闭。
- 最新镜像：
  - `out/boot-ipados27-latest-control.img`，SHA-256 `c0b4669d42fb13440aa7ee7d409798dba664e8a152726be4a7339392ceb78afa`
  - `out/boot-ipados27-latest-fbcontent.img`，SHA-256 `6fecdd1798fff187184ea1783d75d7493c81b2b94f023e77721971aba97118cd`（`opd-fb-content=1`）
- 新内核已确认包含 `_opd2515_dpu_probe_init`、`_native_legacy_content_observed`、`_opd_input_start`、`Opd2515Input`/Goodix、两个新 ArmCpu 空闲钩子和 `_native_aks_call_detail`；`.tools/desktop/check_kernel.py` 通过。
- GPU 测试镜像：`out/boot-ipados27-latest-gpubringup2.img`（Stage 4.2）；`out/boot-ipados27-latest-gpu43.img`、`-gpu43m5.img`、`-gpu43m6.img`（Stage 4.3 mode 4/5/6，同一 Mac 内核 + 注入固件）；原稳定基线镜像和 `out/kernel.macho` 保持不变。

## 已验证基线镜像

| 镜像 | 用途 | SHA-256 |
| --- | --- | --- |
| `out/boot-ipados27-nodpu-input-pacargs.img` | 稳定 GOP/PAC/input 基线，无 DPU 符号 | `fe88332741876442d167bc5716cf5dddbe76d16d2adfc0bb881d75eacbdc5763` |
| `out/boot-ipados27-dpu-link-control.img` | 仅链接 DPU，无运行参数 | `12bf4083f139a2ee29f9bf6d4692fd480b496c000e64bb24eadd08afd3f65638` |
| `out/boot-ipados27-dpu-survey-link.img` | `opd-dpu=1` 只读 survey | `a6a510cb958f58a18d309b4e321710e07e5d932dcd00313706cd34bbeb3e704e` |
| `out/boot-ipados27-dpu-120-link.img` | `opd-dpu=2 opd-dpu-fps=120` | `72f7fea09ff51b826897d6d096a4c01f3417b918f861363a5c9c75762744bbfc` |

构建与验证：

- 正确 no-DPU CI run：`51729224697`，kernel SHA-256 `8777faf4cfae64b32e481bb448d553a385b89743450a32df523277d1d8d37412`。
- DPU 链接 CI run：`51740752280`，kernel SHA-256 `56ca275259d3a4d105b70b0c8af3699a072146211f3f86456f775da3b54c0e38`。
- PAC ADT SHA-256：`76cfc008c0dbbf7b94ea6dfa93927229969bdaf5ab5ccf8ab7c3c72f0e1d0ae8`。
- 本地 WSL 验证：`.tools/desktop/check_kernel.py`（需要 WSL，Windows 缺 capstone）。

## 已实机确认

- BDS / DarwinBoot / arm64e EL1 PAC / 6 GiB DRAM MMU / 8 核 SMP 全部工作。
- GOP 60 Hz CPU 呈现工作；`IOMFBNumLayers` 发布 `MaxNumLayers=1`。
- 稳定基线已越过 `disk2s1 mounting`，解锁和上滑 Home 均成功。
- Goodix GT9966、按钮、PM8550 PON、HID 上报工作；Settings 及触摸交互已验证。
- 启动策略恢复 marker 后，`lite_jobs` 不再破坏电源键与触摸；启动策略实验仍只允许 RAM boot。
- LaunchServices 刷新已把 `IconState.plist` 和 `DesiredIconState.plist` 恢复为完整布局（8 项 Dock，页面 `[12,22,1]` 与 `[17,22]`）。
- PAC edge wrapper 已实机成功：`installed=1`、`install=3/220/256`、约 55–56 次 contacts、`from_edge=16`，从应用和 Settings 返回桌面均成功。
- PAC 运行期间 BackBoard PID 65、SpringBoard PID 30 稳定；display slow=0、fence/scanout wait=0、GPU hang/restart=0。
- DPU 链接控制、只读 survey、120 Hz RAM boot 都能进入系统并完成 Home Gesture。
- 新遥测 survey 实机确认 `[opd dpu] probe=107 hw=d0010000 mdp=d0010000 vig=fc800000:6720/fc800000:6720 intf1=179904 dsi=000001f5/00000005/14000000 smmu=4c017e80 pkt=0/0 err=0`。
- 新遥测 120 Hz 实机确认 `fps=120/120/120 fr=24+3986 pkt=9/0 err=0`（24 帧/200 ms = 120 Hz），但解锁/Home 正常时壁纸与负一屏问题仍在。
- 目前没有证据表明 DPU 链接或 120 Hz DSI 刷新是之前 `disk2s1 mounting` 停滞的原因；根因是 `Opd2515Input`/Goodix 对象被连带移除，已通过 `extern "C"` 修复。

## 当前主要问题

1. **壁纸与负一屏**
   - 锁屏及解锁后壁纸缺失；负一屏存在显示/合成异常。
   - 已确认 `swap rejected=0`、`prepare failures=0`、零 fence/scanout wait；问题更可能是 CoreAnimation/PosterBoard 合成或表面内容问题，不是简单 GOP 交换失败。
   - 正常复制路径目前没有记录帧内容；只有黑帧路径会调用 `native_legacy_frame_observed`。这导致无法直接判断壁纸是否已经在 IOSurface 中缺失。
   - 现有计数器只给出 `copy` 与 `blank` 数量。多次运行出现 `blank` 累计 4/8/10 次，且通常成对出现。

2. **GPU 加速**
   - SM8845 Adreno 829 Gen8（`qcom,adreno-gpu-gen8-9-0` @ `0x3d00000`、GMU `0x3d37000`、GPU SMMU `0x3da0000`）。
   - 固件已从设备 `/vendor/firmware/` 提取到本地 `inputs/gpu-firmware/`（gmu `13c46730...`、sqe `c5d6aa50...`、zap `faf5692a...`），不进入 Git/CI。
   - Stage 4.1/4.2 已实机验证（见 `docs/evidence/gpu-stage42-20261226.md`）。
   - Stage 4.3 mode 4/5/6 已实机全部通过：`core=16`、SQE `01310095`、ZAP `50000000`、fence 1/2、SPI 中断 `irq=1`、per-process SMMU 自检、`diffs=0`、`errors=0`，见 `docs/evidence/gpu-stage43-20261226.md`。
   - 下一步：Stage 4.4 持久 GPU service 与 iPadOS `IOAcceleratorES`/`NativeAdrenoMetal`/Turnip 接入；参考社区 Adreno830（Gen8 iPadOS 已跑通 Metal 桌面）与参考 macOS A829 后端。

3. **后台负载**
   - PAC 运行中 `locationd[360]` 180 秒消耗 `90.036 s` CPU，在 `274.535964 s` 触发 `burning CPU`。
   - 大量 `memorystatus_perform_idle_demotion()` 超时。
   - `lite_jobs` 已在代码中，但 `disabled.migrated` marker 使 24A446 没有采用嵌入策略；直接删 marker 的实验曾导致电源键和触摸同时失效，已回滚。
   - 后续需要更窄的策略，只针对确认高占用的 daemon，并保留已验证的 marker/launchd 行为。

4. **BackBoard abort**
   - 历史 run 在 `3520.426 s` 出现 BackBoard PID 65 `SIGABRT`，PID 577 启动，SpringBoard PID 581 启动。
   - 旧 `.ips` 不匹配当前时间；尚未拿到当前 abort 对应 `.ips`。
   - 现阶段不能把 Home Gesture 或过渡失败直接归因于它，但需要后续保留匹配 `.ips`。

5. **DPU 验证**
   - 只读 survey 与 120 Hz 切换均已实机验证，见上面 `[opd dpu]` 结果。
   - 120 Hz 仅验证了测量窗口内的 INTF1 帧计数；长期稳定性、持续 120 Hz 与彩绘/合成性能仍需继续观察。
   - 120 Hz 不解决壁纸和负一屏问题，当前问题归入显示内容/用户态合成路径。
   - 新增遥测包含：MDSS HW_REV、MDP_VER、INTF_SEL、CTL0 FLUSH、VIG0/1 地址与 stride、INTF1 frame count、DSI CTRL/STATUS/CMD_DMA、SMMU IDR0、requested/measured/current fps、frame delta、packets ok/failed、error stage。
   - `opd-dpu=2` 会在发完 9 包 DCS 后等待 30 ms + 200 ms 采样 INTF1 frame counter，用 `delta * 5` 估算 Hz。

## 下一步（按优先级）

1. **DPU 结果已确认，转向显示内容诊断**
   - survey 与 120 Hz 实测均已完成；保留 `boot-ipados27-nodpu-input-pacargs.img` 为稳定基线。
   - 下一步对 `NativeLegacyDisplay.cpp` 正常复制路径增加轻量 surface 内容采样，区分“IOSurface 本身就是透明/全黑”和“GOP 复制/扫描出丢失”。

2. **补齐显示内容诊断**
   - 在 `NativeLegacyDisplay.cpp` 的正常 CPU 复制路径增加轻量帧采样（或至少首 N 帧、锁屏/解锁时间窗口的 ring），记录 surface 尺寸、format、stride、采样颜色/Alpha、黑像素比例。
   - 检查 `native_legacy_frame_observed` 目前只覆盖黑帧的问题；避免全屏扫描带来额外延迟。
   - 目标是区分“IOSurface 本身就是透明/全黑”与“GOP 复制/扫描出丢失”。

3. **处理壁纸/负一屏**
   - 在诊断结果出来前，不要 speculative 修改 display fallback 或启用 GPU submission。
   - 若确认壁纸由独立 layer/PosterBoard 表面未合成，评估多 layer 支持或等待 GPU 合成路径。
   - 若确认 surface 内容缺失，检查 CoreAnimation/PosterBoard 渲染路径、`CA_DISABLE_ASYNCHRONOUS=1` 影响和各向同性。

4. **GPU Gen8 固件与 bring-up**
   - 通过只读 Android 分区或 OTA 提取 `gen80900_gmu.bin`、`gen80900_sqe.fw`、`gen80900_zap.mbn`，校验大小与 SHA-256。
   - 从参考仓库移植只读 GPU 资源探测：寄存器、时钟、电源域、SMMU stream/context bank、GMU HFI。
   - 先做只读 probe，再做受控 GPU smoke test；不要先接入 Metal 或 `gpu-owned-coherent`。
   - 对比 GOP 60 Hz、DPU 120 Hz、未来 GPU 合成三条路径的帧计数和性能。

5. **后台负载与 BackBoard**
   - 继续用可重复的 RAM boot 测 `disable-jobs=com.apple.locationd` 或更窄策略，但不要再次无条件移除迁移 marker。
   - 启动后保留当前 BackBoard abort 对应的 `.ips` 与 trace，再关联 Home Gesture 状态。

## 常用本地位置

- SHLOG 目录：`.tools/va47/shlog-*`（例如 `shlog-4a7f029e`、`shlog-554e43d2`、`shlog-4b74e650`）
- Trace 工具：`.tools/va47/trace_services.py`、`trace_focus.py`、`trace_timeline.py`
- 设备仓库诊断记录：`checks/goodix-apps-diagnosis-2745.md`
- 移植记录：`refs/UniXNU-opd2515/porting.toml`
- 参考 GPU/DPU 源码：`refs/OPPO-Pad-Mini-macOS-Release`（通过 `git show HEAD:<path>` 读取）
- 设备仓库构建：`.github/workflows/macos-build.yml`
- 打包脚本：`refs/UniXNU-opd2515/tools/pack-ipados27-bootimg.sh`

## 已知限制

- 目前未在 Windows 直接运行 macOS 内核构建；可用 Mac mini `~/unixnu/build.sh`（首次冷构建慢，后续增量）或 GitHub Actions。
- 未在 Windows 运行 `usb_console.py`（缺 `termios`）。
- 未验证 120 Hz 长稳；GPU 已到 Stage 4.3（3D Core/SQE/ZAP/fence/IRQ/per-process SMMU 一次性自检），未验证 Stage 4.4 持久 service、Metal/AGX 或 GPU-backed composition。
- 本地 Android 备份不含 Adreno Gen8 三份固件；在拿到并校验固件前不能宣称 GPU bring-up 完成。
