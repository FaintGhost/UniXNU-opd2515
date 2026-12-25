# OPD2515 DPU telemetry hardware results (2026-12-25)

Both images were booted memory-only with `fastboot boot` after two BDS Fastboot identity checks (serial `0000000000000000`, state `fastboot`, product `canoe`). No partition was flashed, erased or formatted.

## Read-only survey (`opd-dpu=1`)

- Image: `boot-ipados27-dpu-telemetry-survey.img`
- SHA-256: `39e2c1a9eb42c1f942942878a889a8ba0f28a40220fbbc2adb0e078ed18cb396`
- Kernel SHA-256: `86946fe4bb590e9e7472dc88bca1b816aab6ccabe76c7260e418204ff8757674`
- SHLOG: `0x6b8791fb9`, 144 seconds, 73 rounds, zero errors, state 2, GPT status `0 0`
- Data: generation 1, 560,891 present pages, 68 valid persisted NXSBs, highest xid 7868

Stable `[opd dpu]` row:

```
probe=107 hw=d0010000 mdp=d0010000 sel=00000000 ctl0=00000000
vig=fc800000:6720/fc800000:6720 intf1=179904
dsi=000001f5/00000005/14000000 smmu=4c017e80
fps=0/0/0 fr=0+179904 pkt=0/0 err=0
```

`probe=0x107` means MDSS, DSI0 and Display SMMU maps all succeeded in mode 1. Display counters reached 501 validated swaps, 499 copies, two blank fills, zero fence waits, zero scanout waits and zero errors.

## 120 Hz measurement (`opd-dpu=2 opd-dpu-fps=120`)

- Image: `boot-ipados27-dpu-telemetry-120.img`
- SHA-256: `e6dea0fe59851d74582524b2dc212724bce5496023a68d1d518f87e257eae1bc`
- SHLOG: `0x28fcce9c`, 186 seconds, 94 rounds, zero errors, state 2, GPT status `0 0`
- Data: generation 1, 560,891 present pages, 68 valid persisted NXSBs, highest xid 8336

Stable `[opd dpu]` row:

```
probe=207 hw=d0010000 mdp=d0010000 sel=00000000 ctl0=00000000
vig=fc800000:6720/fc800000:6720 intf1=3986
dsi=000001f5/00000005/14000000 smmu=4c017e80
fps=120/120/120 fr=24+3986 pkt=9/0 err=0
```

All nine BOE XN254 DCS packets succeeded. INTF1 advanced 24 frames in the 200 ms measurement window (`24 * 5 = 120 Hz`). Display counters ended at 528 validated swaps, 525 copies, three blank fills, zero fence waits, zero scanout waits and zero errors.

The operator confirmed unlock and Home were normal. The negative-one screen remained abnormal and the wallpaper remained missing, so the verified DSI refresh switch does not resolve the separate UI composition or surface-content issue.
