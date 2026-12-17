#!/usr/bin/env bash
# Assemble the 208 MiB iPadOS 27.0.1 (arm64e) BDS boot.img locally in WSL2:
#   - Compiles dts/opd2515.dts (including sm8845.dtsi) -> out/hardware.dtb
#   - Generates Apple Device Tree -> out/kernel.macho.adt (with TrustCache, RootPolicies, PackedRAMDisk)
#   - Bundles iPadOS 27.0.1 v2 TrustCache -> out/kernel.macho.trustcache
#   - Packs FAT32 208 MiB payload with unixnu.toml, DarwinBoot.efi, kernel.macho, ADT, trustcache, vroot, scratch-data.img
#   - Wraps UniXNU-bds.efi + payload into out/boot-ipados27.img for memory-only `fastboot boot`
set -euo pipefail

DEV=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
UNIXNU=${UNIXNU:-$(cd "$DEV/../UniXNU" && pwd)}
SOC=${SOC:-$(cd "$DEV/../UniXNU-sm8845-common" && pwd)}
OUT_ROOT=${UNIXNU_OUT:-/root/unixnu-out}
KERNEL=${1:-"$DEV/out/kernel.macho"}
VROOT=${UNIXNU_VROOT:-"$DEV/out/root-policies.bin"}
DATA_SEED=${UNIXNU_DATA_SEED:-"$DEV/out/scratch-data-ipados27-22g.img"}
SEED=${UNIXNU_UNIQUE_CHIP_ID:-""}
if [ -z "$SEED" ]; then
  echo "error: set UNIXNU_UNIQUE_CHIP_ID=<8-hex-digits> in your local environment (never commit it)" >&2
  exit 1
fi
DEFAULT_ARGS="-v serial=3 debug=0x14e smp=1 armcpu-self-ipi=1 use_contiguous_hint=0 kt_fixed_zones=120 -no_slto_panic disable-watchdogd=1 lite=1 native-source-storage=1 native-ufs-root=1 data-persist=2 offline-mobile-graphics-load=1 offline-mobile-graphics-client=1 offline-legacy-register=1 offline-legacy-gop=1 offline-legacy-unit-scale=2 offline-legacy-pm=1 offline-legacy-validate=1 offline-legacy-transfer=1 offline-legacy-cpu-present=1 offline-legacy-phase=4 offline-key-events=1 aks=1 aks-sls=3"
KERNEL_ARGS=${UNIXNU_KERNEL_ARGS:-"$DEFAULT_ARGS"}
PROBE_MODE=${UNIXNU_PROBE_MODE:-"panic-screen"} # panic-screen | stage3-reset | none

if [ ! -f "$KERNEL" ]; then
  echo "error: kernel.macho not found at $KERNEL" >&2
  exit 1
fi
if [ ! -f "$DEV/out/UniXNU-bds.efi" ] || [ ! -f "$DEV/out/DarwinBoot.efi" ]; then
  echo "error: run tools/build-bds-efi.sh first to build UniXNU-bds.efi and DarwinBoot.efi" >&2
  exit 1
fi

HAS_VROOT=0
[ -f "$VROOT" ] && HAS_VROOT=1
HAS_DATA=0
[ -f "$DATA_SEED" ] && HAS_DATA=1

echo "== 1. Compiling hardware.dtb"
dtc -I dts -O dtb -i "$SOC/dts" -o "$DEV/out/hardware.dtb" "$DEV/dts/opd2515.dts"

echo "== 2. Generating kernel.macho.adt (vroot=$HAS_VROOT data=$HAS_DATA)"
PYTHONPATH="$UNIXNU/scripts" python3 - "$DEV/out/hardware.dtb" \
  "$UNIXNU/profiles/os/ipados-27.0.1-24A446/profile.toml" \
  "$DEV/board.toml" "$SEED" "$HAS_DATA" "$HAS_VROOT" "$DEV/out/kernel.macho.adt" <<'PY'
import sys, tomllib
from pathlib import Path
from unixnu.devicetree import generate
from unixnu.profiles import merge

dtb, os_prof, board, seed, has_data, has_vroot, out = sys.argv[1:]
cfg = merge(tomllib.loads(Path(os_prof).read_text()), tomllib.loads(Path(board).read_text()))
blob = generate(
    Path(dtb), cfg,
    unique_chip_id=seed,
    data=(has_data == "1"),
    trust=True,
    addon=False,
    root_policies=(has_vroot == "1"),
)
Path(out).write_bytes(blob)
print(f"ADT: {out} ({len(blob)} bytes, data={has_data}, vroot={has_vroot})")
PY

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

echo "== 5. Generating unixnu.toml"
MENU_TOML="$DEV/out/unixnu-ipados27.toml"
INITRD_LINE=""
if [ "$HAS_DATA" = "1" ]; then
  INITRD_LINE='initrd = "Payloads/scratch-data.img"'
fi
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
$INITRD_LINE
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
if [ "$HAS_VROOT" = "1" ]; then
  mcopy -i "$PAYLOAD" "$VROOT" ::/EFI/UniXNU/Payloads/kernel.macho.vroot
fi
if [ "$HAS_DATA" = "1" ]; then
  mcopy -i "$PAYLOAD" "$DATA_SEED" ::/EFI/UniXNU/Payloads/scratch-data.img
fi
mdir -i "$PAYLOAD" ::/EFI/UniXNU/Payloads

echo "== 7. Packing out/boot-ipados27.img (Android header v0 for BDS fastboot boot)"
python3 "$DEV/tools/pack-bds-bootimg.py" \
  --efi "$DEV/out/UniXNU-bds.efi" \
  --ramdisk "$PAYLOAD" \
  -o "$DEV/out/boot-ipados27.img"
