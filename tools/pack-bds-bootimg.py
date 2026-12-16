#!/usr/bin/env python3
"""Pack an AArch64 UEFI application (UniXNU.efi) into an Android boot image v0
for memory-only `fastboot boot` on OPPO Pad mini (OPD2515) stock GBL/BDS.

Safety: The produced image is strictly for `fastboot boot` (RAM execution).
Never flash it to boot, abl, xbl, recovery, or any other partition.
"""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

PAGE_SIZE = 4096


def pad_page(data: bytes, page: int = PAGE_SIZE) -> bytes:
    rem = len(data) % page
    return data if rem == 0 else data + b"\x00" * (page - rem)


def verify_efi_pe(blob: bytes, path: Path) -> None:
    if len(blob) < 0x100 or blob[:2] != b"MZ":
        raise SystemExit(f"error: {path} does not start with MZ (not a PE/COFF EFI binary)")
    pe_off = struct.unpack_from("<I", blob, 0x3C)[0]
    if pe_off + 6 > len(blob) or blob[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise SystemExit(f"error: {path} has invalid PE header at {pe_off:#x}")
    machine = struct.unpack_from("<H", blob, pe_off + 4)[0]
    if machine != 0xAA64:
        raise SystemExit(f"error: {path} machine is {machine:#x}, expected 0xaa64 (AArch64)")


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack UniXNU.efi + optional payload into BDS boot.img (v0)")
    ap.add_argument("--efi", required=True, type=Path, help="Path to AArch64 UniXNU.efi")
    ap.add_argument("--ramdisk", type=Path, default=None, help="Optional payload FAT image (empty for smoke test)")
    ap.add_argument("-o", "--output", required=True, type=Path, help="Output boot.img path")
    ap.add_argument("--base", type=lambda s: int(s, 0), default=0x10000000)
    ap.add_argument("--kernel-offset", type=lambda s: int(s, 0), default=0x8000)
    ap.add_argument("--ramdisk-offset", type=lambda s: int(s, 0), default=0x01000000)
    ap.add_argument("--tags-offset", type=lambda s: int(s, 0), default=0x100)
    ap.add_argument("--cmdline", default="")
    args = ap.parse_args()

    efi_bytes = args.efi.read_bytes()
    verify_efi_pe(efi_bytes, args.efi)
    ramdisk_bytes = args.ramdisk.read_bytes() if args.ramdisk else b""

    sha1 = hashlib.sha1()
    for part in (efi_bytes, ramdisk_bytes):
        sha1.update(struct.pack("<I", len(part)))
        sha1.update(part)
    image_id = sha1.digest() + b"\x00" * 12

    cmdline = args.cmdline.encode("ascii")[:511]
    header = struct.pack(
        "<8s10I16s512s32s1024s",
        b"ANDROID!",
        len(efi_bytes),
        args.base + args.kernel_offset,
        len(ramdisk_bytes),
        args.base + args.ramdisk_offset,
        0,
        0,
        args.base + args.tags_offset,
        PAGE_SIZE,
        0,
        0,
        b"",
        cmdline,
        image_id,
        b"",
    )

    image = pad_page(header) + pad_page(efi_bytes) + (pad_page(ramdisk_bytes) if ramdisk_bytes else b"")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)

    img_sha256 = hashlib.sha256(image).hexdigest()
    efi_sha256 = hashlib.sha256(efi_bytes).hexdigest()
    print(f"output  : {args.output} ({len(image)} bytes)")
    print(f"sha256  : {img_sha256}")
    print(f"efi     : {args.efi} ({len(efi_bytes)} bytes, sha256={efi_sha256})")
    print(f"ramdisk : {len(ramdisk_bytes)} bytes")
    print(f"boot id : {image_id.hex()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
