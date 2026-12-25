"""Patch edk2-msm boot-judyln.img so LG G7 ThinQ (judyln) ABL boots it reliably.

edk2-msm's BootShim leaves the fake ARM64 Linux header's text_offset (0x08) and
image_size (0x10) as 0, which LG G7's ABL rejects (falling back to Fastboot).
This script:
  1. Patches BootShim header[0x08..0x18] to text_offset=0x80000, image_size=0x800000.
  2. Optionally swaps in a known-good judyln DTB tail (e.g. from Renegade v2.0rc2).
  3. Sets os_version/patch_level header word to 0x18000165, recomputes SHA-1 ID,
     and aligns the output image to 4096-byte UFS sectors.

Usage:
  python fix_bootshim_judyln.py <raw_boot.img> <out_fixed.img> [ref_dtb_boot.img]
"""
import gzip
import hashlib
import struct
import sys
import zlib
from pathlib import Path


def unpack_img(data: bytes):
    magic, ks, ka, rs, ra, ss, sa, ta, ps, hv = struct.unpack_from("<8s9I", data, 0)
    assert magic == b"ANDROID!", f"Not an Android boot image: {magic!r}"
    k = data[ps : ps + ks]
    d = zlib.decompressobj(16 + zlib.MAX_WBITS)
    fd = bytearray(d.decompress(k))
    dtb = d.unused_data
    rd_off = ps + ((ks + ps - 1) // ps * ps)
    rd = data[rd_off : rd_off + rs]
    return ps, ks, rs, rd, fd, dtb


def align(n: int, a: int) -> int:
    return (n + a - 1) // a * a


def main():
    if len(sys.argv) < 3:
        raise SystemExit(f"Usage: {sys.argv[0]} <raw_boot.img> <out_fixed.img> [ref_dtb_boot.img]")

    raw_path = Path(sys.argv[1])
    out_path = Path(sys.argv[2])
    ref_path = Path(sys.argv[3]) if len(sys.argv) >= 4 else None

    new_data = raw_path.read_bytes()
    ps_n, _, rs_n, rd_n, fd_n, dtb_n = unpack_img(new_data)

    if ref_path:
        _, _, _, _, _, dtb_tail = unpack_img(ref_path.read_bytes())
        print(f"Using DTB tail from {ref_path} ({len(dtb_tail)} bytes)")
    else:
        dtb_tail = dtb_n
        print(f"Keeping DTB tail from {raw_path} ({len(dtb_tail)} bytes)")

    # Patch BootShim fake Linux ARM64 header: text_offset=0x80000, image_size=0x800000
    struct.pack_into("<QQ", fd_n, 8, 0x00080000, 0x00800000)

    new_gz = gzip.compress(bytes(fd_n), compresslevel=6, mtime=0)
    new_kernel = new_gz + dtb_tail
    new_ksize = len(new_kernel)

    hdr = bytearray(new_data[:ps_n])
    struct.pack_into("<I", hdr, 8, new_ksize)
    struct.pack_into("<I", hdr, 44, 0x18000165)

    sha = hashlib.sha1()
    sha.update(new_kernel)
    sha.update(struct.pack("<I", new_ksize))
    sha.update(rd_n)
    sha.update(struct.pack("<I", rs_n))
    sha.update(b"")
    sha.update(struct.pack("<I", 0))
    hdr[576:608] = sha.digest() + b"\x00" * 12

    out = bytearray()
    out += hdr
    out += new_kernel + b"\x00" * (align(new_ksize, ps_n) - new_ksize)
    out += rd_n + b"\x00" * (align(rs_n, ps_n) - rs_n)
    out += b"\x00" * (align(len(out), 4096) - len(out))

    out_path.write_bytes(out)
    print(f"Wrote {out_path} ({len(out)} bytes, {len(out)//4096} UFS sectors, SHA256={hashlib.sha256(out).hexdigest()})")


if __name__ == "__main__":
    main()
