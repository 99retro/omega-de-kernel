#!/usr/bin/env python3
"""Patch a GBA ROM with the link agent, the way the kernel does at load time.

For emulator tests only: the cartridge patches ROMs itself (GBApatch.c).
Mirrors PatchInternal/Patch_B_address: every 0x03007FFC literal becomes
0x03007FF4, the entry branch is pointed at the agent, and the agent blob is
appended. The blob ends with two words: return address, next handler.
"""
import struct
import sys

IRQ_VECTORS = (0x03007FFC, 0x03FFFFFC)
RELOCATED = 0x03007FF4
ROM_BASE = 0x08000000


def patch(rom: bytes, agent: bytes) -> bytes:
    rom = bytearray(rom.ljust((len(rom) + 3) & ~3, b"\0"))
    words = list(struct.unpack(f"<{len(rom) // 4}I", rom))
    if words[0] >> 24 != 0xEA:
        raise SystemExit("ROM does not start with a branch")
    entry = ROM_BASE + (words[0] & 0xFFFFFF) * 4 + 8

    hits = [i for i, w in enumerate(words) if w in IRQ_VECTORS]
    if not hits:
        raise SystemExit("no IRQ vector literal found; agent would never run")
    for i in hits:
        words[i] = RELOCATED

    words[0] = 0xEA000000 | ((len(rom) - 8) // 4)
    blob = agent[:-8] + struct.pack("<II", entry, 0)
    return struct.pack(f"<{len(words)}I", *words) + blob


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit("usage: agent_patch.py rom.gba agent.bin out.gba")
    out = patch(open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read())
    open(sys.argv[3], "wb").write(out)
