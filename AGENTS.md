# Device agent guide (OPD2515)

This repository owns the Format-2 board configuration, DTS, defconfigs, porting record,
and CI workflows for the **OPPO Pad mini (`OPD2515` / `OP6548L1`, SM8845P "Alor", 12 GiB / 256 GiB)**.

## Safety rules

- **ONLY use `fastboot boot` for testing images.**
- **NEVER run `fastboot flash`, `fastboot erase`, or `fastboot format`** on `boot`, `abl`, `xbl`, `efisp`, `persist`, `recovery`, or `userdata` during bring-up.
- **NEVER commit** `UNIXNU_UNIQUE_CHIP_ID`, Apple IPSW files, kernelcache, trust cache bundles, or proprietary vendor firmware.

## Read first

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/zh/porting/steps), [Device repository](https://unixnu.com/zh/porting/device-repository), [Components](https://unixnu.com/zh/reference/components) |
| arm64e / PAC | [arm64e OS profile](https://unixnu.com/zh/porting/arm64e) |
| SoC | Sibling `../UniXNU-sm8845-common` (`soc.toml`, `dts/sm8845.dtsi`, `AGENTS.md`) |
| Device tree | [Device tree](https://unixnu.com/zh/porting/device-tree), `docs/evidence/live-hardware-inventory.txt` |
| Verification | [Building](https://unixnu.com/zh/building), [Bring-up](https://unixnu.com/zh/porting/bring-up), [Records](https://unixnu.com/zh/porting/records) |

## Local & CI workflow

1. In WSL2 Ubuntu (or Linux/macOS) inside `../UniXNU`:
   ```sh
   ./unixnu defconfig opd2515_ipados27_defconfig -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
   ./unixnu fetch -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
   ./unixnu status --json -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
   ./unixnu tree -D ../UniXNU-opd2515 --local-module soc:sm8845=../UniXNU-sm8845-common
   python3 scripts/porting-record.py check --device ../UniXNU-opd2515
   ```
2. For Xcode XNU kernel & payload builds without a local Mac, push both `UniXNU-sm8845-common` and `UniXNU-opd2515` to GitHub, update `feeds.toml` and `.github/workflows/macos-build.yml`, configure the `UNIXNU_UNIQUE_CHIP_ID` repository secret, and trigger the **OPD2515 macOS kernel build** workflow.
3. Update `porting.toml` and `docs/evidence/` after every verified host or device checkpoint.
