#!/usr/bin/env bash
# Build BDS-enabled UniXNU.efi (with boot.img ramdisk discovery + Security2 memory-load retry),
# standalone DarwinBoot.efi, and a 4 MiB FAT test payload + boot-darwinboot-test.img for OPD2515.
set -euo pipefail

DEV=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
UNIXNU=${UNIXNU:-$(cd "$DEV/../UniXNU" && pwd)}
OUT_ROOT=${UNIXNU_OUT:-/root/unixnu-out}
EDK2=${UNIXNU_EDK2:-$(find "$OUT_ROOT/feeds" -maxdepth 1 -type d -name 'mu_basecore-*' | head -n 1)}

if [ -z "$EDK2" ] || [ ! -f "$EDK2/MdePkg/MdePkg.dec" ]; then
  echo "error: Mu_Basecore not found under $OUT_ROOT/feeds (run ./unixnu fetch edk2 first)" >&2
  exit 1
fi

STAGE="$OUT_ROOT/bds-pkg-stage"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp -a "$UNIXNU/package" "$STAGE/package"

echo "== applying BDS ramdisk + Security2 patch to isolated stage"
git -C "$STAGE" init -q
git -C "$STAGE" apply "$DEV/patches/unixnu/0001-bds-ramdisk-and-security2-driver-load.patch"

echo "== building BDS-enabled UniXNU.efi"
BUILD_PKG="$OUT_ROOT/bds-pkg-build"
mkdir -p "$BUILD_PKG"
UNIXNU_EDK2="$EDK2" UNIXNU_BUILD_DIR="$BUILD_PKG" CLANG_BIN=/usr/bin/ \
  bash "$STAGE/package/build.sh" -b DEBUG -t CLANGPDB

mkdir -p "$DEV/out"
cp "$BUILD_PKG/Build/Out/AARCH64-DEBUG/UniXNU.efi" "$DEV/out/UniXNU-bds.efi"

echo "== building standalone DarwinBoot.efi"
BUILD_DB="$OUT_ROOT/darwinboot-build"
mkdir -p "$BUILD_DB/Build/Conf"
for f in target tools_def build_rule; do
  cp "$EDK2/BaseTools/Conf/$f.template" "$BUILD_DB/Build/Conf/$f.txt"
done
(
  export WORKSPACE="$BUILD_DB"
  export PACKAGES_PATH="$UNIXNU/drivers/DarwinBoot:$STAGE/package:$EDK2"
  export EDK_TOOLS_PATH="$EDK2/BaseTools"
  export CONF_PATH="$BUILD_DB/Build/Conf"
  export PYTHON_COMMAND=python3
  export PATH="$EDK_TOOLS_PATH/BinWrappers/PosixLike:$EDK_TOOLS_PATH/Source/C/bin:$PATH"
  export CLANG_BIN=/usr/bin/
  build -p DarwinBootPkg/DarwinBoot.dsc -a AARCH64 -b DEBUG -t CLANGPDB -n "$(nproc)"
)
cp "$BUILD_DB/build/DarwinBoot/DEBUG_CLANGPDB/AARCH64/DarwinBoot.efi" "$DEV/out/DarwinBoot.efi"

echo "== building 208 MiB FAT test payload (unixnu.toml + DarwinBoot.efi)"
PAYLOAD="$DEV/out/payload-darwinboot-test.img"
rm -f "$PAYLOAD"
truncate -s 208M "$PAYLOAD"
mformat -i "$PAYLOAD" -F -v OPD2515TEST ::
mmd -i "$PAYLOAD" ::/EFI ::/EFI/UniXNU ::/EFI/UniXNU/Drivers ::/EFI/UniXNU/Payloads
mcopy -i "$PAYLOAD" "$DEV/package/unixnu.toml" ::/EFI/UniXNU/unixnu.toml
mcopy -i "$PAYLOAD" "$DEV/out/DarwinBoot.efi" ::/EFI/UniXNU/Drivers/DarwinBoot.efi
mdir -i "$PAYLOAD" ::/EFI/UniXNU ::/EFI/UniXNU/Drivers

echo "== packing boot-darwinboot-test.img"
python3 "$DEV/tools/pack-bds-bootimg.py" \
  --efi "$DEV/out/UniXNU-bds.efi" \
  --ramdisk "$PAYLOAD" \
  -o "$DEV/out/boot-darwinboot-test.img"
