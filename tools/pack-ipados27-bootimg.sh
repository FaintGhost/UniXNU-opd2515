#!/usr/bin/env bash
# Assemble the 208 MiB iPadOS 27.0.1 (arm64e) BDS boot.img locally in WSL2:
#   - Compiles dts/opd2515.dts (including sm8845.dtsi) -> out/hardware.dtb
#   - Generates Apple Device Tree -> out/kernel.macho.adt
#   - Bundles iPadOS 27.0.1 v2 TrustCache -> out/kernel.macho.trustcache
#   - Packs FAT32 208 MiB payload with unixnu.toml, DarwinBoot.efi, kernel.macho, ADT, trustcache
#   - Wraps UniXNU-bds.efi + payload into out/boot-ipados27.img for memory-only `fastboot boot`
set -euo pipefail

DEV=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
UNIXNU=${UNIXNU:-$(cd "$DEV/../UniXNU" && pwd)}
SOC=${SOC:-$(cd "$DEV/../UniXNU-sm8845-common" && pwd)}
OUT_ROOT=${UNIXNU_OUT:-/root/unixnu-out}
KERNEL=${1:-"$DEV/out/kernel.macho"}
SEED=${UNIXNU_UNIQUE_CHIP_ID:-""}
if [ -z "$SEED" ]; then
  echo "error: set UNIXNU_UNIQUE_CHIP_ID=<8-hex-digits> in your local environment (never commit it)" >&2
  exit 1
fi
KERNEL_ARGS=${UNIXNU_KERNEL_ARGS:-"-v serial=3 debug=0x14e smp=1 armcpu-self-ipi=1 use_contiguous_hint=0 kt_fixed_zones=120 -no_slto_panic disable-watchdogd=1"}
PROBE_MODE=${UNIXNU_PROBE_MODE:-"panic-screen"} # panic-screen | stage3-reset | none

if [ ! -f "$KERNEL" ]; then
  echo "error: kernel.macho not found at $KERNEL" >&2
  exit 1
fi
if [ ! -f "$DEV/out/UniXNU-bds.efi" ] || [ ! -f "$DEV/out/DarwinBoot.efi" ]; then
  echo "error: run tools/build-bds-efi.sh first to build UniXNU-bds.efi and DarwinBoot.efi" >&2
  exit 1
fi

echo "== 1. Compiling hardware.dtb"
dtc -I dts -O dtb -i "$SOC/dts" -o "$DEV/out/hardware.dtb" "$DEV/dts/opd2515.dts"

echo "== 2. Generating kernel.macho.adt (ipados-27.0.1-24A446 arm64e)"
python3 "$UNIXNU/scripts/make-adt.py" \
  --dtb "$DEV/out/hardware.dtb" \
  --os-profile "$UNIXNU/profiles/os/ipados-27.0.1-24A446/profile.toml" \
  --board "$DEV/board.toml" \
  --unique-chip-id "$SEED" \
  --trust-cache \
  --output "$DEV/out/kernel.macho.adt"

echo "== 3. Checking v2 trust cache bundle"
TC="$DEV/out/kernel.macho.trustcache"
if [ ! -f "$TC" ]; then
  python3 "$UNIXNU/scripts/bundle-ipsw-trust.py" \
    "$TC" \
    "$OUT_ROOT/ipsw/24A446/043-68950-668.dmg.aea.trustcache" \
    "$OUT_ROOT/ipsw/24A446/043-69086-713.dmg.aea.trustcache"
fi

echo "== 4. Preparing kernel copy (probe=$PROBE_MODE)"
STAGE_KERNEL="$DEV/out/kernel-staged.macho"
cp -f "$KERNEL" "$STAGE_KERNEL"
UEFI_FONT=${UNIXNU_UEFI:-"$DEV/out/uefi-font"}
# Linux clang 18 emits ~32 B larger panic_screen than Apple clang unless frame pointers / unwind tables are omitted.
CLANG_OPT="# +-fomit-frame-pointer +-fno-unwind-tables +-fno-asynchronous-unwind-tables"
if [ "$PROBE_MODE" = "panic-screen" ]; then
  CCC_OVERRIDE_OPTIONS="$CLANG_OPT" UNIXNU_UEFI="$UEFI_FONT" \
    python3 "$UNIXNU/scripts/patch-xnu-entry-probe.py" \
    "$STAGE_KERNEL" --panic-screen --no-reset
  UNIXNU_XNU_ARCH=arm64e UNIXNU_IOS_VERSION=27.0 \
    python3 "$UNIXNU/scripts/seal-source-crypto-kernel.py" \
    "$STAGE_KERNEL" --kernel-args "$KERNEL_ARGS"
elif [ "$PROBE_MODE" = "stage3-reset" ]; then
  CCC_OVERRIDE_OPTIONS="$CLANG_OPT" UNIXNU_UEFI="$UEFI_FONT" \
    python3 "$UNIXNU/scripts/patch-xnu-entry-probe.py" \
    "$STAGE_KERNEL" --panic-screen --reset-delay 6
  UNIXNU_XNU_ARCH=arm64e UNIXNU_IOS_VERSION=27.0 \
    python3 "$UNIXNU/scripts/seal-source-crypto-kernel.py" \
    "$STAGE_KERNEL" --kernel-args "$KERNEL_ARGS"
fi

echo "== 5. Generating unixnu.toml with bring-up kernel args"
MENU_TOML="$DEV/out/unixnu-ipados27.toml"
cat > "$MENU_TOML" <<TOML
version = 1

[boot]
timeout = 5
default = "xnu"

[[driver]]
path = "Drivers/DarwinBoot.efi"
connect = false

[[entry]]
id = "xnu"
title = "OPPO Pad mini (OPD2515) - iPadOS 27 (arm64e)"
type = "xnu"
path = "Payloads/kernel.macho"
args = "$KERNEL_ARGS"

[[entry]]
id = "exit"
title = "Return to firmware"
type = "action"
action = "exit"
TOML

echo "== 6. Packing 208 MiB FAT32 payload-ipados27.img"
PAYLOAD="$DEV/out/payload-ipados27.img"
rm -f "$PAYLOAD"
truncate -s 208M "$PAYLOAD"
mformat -i "$PAYLOAD" -F -v OPD2515 ::
mmd -i "$PAYLOAD" ::/EFI ::/EFI/UniXNU ::/EFI/UniXNU/Drivers ::/EFI/UniXNU/Payloads
mcopy -i "$PAYLOAD" "$MENU_TOML" ::/EFI/UniXNU/unixnu.toml
mcopy -i "$PAYLOAD" "$DEV/out/DarwinBoot.efi" ::/EFI/UniXNU/Drivers/DarwinBoot.efi
mcopy -i "$PAYLOAD" "$STAGE_KERNEL" ::/EFI/UniXNU/Payloads/kernel.macho
mcopy -i "$PAYLOAD" "$DEV/out/kernel.macho.adt" ::/EFI/UniXNU/Payloads/kernel.macho.adt
mcopy -i "$PAYLOAD" "$TC" ::/EFI/UniXNU/Payloads/kernel.macho.trustcache
mdir -i "$PAYLOAD" ::/EFI/UniXNU/Payloads

echo "== 7. Packing out/boot-ipados27.img (Android header v0 for BDS fastboot boot)"
python3 "$DEV/tools/pack-bds-bootimg.py" \
  --efi "$DEV/out/UniXNU-bds.efi" \
  --ramdisk "$PAYLOAD" \
  -o "$DEV/out/boot-ipados27.img"
