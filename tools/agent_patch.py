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


def load_stub(iwram: bytes, syms: dict) -> tuple[bytearray, int, int]:
    """The kernel's sleep/reset IRQ stub (hotkeys off), as Patch_Reset_Sleep writes it."""
    base = syms["__iwram_start"]
    start, end = syms["Sleep_ReplaceIRQ_start"], syms["Sleep_ReplaceIRQ_end"]
    stub = bytearray(iwram[start - base:end - base])
    for key in ("Sleep_key", "Reset_key"):
        struct.pack_into("<I", stub, syms[key] - start, 0)
    return stub, syms["Return_address_L"] - start, syms["Sleep_irq"] - start


def patch(rom: bytes, agent: bytes, stub=None) -> bytes:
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

    # Like the kernel, use the padding at the end of the ROM when there is
    # enough of it, so the file keeps its size.
    data_end = len(rom)
    while data_end and rom[data_end - 1] == rom[-1]:
        data_end -= 1
    start = (data_end + 4 + 15) & ~15
    if start + len(agent) + 0x400 > len(rom):
        start = len(rom)
    tail = rom[start + (0 if stub else len(agent)):] if stub is None else b""
    words = words[:start // 4]

    words[0] = 0xEA000000 | ((start - 8) // 4)
    if stub is None:
        blob = agent[:-8] + struct.pack("<II", entry, 0) + bytes(tail)
    else:
        # Mirrors Link_agent_attach: stub first, its return address aimed at
        # the agent, the agent chaining to the stub's handler.
        code, return_offset, irq_offset = stub
        code = bytearray(code.ljust((len(code) + 3) & ~3, b"\0"))
        here = ROM_BASE + start
        struct.pack_into("<I", code, return_offset, here + len(code))
        blob = bytes(code) + agent[:-8] + struct.pack("<II", entry, here + irq_offset)
    return struct.pack(f"<{len(words)}I", *words) + blob


if __name__ == "__main__":
    if len(sys.argv) not in (4, 6):
        raise SystemExit("usage: agent_patch.py rom.gba agent.bin out.gba [kernel_iwram.bin kernel_syms.txt]")
    stub = None
    if len(sys.argv) == 6:
        syms = {}
        for line in open(sys.argv[5]):
            parts = line.split()
            if len(parts) == 3:
                syms[parts[2]] = int(parts[0], 16)
        stub = load_stub(open(sys.argv[4], "rb").read(), syms)
    out = patch(open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read(), stub)
    open(sys.argv[3], "wb").write(out)
