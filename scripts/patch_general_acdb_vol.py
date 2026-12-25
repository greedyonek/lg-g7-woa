"""Patch SDM845 General_cal.acdb so DeviceID 0x49 (QUAT_MI2S_RX / TFA9872) supports volume control.

In Qualcomm's reference SDM845 General_cal.acdb:
  1. DeviceID 0x49's AVOLLUT0 volume table maps all 31 volume steps to a single
     fixed 0.00 dB gain entry (0x2000), leaving speaker volume stuck at 100%.
  2. DeviceID 0x49's DPROPLUT channel map (PID 0x12a4b) is all zeros, so ADSP's
     multi-channel volume module ignores L/R gain entries.
  3. DeviceID 0x49's DPROPLUT PID 0x12eed is [1, 48000, 0] instead of [1, 48000, 0x1da].

This script patches all three fields cleanly and re-parses the ACDB to verify
chunk alignment and file header sizes.

Usage:
  python patch_general_acdb_vol.py <General_cal.acdb> <General_cal_patched.acdb>
"""
import struct
import sys
from pathlib import Path


def parse_chunks(data: bytes):
    sz1, sz2 = struct.unpack_from("<2I", data, 24)
    assert sz1 == sz2 == len(data) - 32, f"Header size mismatch: {sz1}, {sz2}, {len(data)-32}"
    chunks = {}
    p = 32
    while p + 12 <= len(data):
        tag = data[p : p + 8]
        sz = struct.unpack_from("<I", data, p + 8)[0]
        assert all(32 <= c < 127 or c == 0 for c in tag) and p + 12 + sz <= len(data)
        chunks[tag.rstrip(b"\x00").decode("ascii").strip()] = (p, p + 12, sz)
        p += 12 + sz
    assert p == len(data), f"Did not reach EOF: {p} vs {len(data)}"
    return sz1, chunks


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"Usage: {sys.argv[0]} <General_cal.acdb> <General_cal_patched.acdb>")

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    b = bytearray(src.read_bytes())
    sz1, chunks = parse_chunks(bytes(b))

    # 1. Patch AVOLLUT0 for DeviceID 0x49 -> 31-step stereo gain curve (-45 dB .. 0 dB)
    _, lut_off, _ = chunks["AVOLLUT0"]
    cnt = struct.unpack_from("<I", b, lut_off)[0]
    avol_patched = 0
    for i in range(cnt):
        eoff = lut_off + 4 + i * 20
        did, app, step, cf, co = struct.unpack_from("<5I", b, eoff)
        if did == 0x49:
            assert 0 <= step <= 30
            struct.pack_into("<2I", b, eoff + 12, 20, 24 + step * 12)
            avol_patched += 1
    assert avol_patched > 0, "DeviceID 0x49 not found in AVOLLUT0"

    # 2. Append [sz=12, 1, 48000, 0x1da] to DATAPOOL
    dp_hdr, dp_off, dp_sz = chunks["DATAPOOL"]
    new_12eed_dp_off = dp_sz
    new_12eed_bytes = struct.pack("<4I", 12, 1, 0xBB80, 0x1DA)
    insert_pos = dp_off + dp_sz
    b[insert_pos:insert_pos] = new_12eed_bytes
    struct.pack_into("<I", b, dp_hdr + 8, dp_sz + len(new_12eed_bytes))
    struct.pack_into("<2I", b, 24, sz1 + len(new_12eed_bytes), sz1 + len(new_12eed_bytes))

    # 3. Patch DPROPLUT for DeviceID 0x49: CH_MAP (0x12a4b) -> [1, 2], PID 0x12eed -> [1, 48000, 0x1da]
    _, dprop_off, _ = chunks["DPROPLUT"]
    dcnt = struct.unpack_from("<I", b, dprop_off)[0]
    fixed_chmap = False
    fixed_12eed = False
    for i in range(dcnt):
        eoff = dprop_off + 4 + i * 12
        did, pid, o = struct.unpack_from("<3I", b, eoff)
        if did == 0x49 and pid == 0x12A4B:
            struct.pack_into("<I", b, eoff + 8, 0x00CC)
            fixed_chmap = True
        elif did == 0x49 and pid == 0x12EED:
            struct.pack_into("<I", b, eoff + 8, new_12eed_dp_off)
            fixed_12eed = True
    assert fixed_chmap and fixed_12eed, f"Missing DPROPLUT entries: chmap={fixed_chmap}, 12eed={fixed_12eed}"

    parse_chunks(bytes(b))  # structural verification
    dst.write_bytes(b)
    print(f"Patched {avol_patched} AVOLLUT0 entries + 0x12a4b + 0x12eed -> {dst} ({len(b)} bytes)")


if __name__ == "__main__":
    main()
