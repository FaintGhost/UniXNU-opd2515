# OPD2515 512 GB, iPadOS 27.0.1 (24A446) initial exec

## Device observation

On this unit, GPT p16 `unixnu_ipados` spans 113782528..124333823 inclusive at 4096 bytes per sector. The 15,753,805,824-byte SHNGROOT v2 image includes OS, SystemOS, OS.vroot and SystemOS.vroot. Its on-device prefix readback matched SHA-256 `981110dacccc9ee7fc6778b2b13a83473856665770aea929edf933b499677694`. This layout is specific to this unit.

Boot image `24e56d7c88ff715793fb499df6ccdd1a29c8f1db67f6f87ca5ca9c584379a7fc` reached a fileset unmapped-call panic. The [photo crop](ipados27-exec-panic.png) and symbolized frames place the call in the sandbox extension during `mac_cred_label_update_execve`, below `exec_mach_imgact` and `bsdinit_task`. This establishes progress into the initial exec. Successful user-mode execution, separate volume mounts and Data persistence still need device evidence.

## Host diagnosis

CI run [51255822932](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51255822932) produced kernel SHA-256 `8d4ca750dbbaece37e1f84b286d8c7c9fa8fba2ca953146859848cff039e07a0`. The sandbox return address `0xfffffff00aa7bd74` follows a call via `0xfffffff00aa81214` through the authenticated slot `0xfffffff00848d6d0`. That slot pointed to `_unixnu_fileset_unmapped`.

The 24A446 kernelcache SHA-256 is `38e6d9fa5f789b8228f4617ef4c6d2a3fd8ab564abdc9b62920f1db53fc1780a`. The local XnuPrelink fixture `fixtures/fileset-24A446-symbols.json` records two identities for this cache.

| Original function | Native symbol | Evidence |
| --- | --- | --- |
| `0xfffffe000ad94128` | `_thread_tid` | Sandbox passes the current thread and formats the result with `%0llx` in a 17-byte buffer. APFS imports it between `thread_terminate` and `throttle_info_reset_window`. Both builds return zero for NULL and load a 64-bit field otherwise. The thread layouts differ. |
| `0xfffffe000ad94e9c` | `_thread_set_allocation_name` | IOGPUFamily imports the current-thread allocation name exchange. Both builds return the old value and update the name only when the new or previous value is NULL, matching `osfmk/kern/thread.c`. |

## Local test image

`out/boot-ipados27-thread-imports.img` SHA-256 `f44419f1558fd58f926bb6fce0764af8460f446218fd1731333454e746dabc3d` is a local repack of the above CI artifact. The prelink fixture is a local change in the sibling XnuPrelink checkout. A clean remote build needs that change as well.

The host checked all chained pointers and compared the final staged kernel byte for byte against the previous instrumented kernel. Only five `_thread_tid` imports and one `_thread_set_allocation_name` import changed. All pointer authentication metadata and chain steps match. The 19 remaining stubbed slots fall within the 24A446 per-component stub allowances. The full prelink regression gate was not run. The FAT readback matched all seven files, and only `random-seed` changed in the ADT. XnuPrelink passed 67 tests.

The [device photo](ipados27-initproc-11.png) from this image shows `initproc failed to start -- exit reason namespace 2 subcode 0xb description: none`. The previous sandbox call completed. The frames include `handle_user_abort+0x2b8`, `exception_triage_thread+0x334`, `postsig_locked+0x398` and `exit_with_reason+0x1b0`. PID 1 took a user-mode memory fault and exited on SIGSEGV. This confirms initial user execution. It does not establish that launchd reached main, that all volumes mounted or that Data persists.

The panic renderer applies a kernel prefix even to the last exception frame. Its low 39 bits give a candidate PC of `0x1816bf140`. A slide of `0x12a4000` would put this at `0x18041b140` in the 24A446 SystemOS shared cache, where the instruction is `ldr x8, [x19]`. The slide is hypothetical pending further evidence.

## EL0 diagnostics

The candidate `out/boot-ipados27-el0.img` (SHA-256 `c23e259bbace63863d7604151617e9919b80b065fe2f84de9e68cd86ce5dff02`) uses the same six imports. With `UNIXNU_PANIC_EL0=1` the diagnostic renderer uses the space of the early stage bars to display saved user registers via XNU's `get_user_regs`. The host verified the two panic branches, renderer bounds, POST integrity field, all remaining kernel bytes and seven FAT files. GBL reported `Booting OKAY`. The [screen](ipados27-el0-screen.png) shows the same PID 1 SIGSEGV and the new saved-register fields.

### Address reconstruction

The source JPEG was 210 × 373. Fitting the actual Mu-Silicium glyphs to the rotated photo gives the following likely values. The LR column only uses the low address bits. A fresh device run is needed to test the diagnosis.

| Field | Reconstructed value |
| --- | --- |
| PC | `0x182f3f140` |
| LR, low address | `0x182f3f474` |
| FAR, x0 and x19 | `0x4c1e99dd070` |
| ESR | `0x92000004` |
| x20 | `0x1e99dd0a8` |

- The UUIDs of subcaches `.01` and `.25.dylddata` match the 24A446 SystemOS cache. A slide of `0x2b24000` explains both PC and LR. The previous photograph came from a different boot.
- In `libobjc.A.dylib`, `0x18041b140` loads `[x19]` after copying x0 to x19. The call returning to `0x18041b474` branches to `0x18041b110`. The caller masks the class pointer with `0x7fffffffff8` at `0x18041b464`.
- Subtracting 16 and the slide from x20 gives class address `0x1e6eb9098`. The v5 chain in `.25.dylddata` reaches its authenticated isa slot on page 209 at offset `0x1098`. Its target `0x1e6eb9070` plus slide is `0x1e99dd070`. This matches the low 38 bits of the fault address. The difference `0x4c000000000` lies entirely in bits 38 through 42 retained by the Objective-C mask.
- The deployed kernel returns 38 from both `pmap_user_va_bits` and `pmap_kernel_va_bits`. The evidence supports a mismatch between the user address range and the arm64e Objective-C ABI. The [houji device record](https://github.com/hannana-26/UniXNU-houji-ios27/blob/7f433e5a8970d2574690cf55258914679d0a9b35/docs/handoff-2026-11-20.md) reports a similar fault.

### Test configuration

[Device branch commit 4752195](https://github.com/FaintGhost/UniXNU-opd2515/commit/47521950e57e9fe4d363a0486be9412cb5d2d35e) carries the 47-bit TTBR0 user table changes from [sheng](https://github.com/UniXNU/UniXNU-sheng/blob/57c106525f340cb869d4f6f98501bc7a1fcbc054/patches/xnu-12377/zzzz-sheng-ipados27-bringup.patch). It preserves the bootstrap geometry, 38-bit kernel range, ASID width and pointer authentication. CI installs the two reviewed imports before prelink. No OS or Data image change is required.

[Run 51294210705](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51294210705) built kernel SHA-256 `c2b66cb8274f38dac4d66f2dcf3df0b8b93f681459f245e9d8333a6455c16e78`. Host checks confirmed 47/38 user/kernel VA bits, six authenticated thread imports, the AMFI stack-shift slot, unchanged root policies, two missing references and 19 stubbed slots within the 24A446 limits. The generic sheng branch list requires `IOHIDDevice::handleOpen`, which is absent from both OPD2515 builds with native HID input disabled. The device-specific check required all 213 absolute adapter targets from the previous hardware run and checked each branch instruction. The complete sheng gate did not pass unchanged.

After readback of all seven FAT files and verification of the EL0 probe and POST field, `fastboot boot out/boot-ipados27-va47.img` returned `Booting OKAY` on GBL `canoe`. Boot image SHA-256 `e84d0a317c26bfed4f80ee2fad6be9969311d2f453b86397697112868d9fa9e7`. The [device screen](ipados27-va47-abort.png) confirms that launchd advanced past the previous Objective-C fault.

### PID 1 abort during boot tasks

The `/private/var` mount reports no Data Protection. The console shows `DONE MKB_INIT`, `com.apple.xpc.launchd` doing the `usermanagerd` boot task, `usermanagerd[13]`, `IN UMD_INIT` and `STARTING EARLYBOOT SETUP`. There are also two `disk2: device is not ready` reports. The screen does not identify that disk's role or establish Data persistence. The embedded launchd boot plist lists `/usr/libexec/usermanagerd --init` with `AllowCrash` set to true. The visible ordering alone cannot establish which task failed.

PID 1 exited with signal 6 (namespace 2, subcode 0x6). The new kernel resolves the visible return addresses to `_panic_with_options+0x48`, `_proc_prepareexit.cold.1+0x80`, `_proc_prepareexit+0xa1c`, `_exit_with_reason+0x1b0`, `_postsig_locked+0x398`, `_bsd_ast+0x308`, `_ast_taken_user+0xf4`, `user_take_ast+0xc` and `_fleh_synchronous+0x18`.

The saved PC `0x239f011fc` and LR `0x18251945c` fit a shared cache slide of `0x1fd8000`. At `0x237f291f4` the 24A446 libsystem_kernel code loads syscall 328 (`__pthread_kill`) into x16 and executes `svc #0x80`. The PC points immediately after that instruction. In libsystem_pthread the call returning to `0x18054145c` passes x20 and x19. The screen shows x20 `0xa03`, x19 `6`, x0 `0`, ESR `0x56000080` and FAR `0`. The reason for calling it is still unknown.

### Follow-up RAM diagnostic

GBL accepted `boot-ipados27-va47-bt.img` (SHA-256 `69159a5799444633d42ab32c7af0ad6983dff581836ca87623a82606f3b63191`). It uses the same kernel build, adds `launchd_log_serial=1 keybag_initlog=1`, and reserves the upper half of the screen for console text. In place of the kernel frames, the optional probe attempts to display the main image address and up to 20 resident user frames at syscall 328. It stops on a failed user translation, bad alignment, non-increasing frame pointer or copy failure. The [screen](ipados27-va47-bt.png) shows `DONE EARLYBOOT SETUP`, `DONE UMD_INIT`, and later tasks through `auearlyboot[17]`. APFS also reported `disk2s1 cluster_push()` failures with errno 16 on inodes 266–268.

The return address `0x101158d90` minus the launchd base `0x101134000` gives offset `0x24d90`, immediately after the call to `_os_lockdown_mode_enabled`. The PC and LR give a shared cache slide of `0x6f0000`. The libsystem_darwin frames at unslid `0x237f14d20`, `0x237f192c0` and `0x237f1af10` trace the one-time lookup of `security.mac.lockdown_mode_state_public` through its failure path to the abort. The previous native kernel registered only the private name. The original fileset also contains the public name as a string, which does not establish registration.

### Public state lookup and Data diagnostic

[Run 51302145162](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51302145162) produced `a5f87f3cdb2d043be8fba5d748d1829c7ffb197c50f963832f660ed17021a795`. Host checks verified both startup registrations, their names, read-only integer flags, common handler and backing state. User/kernel VA widths remain 47/38. All 213 board adapter targets, six thread imports and seven FAT files passed verification.

GBL `canoe` accepted `boot-ipados27-va47-lockdown.img` with SHA-256 `64984967a1646747dc612350da684a4e288d470ab35215b95998f3d024255bb3`. The boot menu matches the previous diagnostic image byte for byte. It retains `data-persist=2` without a reset request. The new panic screen samples `native_data_persist_state` and `native_data_persist_header`. With the 22 GiB seed and default 1 GiB reserve, the calculated Data window is LBA 118304335 through 124071679 inclusive. Large seeds cannot accept writes without a direct store. State 7 and header 1 would indicate an unrecognized header kept intact. Distinguishing blank media from other contents needs separate evidence. The [video frame](ipados27-launchd-services.png) shows launchd managing user services including cfprefsd and ReportCrash. The previously observed SIGABRT did not recur in this clip. The user reports recurring console output. Repeated disk2 errors and APFS write failures remain visible, with no confirmed SpringBoard surface.

### First Data initialization attempt on the 512 GB unit

A read-only Android check verified the GPT pair, p16 name, device mapping and SHNGROOT manifest. The 22 GiB packed seed has identity `8060a78838ae73289bdcdc5d9673d5a3a33776922bb567f2e3de4afc635679d8`. Its expected overlay header and 176 bitmap blocks were all zero. A device-side comparison against `/dev/zero` also matched the entire 5,767,345-block window. The selected RamBlock implementation needs a direct store for this seed size and refuses writes when it is absent.

With explicit authorization for a single initialization, a temporary copy of the verified boot image added `data-reset=1`. The FAT contents were compared before boot. Only the arguments changed. GBL accepted this copy once (SHA-256 `e2f6325fbc4270bf349fa9c211a76c6fb95a07e06eafef3274b1a00adc6bdab6`), and it was removed. All later boots use the normal image without the reset flag. The next [disk2 photo](ipados27-disk2-flush.png) shows APFS transaction flush statistics for xid 25. Neither frame shows the earlier cluster_push failures. This observation does not prove that the overlay survives a restart.

The [second photo](ipados27-springboard-spawn.png) shows `user/501/com.apple.SpringBoard` entering `WILL_SPAWN`, `spawn scheduled`, `spawning` and `launching: system support`. The console clock is still within 20:16:27 across both photographs. They do not show a SpringBoard PID, exit, repeated restart or a displayed frame.

### First Data readback and user service exits

The [running state](ipados27-springboard-239.png) at 20:20:06 shows launchd starting SpringBoard PID 239. The [later frame](ipados27-springboard-teardown.png) shows the PID domain shutting down at 20:20:27. The intervening photo contains other service activity. These samples show no recurrence of the earlier disk2s1 errors.

After Normal Boot, read-only Android inspection confirmed both GPT hashes, p16 bounds, the SHNGROOT manifest, and a matching SHNGDATA v1 header with valid CRC and generation 1. Header and bitmap SHA-256 was `50c102424f22352893b530401ca6598d94ec7773078bbd98cb5a404f53ed185c`. The 60,912 present pages formed 21 runs. Host and device digests matched for each run. The descriptor ring held 68 checksummed matching NXSBs, reaching transaction 192 from the seed's 5. A temporary sparse reconstruction with the original seed and those pages yielded a readable Data volume with 1,015 entries using the Aston APFS reader at `b8832d72e731349c948e82f68c8fbdfc9501ae1d`. No conventional crash reports were found. A later normal boot and page comparison are needed to confirm reuse.

The Persist and Special tracev3 files contained 219 and 13 LZBITMAP 0x0c chunksets. [Paired launchd service and exit strings](ipados27-first-data-services.txt) give the chunkset index, service, PID and exit record. The first SpringBoard process exited with status 255. The next 34 SpringBoard exits and all 14 backboardd exits in the matched records report SIGKILL with the service's own PID as sender. PID 239 ran for 22,668 ms before that signal. PID 261 then reached running. The sender field alone cannot establish why the kernel delivered SIGKILL. The observed loop spans multiple user services. No displayed frame was confirmed.

### GOP presentation test and diagnostic handoff

The board patch `opd2515-framebuffer-console.patch` forces `switch_to_video_console()` and `initialize_screen(NULL, kPETextScreen)` after XNU acquires the screen. The GOP driver has no hardware vblank signal and its display tick is off without a `vsync` argument. The separate `boot-ipados27-gop60.img` retains screen acquisition and omits those two diagnostic calls from the staged copy. The args drop `-v`, `launchd_log_serial=1` and `keybag_initlog=1`, add `vsync=60` and retain `data-persist=2` without a reset. A separate FAT comparison against the normal verbose image found only the two expected instruction changes and the regenerated POST field in the kernel. Boot image SHA-256 `0b318748cb650301917a2c35c810eeecf8b6c822b053cc270e68077c7f2d21c3`. The diagnostic copy `boot-ipados27-gop60-log.img` adds only `log=1 boot-ui-trace=1` to that menu. SHA-256 `cf4ae68b63f56132d2bcd2526c6b1c901910994675abdf09701e19e4d70c6947`. Read-only checks found all zeros in the reserved 32 MiB log at LBA 124325632 through 124333823 and the adjacent 256 MiB export area before the test. Only diagnostic logging and process sampling were requested. The export option remains off. The 1 GiB reserve and Data seed are unchanged.

On 2026-12-23 at 20:47 local host time, GBL `canoe` accepted this diagnostic copy via `fastboot boot`. Both sending and booting returned OKAY. The [handoff photo](ipados27-gop60-handoff.png) shows DarwinBoot reporting a 1680×2520 display with 6,720 bytes per row and the green square at bottom right. In this loader, DarwinBoot.c calls DarwinEnter after successful ExitBootServices and Entry.S draws this marker before the kernel branch. The retained menu countdown is no longer active. With the text console disabled, the photo cannot identify the last XNU checkpoint.

The operator subsequently observed the Apple logo, followed by the lock screen for about two seconds, then a black display. This is the first operator report of iPadOS presenting a graphical frame on this unit. Neither sustained presentation nor working touch input is confirmed. The handoff photo predates the lock screen.

The first GOP diagnostic menu enabled the process worker but omitted three row switches in `BootLog.c`. Its message stream is independent of the slot filter. The prepared host copy `boot-ipados27-gop60-groups.img` adds only `log-sys=1 log-display=1 log-gpu=1` to retain stacks and Data counters, swap statistics, and memory and framebuffer client rows. Its SHA-256 is `8b633f791fc90f4ced07e4c218f60f1ffa07f410b78e2b3681d1f5aafcd2097d`. No reset or diagnostic export was added.

### GOP60 normal boot readback

Android readback confirmed the original GPT pair and SHNGROOT manifest hashes. SHNGDATA remained generation 1 with the same seed, 225,250 present pages, and a header plus bitmap SHA-256 of `754db7bb65016e8892e2a1f5c1e3ec00268645d435545869a14818a0d06e0b2d`. Device and host hashes matched for all 65 extents. Of the first 60,912 pages, 57,767 matched byte for byte, 3,145 were updated and none lost their presence bit. The new 164,338 pages, continued APFS transaction sequence (192 to 1585), both original trace files and a readable Data tree with 14,356 entries confirm reuse without reset. No SpringBoard or backboardd report was found among 17 candidate report paths.

The SHLOG001 v5 log recorded 242 slots over 482 seconds with zero writer errors. Only round summaries survived the slot filter. The kernel message ring covers timestamps 238.005 through 530.296 with no `cluster_push`, `device is not ready` or `panic(` string. The two messages below were consecutive.

```text
[  239.244135]: sheng-fb: frame 1 kind 1: 0 lit pixels in (0,0)-(0,0)
[  239.267627]: request_power_change fId 17 second_external 0 powerstate 0 fdisplaytype 0
```

The only direct call to `native_legacy_frame_observed` in this kernel is the validated blank-fill path of NativeLegacyDisplay. That path clears GOP to black before reporting kind 1. Its frame counter cannot count all the normal swaps. A power request followed 23.492 ms later. XNU continued executing for over 290 seconds after this blank. At 344.588 it logged `System sleep prevented by kPMConfigPreventSystemSleep`. This is evidence of display blanking without system sleep.

Early unified log records include three SpringBoard and two backboardd SIGKILL exits. SpringBoard 250 and backboardd 261 then reached running. A subsystem reported screenOn yes at 138.834 seconds. Decoded 0x6001/0x6004 records end at 139.908 seconds, leaving a gap before the retained kernel messages. There is no direct evidence identifying the initiator or timing the operator's two-second lock screen against the blank. The board lacks a verified physical wake input.

### GOP60 grouped logging test

At 21:11:52 local host time on 2026-12-23, GBL `canoe` accepted `boot-ipados27-gop60-groups.img` via `fastboot boot`. The host verified the pinned image hash, original 22 GiB seed hash, persistent Data mode without reset, 60 Hz, process sampling and all three log groups before handoff. Sending and booting both returned OKAY. The [recorded lock screen](ipados27-gop60-lockscreen.png) is visible at the start of a 285-frame 30 fps clip. The three crops show frames 30, 134 and 162. The operator placed the Apple logo in the 21:13 Beijing minute before recording. No absolute capture time is embedded. The clock disappears by 4.467 seconds while the swipe prompt and home indicator persist until 5.400 seconds. The iPadOS clock is unsynchronized. The clip cannot supply a precise correspondence to kernel time.

Android readback found 114 slots over 226 s with zero writer errors. The Data driver reported `st=2 hdr=0 er=0`, generation 1 persisted, 291,495 pages were present, and APFS reached xid 1823. The retained kernel stream contained no panic, disk-not-ready, cluster_push or jetsam kill string. The display power request at 150.631608 s used state 1. The next 13 completed 16,934,400-byte copies took 583,165 to 624,118 microseconds each (median 610,773). Blank requests W14 and W15 were submitted at 163.968 and 165.198 s and completed after 1,204 and 1,227 ms. A second black fill at 166.430871 s was followed by powerstate 0 at 166.432714 s. All 15 swaps retired. No further swaps appeared through counter time 286.153 s. The 60 Hz timer initialized, with zero arms and notifications. NativeLegacyDisplay only arms this timer when a client is present.

SpringBoard PID 222 appeared in all 86 stack samples from slots 28 through 113. Backboardd PID 65 appeared in all 93 from slots 21 through 113. Both have changing thread samples after the blank. Slots 53 and 54 show 533 MiB free. These observations support display blanking with live services. The later xid 2046 snapshot identifies the trigger below.

### Framebuffer mapping experiment

The phase 4 GOP driver maps its firmware DRAM range with kIOMapInhibitCache and this kernel's video console uses VM_WIMG_IO. The test copy changes both mappings to write combining, matching their memory attributes. No MMIO mappings, power requests or blank fills were changed. The host compared the staged kernel with the grouped logging build and found only two instruction changes and the new POST field. The menu and seed are identical. Boot image `boot-ipados27-gop60-wc.img` SHA-256 `a5f5fd01423c2817624be7f97d9761bae5ae2bc5f9e19b748d379ef0b30980c5`.

GBL `canoe` accepted the test image via `fastboot boot` at 21:32:40 Beijing time on 2026-12-23. The host checked the sole GBL device, image digest, default XNU menu, embedded 22 GiB seed and grouped logging arguments. Data persistence remains enabled without reset. The [video contact sheet](ipados27-gop60-wc.png) shows the Apple logo at frame 5, a faint lock screen by frame 235 and the clock and home indicator disappearing together between frames 405 and 406. At 30 fps this gives 5.700 s of visible lock screen and 13.367 s from the logo to black. The 714-frame clip ends dark. There is no visible unlock after the finger moves across the lower display.

Readback verified 121 SHLOG slots over 240 s, zero writer errors and a generation 1 Data volume with 295,625 present pages at xid 2046. All 50 extents matched independent device hashes. SpringBoard 222 and backboardd 266 appear continuously from slots 28 and 31 respectively through slot 120. Their sampled stacks continue to change after the blank. The last counter time was 314.746 s. The retained log has no panic, and the Data status reports zero errors.

All 236 swaps retired, comprising 232 copies and four blank fills. Two fills at 173.524 and 173.529 s during the logo transition were followed by more copies. The final two at 179.372 and 179.376 s were followed by powerstate 0 and no further swaps. Copy 1 at 166.013 s to final blank spans 13.359 s, matching the relative video interval within one frame. The video has no absolute timestamp. The driver logs individual timings for the first 32 copies only. They took 936 to 1,367 us for 16,934,400 bytes, median 1,321.5 us against the previous 610,773 us for 13 copies. This measures memory transfer. The timer still recorded zero vsync notifications.

### Lock screen idle timeout confirmed on both boots

The xid 2046 snapshot retained unified logs for both boots. Matching service IDs and screen-off times link each trace to its kernel log. Each trace contains a six-second ITIdleTimeout, SBBacklightIdleTimer idleTimerDidExpire and a sensor mode assertion with displayState off and source "idle timer". Times below are seconds in each boot's own timebase.

| Boot | Last timer refresh | Expiry | Idle display-off assertion | Screen monitor off | Kernel powerstate 0 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Grouped | 157.144627 | 163.145052 | 163.146845 | 166.429421 | 166.432714 |
| Write combined | 173.064535 | 179.064970 | 179.066898 | 179.373916 | 179.376477 |

The delay from expiry to the power request fell from 3.288 s to 0.312 s. The idle timeout persisted. No timer refresh followed the attempted gesture before expiry. No wake test has passed.

### Input interface check

The Sheng [24A446 IOHIDDevice fixture](https://github.com/UniXNU/UniXNU-sheng/blob/57c106525f340cb869d4f6f98501bc7a1fcbc054/scripts/hid-device-24A446.json) matches the original kernelcache digest. All 207 original method targets and authentication metadata matched. In the prelinked kernel, 57 targets retain the original implementation plus slide and 150 point to named kernel methods. All 207 retain their expected authentication metadata. Native HID is disabled in the tested board config. This checks the interface only. OPD2515 PMIC button input, Goodix contact reports and wake remain untested.

### Physical input, host and build checks

Android identifies the PON power and volume-up inputs separately from GPIO volume-down. The touch device is a GT9966 attached to SPI4 at 0x00a90000 with IRQ GPIO55. The reported Android coordinate ranges are 0..26879 and 0..40319 with ten slots. The board driver translates up to five tracked contacts to 0..32767 per axis in a ten-slot report.

[Build 51348794481](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51348794481) at `b2ce5f7` produced kernel SHA-256 `86901511421acb355cd380829c98445e2ed8ff1d59fc47c6dd5bd90e4bfeb41c`. The full 24A446 prelink policy, 207 authenticated HID slots, 264 adapter branches, six thread imports, both Lockdown Mode OIDs and 47/38-bit geometry passed. Disassembly confirmed the input entry from the phase 4 display probe, a single screen acquisition with no forced video console and matching write-combining mappings. Two unresolved references and 19 stubs remain.

The packaged `boot-ipados27-gop60-buttons.img` has SHA-256 `926c4c5dbab1c8ad680d93b62b57137c1252f1cbaf4185c3ac1f0ee89503e4f5`. Comparing its FAT contents against the hardware-tested WC image confirmed the same EFI, trust cache, vroot and packed 22 GiB seed. The only menu additions are `opd-buttons=1 log-input=1`. The image omits the touch worker. No reset or export is requested.

Goodix processing and SPI4 board setup use the [Pad Mini macOS code](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release/tree/2cae5f8ce1618bdc926a9f8b203f816f00e581e6/board/opd2515/package) with its license preserved. The touch report follows [ShengHidInput](https://github.com/UniXNU/ShengHidInput/tree/114061452959a547aaa08f9ca5aa54033394ca2f). The reference passed 18 protocol and 16 evaluation suites. Board host tests passed under GCC with ASan/UBSan and Clang 18. They check the report size, debounce, matrix warm-up, frame rejection, counter wrap, contact tracking, range, cancellation and release. QcomGeniSpi is pinned to `eac47baefe6a5d2368a70351e6ad1b6361bedbe2`. The board waits for the first retired frame and gates touch power, DMA and frame acknowledgement on the expected hardware layout. [Build 51356541338](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51356541338) at `b8181ffe7eaf79b08d48ac3b7489a58c19e31801` produced kernel SHA-256 `f9b3d58527b103296fb8728e5f6ed6160085045787409e72846480155ebca006`. The complete archive matched the published digest after a range retry. The same prelink, address-space, handoff, write-combining, HID and POST checks passed. The checker detected the GT9966 descriptor, transfer routine, argument and telemetry, and rejected the button-only kernel in touch mode.

The resulting `boot-ipados27-gop60-goodix.img` has SHA-256 `df9074a08ac1b90bbb9ab3b39356d8fd1bf6263ff29ce9e35db71de7efb88d49`. Only `opd-touch=1` was added to the button menu. Independent comparison verified both boot IDs, EFI, seed, trust cache and vroot. The pretest Android readback retained generation 1, 295625 present pages and highest valid APFS xid 2046. At packaging time the drivers had only been tested on the host.

### Physical wake, button image

GBL accepted the button-only image at 22:48:27 Beijing time on 2026-12-23. The operator confirmed repeated successful lock-screen wake with the power button. The screen did not respond to swipes. This image contains no Goodix driver. The reported battery indicator was wrong.

Android readback of SHLOG `0x4b74e650` covered 95 slots over 188 writer seconds with zero writer errors. The PMK8550 observer used APID 578. At slot 94, stage 3 reported 14,457 successful reads and 24 accepted reports from 24 key state transitions, zero read errors, zero failed reports and driver load result zero. Masks 1, 2 and 3 were observed. This tests both key bits but does not verify the volume UI. Five recorded power-down edges while the display was off were followed by a power-on request and renewed swaps.

| Key down, XNU seconds | Request for power state 1, ms after key down | First subsequent retained swap | Submission, ms after key down |
| --- | --- | --- | --- |
| 178.091971 | 25.984 | W218 | 147 |
| 180.610193 | 7.992 | W234 | 124 |
| 182.455669 | 8.498 | W250 | 123 |
| 211.940667 | 9.785 | W402 | 116 |
| 238.452406 | 11.512 | W419 | 154 |

The swap timestamp measures submission. The matching SpringBoard trace recorded idle timer refreshes at 178.144, 180.638, 182.486, 211.966 and 238.489 s, followed by screen-on events at 178.260, 180.753, 182.600, 212.077 and 238.632 s. All 44 Data extent hashes passed. No first-boot page lost its mapping. The GPT and root manifest matched, Data remained generation 1 with 298084 present pages, and the highest valid APFS xid increased from 2046 to 2238.

### Battery observation

After the return to Android, BatteryService reported 99% on USB at 4416 mV and 32.3 °C. A subsequent power-supply snapshot reported Full, 100%, 4473000 µV and 33.2 °C. These readings are from Android after reboot. The device exposes the SOCCP channel `PMIC_RTR_SOCCP_APPS` under `a3380000.remoteproc-soccp`. The reference board queries BATTMGR owner 0x800a on this channel. The input kernels contain generic IOPMPowerSource support but no board GLINK client. The stock device tree confirms SOCCP remote PID 19 and IPCC client 13. The standalone BATTMGR poll test validated 24-byte GET requests and reply matching with synthetic data, including 100 hundredths equaling 1%. Neither input image includes this poller. Voltage, percent and charge state require live measurements before the iPadOS indicator can be trusted.

### Goodix first boot and Darwin 26 process attributes

GBL accepted `boot-ipados27-gop60-goodix.img` at 23:00:36 Beijing time. The close-up shows the DarwinBoot handoff message. The static menu persisted for more than five minutes. SHLOG `0x5651ac0b` proves XNU continued running with 212 slots, 422 writer seconds and zero writer errors. Button polling reached 32456 successful samples. No display swap was recorded. The digitizer worker remained in stage 1 until its 300 second wait timed out at stage -10. It did not reach the rail, SPI or matrix code. HID device registration precedes that wait.

Read-only Android verification found matching GPT, root manifest and generation 1 Data, 301599 present pages, highest valid APFS xid 2313 and 44 verified extents. SpringBoard and backboardd each had three early SIGKILL records. The final SpringBoard PID 221 appeared in slots 28–211 and backboardd PID 339 in slots 36–211. The latter showed the same wait with peer 104 in its last 161 samples. The launchd trace associates PID 104 with cfprefsd. The retained kernel stream logged 230 logd workloop limit violations and repeated restarts. Prior boots also had workloop violations. A particular SIGKILL cannot be attributed to this cause from the signal alone.

The matching 24A446 libsystem_kernel at 0x237f2af48 supplies an attribute size of 0x100 and uses extension pointers starting at 0xc8. Setters store pairs at 0xb4 and 0xbc (0x237f28f10 and 0x237f28ed0). The prior XNU _posix_spawn copied 0xc0 bytes into sp+0x120, then loaded limits from sp+0x1d4 and sp+0x1d8. This misreads crash count and throttle timeout as the workloop soft and hard limits.

The board patch adapts the Darwin 26 conversion from UniXNU-sheng 57c1065. For size 0x100 it reads the 0xc8-byte fixed prefix and copies the fields into the existing XNU structure. Other sizes retain the native path. A test compiled the patched conversion with the pinned XNU structure under Clang and GCC with ASan/UBSan. It checked failed copyin, preserved limits, zero limits and extension isolation. The kernel check rejected the previous build, which has only the native header copy.

[Build 51365520242](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51365520242) at `5e914e4feff36bc51063069e8839816c03921a2e` produced kernel SHA-256 `b9318b32886f8d28f7271a926ca0403b5af3b3d6df656e5a95a340ba63f633b3`. Compiled code includes the 0x100 size comparison, both 0xc0 and 0xc8 copyin lengths and the call to proc_set_kqworkloop_limits. The full prelink, HID, WC, POST and boot payload checks passed. The packaged `boot-ipados27-gop60-goodix-spawn.img` SHA-256 is `dfee06bca725b8af892c693495b3f16539777a9027f30a3c9428b9c52a5bc438`. Its menu matches the first Goodix image byte for byte. The corrected kernel was booted from GBL at 23:38:36 Beijing time.

### First GT9966 hardware setup on the 512 GB unit

The operator reported a working lock screen and power-button wake but no touch response. SHLOG `0x86c75bb9` contains 89 slots over 176 writer seconds with no writer errors. The highest retained swap was W1257. SpringBoard PID 30 and backboardd PID 65 were each sampled in 68 slots. The retained messages contain zero workloop violations. The preceding failed presentation recorded 230 violations in 230 different logd PIDs at the second workloop. The retention intervals differ. The comparison supports the spawn fix but does not establish a single cause for the earlier failure.

At 163.677421 XNU seconds AppleUserHIDEventDriver reported GT9966 with usage page 13 and usage 4. VDDI, AVDD and S4 clock votes succeeded at 190.793–190.809. A contiguous 32768-byte DMA buffer was allocated at 190.819. The next expected SMMU stream readback and GENI loopback lines were absent. Stage -2 persisted with zero frames and zero touch reports. The HID button row counted 24 successful reports and no errors. After including concatenated kernel lines, eight display-on requests have subsequent swaps, including the first W1 at 190.381 s. Five power presses followed by display-on requests within the trace window correspond to SpringBoard idle refreshes at 211.146, 218.812, 254.574, 261.131 and 262.467 s.

Data resumed at generation 1 with 303651 present pages and highest valid APFS xid 2444. Android readback verified all 42 extents. No original page mapping was lost.

The board's prior [SMMU probe](xnu-ipados27-ufs-smmu-probe-live.jpg) shows 128 stream groups and 80 banks. Both the same-device macOS driver and the UFS planner check SCTLR.M on unused banks. The previous touch guard also rejected residual control bits with M clear. The old boot did not record the actual CB79 registers. Build revision `f7f0c32` logs geometry and register state and allows initialization only on an unoccupied bank with M clear. Simulated MMIO tests passed under Clang and GCC with sanitizers for residual flags, active and occupied banks, SID collisions, reuse, geometry, DMA bounds, failed readback and unchanged UFS mapping.

[Build 51375074751](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51375074751) produced kernel SHA-256 `0afd592d5e4f27f73cb837efa5e7a3093f727ad6bc2e5ae8a91f359f9eeff31d`. The `boot-ipados27-gop60-goodix-cb79.img` image SHA-256 is `1befd119932e8f8b2f0ed415815da9b770d12f4e3bfa501307c9b6513d3ef38e`. The menu matches the preceding image byte for byte. Checks passed for the spawn paths, 207 HID methods, both WC mappings, 264 adapter branches, CB79 diagnostics and unchanged 22 GiB Data seed. The following device run confirmed the CB79 hypothesis and touch operation.

### 2026-12-24 · First unlock and Settings

GBL accepted the CB79 image at 00:12:03 Beijing time. The unused context bank had SCTLR `0x15204308` with M clear. SID `0xa3` used slot 5. The 4.8 MHz loopback passed and the Berlin-D firmware reported a 32 × 48 matrix at `0x1036c`. The operator swiped to unlock and opened Settings. Other application icons were absent. Settings did not scroll, accept taps or return home. In the 30 FPS recording the clock leaves the frame by frame 73 and Settings appears at frame 97. The video has no absolute time reference.

The diagnostic ring retained 128 slots, 17,546 matrix frames, 530 accepted touch reports, zero read errors and one skipped frame. SpringBoard PID 30 and backboardd PID 65 remained sampled. All 282 swaps retired, with 278 copies and four blanks. The median of 32 timed 16,934,400-byte copies was 1,325.5 µs. The 247–257 s interval contained 149 submissions. W281 to W282 took 43.149 s. Samples strictly inside that interval counted another 4,056 matrices and 109 accepted reports. These counts do not establish delivery to Preferences. Snapshot actions for Preferences PID 382 timed out at 321.325 s and 330.416 s. Scene-update watchdog records at 326.456 s and 356.988 s reported an override. No retained workloop violations were found.

Generation 1 resumed through xid 2596 with 311,265 pages. All 42 extents verified, with no lost first-boot mappings. The sealed system contains 52 staged bundles. Data has none. DesiredIconState has two pages of 17 and 22 items and eight dock items. IconState has two entries and an empty dock. The sole LaunchServices cache contains strings for Safari, Notes, Weather and Photos, which alone cannot establish successful registration. Its container differs from the old hardcoded path. The tested kernel lacked the union implementation.

Revision `b82489a` mounts the staged directory read-only before Data covers it. Stage 5 checks both Preferences and Weather. Only full matrix reads yield once during DMA. The default desktop test leaves the existing LaunchServices cache in place. A separately gated refresh renames the selected store with exclusive creation and no symlink traversal after both probes pass. No cache refresh has run. The changes retain separate SpringBoard and backboardd samples and request Preferences and iconservicesagent stacks. The 91 patches applied to 113 originals and the resulting two source files matched the tested files. Host tests passed for refresh gates, collisions, failed copyout, DMA delay, buttons, SMMU and digitizer.

The staged-app hardware run reached stage 5 with status 0 and retained generation-1 Data through xid 2745. Preferences PID 382 became foreground and visible at 309.612 s. SpringBoard entered `double-click interval` and `backlight-off` with `changeSource: LockButton` at 315.865 s. A `BLSBacklight` transition with `transitionReason.lockButton` followed at 316.153 s, and the reverse transition occurred at 317.556 s. Preferences was temporarily invisible at 316.431 s and visible again at 318.283 s, matching the backlight transition. The first `FBSceneSnapshotAction` began at 316.326 s, retried at 321.325 s and 325.416 s, and Preferences became invisible again at 325.505 s. The original PID 382 returned to foreground and visible at 339.698 s. This separates the black interval from the later scene snapshot delay. The trace shows overlapping SpringBoard user-space transitions. It does not prove an idle timer misfire and it does not establish that LaunchServices registration caused the backlight transition.

The staged run recorded 997 retired swaps, zero fence waits, zero retained workloop violations and no GPU submissions. The Data-side LaunchServices cache still had UUID `B7C057FC-0BFF-4B1D-8402-1B9C36A125EB`. The separately gated refresh image then booted successfully. Read-only xid 3170 extraction found an 11,239,424-byte refreshed cache and `IconState.plist` pages `[12, 22, 1]` with an 8-item dock, confirming that the incomplete initial icon state was a LaunchServices cache issue. The refresh run recorded 1,192 retired swaps, zero fence waits, zero scanout waits, zero Goodix read errors and two current `backboardd` SIGABRT exits at 361.270 s and 532.266 s. BackBoard and SpringBoard restarted after both exits. This links the application-exit failure and delayed lock-screen transition to a user-space compositor restart. The older December 21 `.ips` reports show a `CA::OGL::Context::push_surface` assertion, but they are retained as earlier-run evidence and are not direct xid 3170 reports.

[Build 51381992073](https://github.com/FaintGhost/UniXNU-opd2515/actions/runs/51381992073) produced kernel SHA-256 `eec66cf02aa9ef8a5f87373eb93bb82c8570798ae95ca930c0c459cc2242b67e`. Compiled checks found the staged mount before Data, bindfs file-ID lookup, both spawn layouts, 207 HID methods, both WC mappings and 264 adapter targets. Prelink retains two unresolved references and 19 stubs. The staged kernel SHA-256 is `5eb8f9e0377f67ebde19cc1e2554f77b22d477cb441a73e20d287875a57b4b71`. The first test image `boot-ipados27-gop60-goodix-apps.img` has SHA-256 `15ffa0259b5a25288fc36c07c2eb588fa43ef406157fbbd8c026b63527cbf445`. The only menu additions relative to CB79 are `owner-staged-apps=1 boot-ui-focus3=Preferences boot-ui-focus4=iconservicesagent`. The EFI loader, DarwinBoot, seed, trust cache and root policies match the baseline. Device results are pending.


The separate battery prototype uses a synthetic APPS/19 shared memory partition, validates the remote SMP2P header, binds the late receive FIFO and pairs two QcomGlink endpoints in a host test. The GLINK source and license come from GuangYiDing/OPPO-Pad-Mini-macOS-Release `2cae5f8`. The test validates all seven GET requests, incomplete and late responses, timeout and broken-link handling. No battery code runs in the touch candidate.
