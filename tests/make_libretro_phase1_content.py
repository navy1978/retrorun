"""Generate self-authored, firmware-free smoke test content for both cores."""
import pathlib
import struct
import sys

out = pathlib.Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)

# SNES LoROM: set backdrop color, turn screen on, then loop forever.
snes = bytearray(131072)
program = bytes.fromhex("78 a9 00 8d 21 21 a9 1f 8d 22 21 a9 00 8d 22 21 a9 0f 8d 00 21 80 fe")
snes[:len(program)] = program
snes[0x7FC0:0x7FD5] = b"RETRORUN AUDIO PROBE "
snes[0x7FD5:0x7FDB] = bytes([0x20, 0, 7, 0, 1, 0x33])
struct.pack_into("<H", snes, 0x7FFC, 0x8000)
checksum = (sum(snes) + 510) & 0xFFFF
struct.pack_into("<HH", snes, 0x7FDC, checksum ^ 0xFFFF, checksum)
(out / "phase1.sfc").write_bytes(snes)

# PS-X EXE with a MIPS jump to itself and a NOP delay slot.
psx = bytearray(4096)
psx[:8] = b"PS-X EXE"
struct.pack_into("<IIII", psx, 0x10, 0x80010000, 0, 0x80010000, 2048)
struct.pack_into("<I", psx, 0x30, 0x801FFF00)
struct.pack_into("<II", psx, 2048, 0x08004000, 0)
(out / "phase1.exe").write_bytes(psx)
