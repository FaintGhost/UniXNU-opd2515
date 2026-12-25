# 最新 UniXNU 上游适配与显示内容遥测构建（2026-12-25）

## 上游基线

- 目标 Core：`ccd2dc1b4e25d518e007812f39ce375164c8cebe`（`4a9aab7` 之后仅增加测试脚本调整，无驱动/ABI 变化）。
- CI 构建：run `51799220061`，`macos-26`，`link_dpu=true`，`build_payload=false`，成功。
- 构建内核 SHA-256：`adb103580efba7f180fa31af9fd9ff629b3c8dfaf41e2b5b3e9fcc2c3fad6f2c`。
- `.tools/desktop/check_kernel.py` 通过：`PASS boot order, bindfs file-ID resolution, cache rename path, process probes and CB79`。
- 已确认内核保留 `_opd_input_start`、`Opd2515Input`/Goodix、`_opd2515_dpu_probe_init`、`_native_legacy_content_observed`、`_arm64_platform_idle_enter_hook`、`_arm64_platform_idle_resume_hook`、`_native_aks_call_detail`。

## 上游兼容修复

- 删除 `board.toml` 中的 `soc:patches/xnu-12377/series`，不再应用与上游新增 `arm64-aff2-mpidr-and-16cpus.patch` 冲突的 `sm8845-mpidr-aff2.patch`。
- 设备 series 保留仍需要的两条 SoC 补丁：`sm8845-platform-sleep-hook.patch`、`sm8845-kernel-stack-shift.patch`，置于 device 补丁之前。
- 新增 `patches/xnu-12377/opd2515-armcpu-idle-hooks.patch`，在 `osfmk/arm64/cpu.c` 定义最新 `ArmCpu` 需要的 `arm64_platform_idle_enter_hook` 和 `arm64_platform_idle_resume_hook` 空指针。
- `scripts/build-opd2515-legacy-display-27.py` 为最新 `GopFramebuffer`（`c24022f`）和 `ArmCpu` 的弱引用后端钩子提供安全默认值（UBWC/DPU/背光/面板待机/平面属性等均返回未就绪或失败），保持现有 GOP 软件合成基线。
- `package/KeyStoreProbe.cpp` 补齐最新 `AppleKeyStoreState` 的 `native_aks_per_user_not_found`、`native_aks_soft_screen_lock`、`native_aks_call_detail`；iPadOS 默认关闭 per-user not-found 与软锁屏。

## 显示内容采样器（`opd-fb-content=1`）

- 新增 `package/Opd2515FrameContent.h`，16 槽环形缓冲，每槽 12 字段，记录时间、宽高、stride、format、64×64 稀疏采样数、非黑/不透明/透明/其他像素计数及最多 4 个主色。
- `package/LegacyDisplayProbe.cpp` 实现 `native_legacy_content_observed()`，由 `opd-fb-content=1` 显式启用；未启用时不采样。
- `package/BootLog.c` 增加 `[fb content]` SHLOG 行，输出最近 6 个采样槽。
- 构建脚本把采样调用注入最新 `NativeLegacyDisplay.cpp` 的三处非空复制路径和黑帧路径；复制前读取源表面内容，判断源 IOSurface 是否已是黑/透明。

## 镜像

- `out/kernel-latest-51799220061.macho`：上述构建内核，SHA-256 `adb103580efba7f180fa31af9fd9ff629b3c8dfaf41e2b5b3e9fcc2c3fad6f2c`。
- `out/boot-ipados27-latest-control.img`：最新上游基线镜像，SHA-256 `c0b4669d42fb13440aa7ee7d409798dba664e8a152726be4a7339392ceb78afa`。
- `out/boot-ipados27-latest-fbcontent.img`：额外追加 `opd-fb-content=1`，SHA-256 `6fecdd1798fff187184ea1783d75d7493c81b2b94f023e77721971aba97118cd`。
- 原稳定基线保留未动：`out/boot-ipados27.img` SHA-256 `ac25053c2facbc73b63adaf28e5df391ef36af39390210b94883fe1e95d57c25`，`out/kernel.macho` SHA-256 `8d4ca750dbbaece37e1f84b286d8c7c9fa8fba2ca953146859848cff039e07a0`。

## 待完成

- 硬件 RAM boot 最新控制镜像与 `opd-fb-content=1` 内容采样镜像，读取 `[fb content]` SHLOG 判定壁纸/负一屏异常发生在 IOSurface 内容阶段还是 GOP 复制/扫描阶段。
- 本次尚未实机测试；所有镜像仍只允许 `fastboot boot`，未刷写、擦除或格式化任何分区。
