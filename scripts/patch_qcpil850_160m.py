"""Patch Qualcomm SDM845 qcpil850.sys hardcoded 125 MiB ELF span cap -> 160 MiB.

LG G7 ThinQ's OEM-signed Hexagon modem firmware (qcdsp2850.mbn) has a virtual
address span of 0x08900000 (137 MiB), exceeding qcpil850.sys's hardcoded cap of
0x07D00000 (125 MiB), which causes WCN3990 Wi-Fi / AMSS PIL loading to fail
(and can trigger BSOD PAGE_FAULT_IN_NONPAGED_AREA).

This script scans the PE .text section for ARM64 `MOVZ wN, #0x07D0, LSL #16`
instructions (encoding: 0x52A0FA00 | rd) and patches them to
`MOVZ wN, #0x0A00, LSL #16` (0x52A14000 | rd, i.e. 160 MiB), strips any stale
Authenticode signature, and recomputes the PE optional-header checksum.

After running this script, test-sign the output `.sys` with a trusted SHA-256
certificate (installed into ROOT and TrustedPublisher) before deploying.

Usage:
  python patch_qcpil850_160m.py <qcpil850.sys> <qcpil850_160m.sys>
"""
import struct
import sys
from pathlib import Path


def pe_checksum(data: bytes, csum_off: int) -> int:
    total = 0
    padded = data + (b"\x00" if len(data) % 2 else b"")
    for i in range(0, len(padded), 2):
        if i in (csum_off, csum_off + 2):
            continue
        total += padded[i] | (padded[i + 1] << 8)
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + len(data)) & 0xFFFFFFFF


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"Usage: {sys.argv[0]} <qcpil850.sys> <qcpil850_160m.sys>")

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    b = bytearray(src.read_bytes())

    e_lfanew = struct.unpack_from("<I", b, 0x3C)[0]
    assert b[e_lfanew : e_lfanew + 4] == b"PE\x00\x00", "Not a PE binary"
    opt_off = e_lfanew + 24
    magic = struct.unpack_from("<H", b, opt_off)[0]
    assert magic == 0x20B, f"Expected PE32+ (ARM64), got 0x{magic:x}"

    # Strip existing Authenticode certificate table if present
    sec_dir_off = opt_off + 112 + 4 * 8
    cert_off, cert_sz = struct.unpack_from("<2I", b, sec_dir_off)
    if cert_off and cert_sz and cert_off + cert_sz == len(b):
        del b[cert_off:]
        struct.pack_into("<2I", b, sec_dir_off, 0, 0)
        print(f"Stripped old Authenticode table ({cert_sz} bytes at 0x{cert_off:x})")

    # Patch all 8 ARM64 MOVZ wN, #0x07D0, LSL #16 -> MOVZ wN, #0x0A00, LSL #16
    patched = []
    for off in range(0, len(b) - 4, 4):
        insn = struct.unpack_from("<I", b, off)[0]
        if (insn & 0xFFFFFFE0) == 0x52A0FA00:
            rd = insn & 0x1F
            new_insn = 0x52A14000 | rd
            struct.pack_into("<I", b, off, new_insn)
            patched.append((off, rd))

    assert len(patched) > 0, "No 0x07D00000 MOVZ instructions found!"
    print(f"Patched {len(patched)} instructions (125 MiB -> 160 MiB):")
    for off, rd in patched:
        print(f"  0x{off:06x}: movz w{rd}, #0x07d0, lsl #16 -> #0x0a00, lsl #16")

    # Recompute PE checksum
    csum_off = opt_off + 64
    csum = pe_checksum(bytes(b), csum_off)
    struct.pack_into("<I", b, csum_off, csum)
    print(f"Updated PE checksum: 0x{csum:08x}")

    dst.write_bytes(b)
    print(f"Wrote {dst} ({len(b)} bytes) — remember to Authenticode-sign before deploying!")


if __name__ == "__main__":
    main()
