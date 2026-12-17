#!/usr/bin/env python3
"""Build the Omega DE upgrade file: kernel zero-padded to 1 MiB + image.bin.

Replaces Link_kernel_image.exe. Layout checked against the shipped
ezkernelnew.bin (bytes from 0x100000 on are image.bin, verbatim).
"""
import sys

KERNEL_SLOT = 0x100000


def link(kernel: bytes, image: bytes) -> bytes:
    if len(kernel) > KERNEL_SLOT:
        raise SystemExit(f"kernel is {len(kernel)} bytes, max {KERNEL_SLOT}")
    # Same cartridge header as the shipped kernel: no title, no game code,
    # maker "01". devkitPro stamps "src"/"0000"/"00" there instead.
    k = bytearray(kernel)
    k[0xA0:0xB2] = bytes(16) + b"01"
    k[0xBD] = (-sum(k[0xA0:0xBD]) - 0x19) & 0xFF
    return bytes(k).ljust(KERNEL_SLOT, b"\0") + image


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit("usage: link_kernel.py kernel.gba image.bin out.bin")
    out = link(open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read())
    open(sys.argv[3], "wb").write(out)
    print(f"{sys.argv[3]}: {len(out)} bytes")
