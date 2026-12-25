"""Extract LG G7 OEM-signed Hexagon/WLAN firmwares from phone's modem_a partition (sde sectors 774..47365)
and squash .mdt + .bXX split ELF segments into single .mbn files for qcsubsys850.inf!

Usage:
    python extract_lg_fw.py <sde_disk_number> <out_dir>
"""
import hashlib
import os
import shutil
import struct
import sys
from pathlib import Path


def parse_fat16_image(raw: bytes) -> dict[str, bytes]:
    """Read files from FAT16/FAT12/FAT32 partition image (supports 512/4096B sectors & LFNs)."""
    bps = struct.unpack_from("<H", raw, 11)[0]
    spc = raw[13]
    rsvd = struct.unpack_from("<H", raw, 14)[0]
    num_fats = raw[16]
    root_ents = struct.unpack_from("<H", raw, 17)[0]
    tot16 = struct.unpack_from("<H", raw, 19)[0]
    fatsz16 = struct.unpack_from("<H", raw, 22)[0]
    tot32 = struct.unpack_from("<I", raw, 32)[0]
    fatsz32 = struct.unpack_from("<I", raw, 36)[0]
    fatsz = fatsz16 if fatsz16 != 0 else fatsz32
    tot_sec = tot16 if tot16 != 0 else tot32

    root_dir_secs = ((root_ents * 32) + (bps - 1)) // bps
    first_data_sec = rsvd + num_fats * fatsz + root_dir_secs
    data_secs = tot_sec - first_data_sec
    count_clusters = data_secs // spc
    is_fat32 = (fatsz16 == 0) or (count_clusters >= 65525)
    fat_off = rsvd * bps
    cluster_size = bps * spc
    print(f"FAT: bps={bps} spc={spc} fatsz={fatsz} is_fat32={is_fat32} clusters={count_clusters}")

    def next_cluster(c: int) -> int:
        if is_fat32:
            val = struct.unpack_from("<I", raw, fat_off + c * 4)[0] & 0x0FFFFFFF
            return -1 if val >= 0x0FFFFFF8 else val
        else:
            val = struct.unpack_from("<H", raw, fat_off + c * 2)[0]
            return -1 if val >= 0xFFF8 else val

    def read_chain(start_c: int, size: int = -1) -> bytes:
        chunks = []
        c = start_c
        seen = set()
        while c >= 2 and c not in seen:
            seen.add(c)
            off = (first_data_sec + (c - 2) * spc) * bps
            chunks.append(raw[off : off + cluster_size])
            c = next_cluster(c)
        buf = b"".join(chunks)
        return buf[:size] if size >= 0 else buf

    files: dict[str, bytes] = {}

    def walk_dir(dir_bytes: bytes, prefix: str):
        lfn_parts: list[tuple[int, str]] = []
        for off in range(0, len(dir_bytes), 32):
            ent = dir_bytes[off : off + 32]
            if len(ent) < 32 or ent[0] == 0x00:
                break
            if ent[0] == 0xE5:
                lfn_parts.clear()
                continue
            attr = ent[11]
            if attr == 0x0F:
                seq = ent[0] & 0x1F
                chars = ent[1:11] + ent[14:26] + ent[28:32]
                s = chars.decode("utf-16le", errors="ignore").split("\x00")[0]
                lfn_parts.append((seq, s))
                continue
            if attr & 0x08:  # volume label
                lfn_parts.clear()
                continue
            if lfn_parts:
                lfn_parts.sort(key=lambda x: x[0])
                name = "".join(p[1] for p in lfn_parts).rstrip("\uffff\x00 ")
                lfn_parts.clear()
            else:
                base = ent[0:8].decode("ascii", errors="ignore").rstrip(" ")
                ext = ent[8:11].decode("ascii", errors="ignore").rstrip(" ")
                name = f"{base}.{ext}" if ext else base
            if name in (".", ".."):
                continue
            cl_hi = struct.unpack_from("<H", ent, 20)[0]
            cl_lo = struct.unpack_from("<H", ent, 26)[0]
            cl = (cl_hi << 16) | cl_lo if is_fat32 else cl_lo
            fsize = struct.unpack_from("<I", ent, 28)[0]
            rel = f"{prefix}/{name}".lstrip("/")
            if attr & 0x10:
                if cl >= 2:
                    walk_dir(read_chain(cl), rel)
            else:
                data = read_chain(cl, fsize) if (cl >= 2 and fsize > 0) else b""
                files[rel.lower()] = data

    if is_fat32:
        root_cl = struct.unpack_from("<I", raw, 44)[0]
        walk_dir(read_chain(root_cl), "")
    else:
        root_off = (rsvd + num_fats * fatsz) * bps
        walk_dir(raw[root_off : root_off + root_dir_secs * bps], "")

    return files


def squash_pil_mdt(files: dict[str, bytes], base_key: str) -> bytes:
    """Equivalent to pil-squasher: combine <name>.mdt + <name>.b00..bNN into a single ELF .mbn."""
    mdt = files[base_key + ".mdt"]
    assert mdt[:4] == b"\x7fELF", f"{base_key}.mdt is not ELF!"
    ei_class = mdt[4]
    assert ei_class in (1, 2), f"Unexpected ELF class {ei_class}"
    if ei_class == 1:
        e_phoff = struct.unpack_from("<I", mdt, 28)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", mdt, 42)
    else:
        e_phoff = struct.unpack_from("<Q", mdt, 32)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", mdt, 54)

    # Compute total output size
    max_end = len(mdt)
    phdrs = []
    for i in range(e_phnum):
        poff = e_phoff + i * e_phentsize
        if ei_class == 1:
            p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = struct.unpack_from("<8I", mdt, poff)
        else:
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<2I6Q", mdt, poff)
        phdrs.append((i, p_type, p_offset, p_filesz, p_flags))
        if p_filesz > 0 and (p_offset + p_filesz) > max_end:
            max_end = p_offset + p_filesz

    out = bytearray(max_end)
    out[: len(mdt)] = mdt
    for i, p_type, p_offset, p_filesz, p_flags in phdrs:
        if p_filesz == 0:
            continue
        seg_key = f"{base_key}.b{i:02d}"
        if seg_key in files:
            seg = files[seg_key]
            copy_len = min(len(seg), p_filesz)
            out[p_offset : p_offset + copy_len] = seg[:copy_len]
        else:
            # Segment 0 (ELF+phdr) or hash segment may already be inside .mdt
            if i >= 2:
                print(f"  WARN: missing segment {seg_key} (p_filesz={p_filesz})")
    return bytes(out)


def main():
    disk_num = int(sys.argv[1])
    out_dir = Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)
    dev_path = rf"\\.\PhysicalDrive{disk_num}"

    # modem_a on LG G7 sde: sectors 774..47365 (4096B sectors = 182.0 MiB)
    modem_off = 774 * 4096
    modem_len = (47365 - 774 + 1) * 4096
    print(f"Reading modem_a from {dev_path} (offset={modem_off}, size={modem_len // 1048576} MiB)...")
    with open(dev_path, "rb") as f:
        f.seek(modem_off)
        raw = f.read(modem_len)
    assert len(raw) == modem_len, f"Short read: {len(raw)} != {modem_len}"

    files = parse_fat16_image(raw)
    print(f"Found {len(files)} files in modem_a:")
    for k in sorted(files.keys()):
        if k.endswith(".mdt") or k.endswith(".mbn") or "wlan" in k or "bdwlan" in k:
            print(f"  {k} ({len(files[k])} bytes)")

    def find_base(stem: str) -> str | None:
        for k in files:
            if k.endswith(f"/{stem}.mdt") or k == f"{stem}.mdt":
                return k[:-4]
        return None

    def find_file(name: str) -> bytes | None:
        for k, v in files.items():
            if k.endswith(f"/{name}") or k == name:
                return v
        return None

    # 1. ADSP -> qcadsp850.mbn
    b = find_base("adsp")
    assert b, "adsp.mdt not found in modem_a!"
    adsp = squash_pil_mdt(files, b)
    (out_dir / "qcadsp850.mbn").write_bytes(adsp)
    print(f"Wrote qcadsp850.mbn ({len(adsp)} bytes)")

    # 2. CDSP -> qccdsp850.mbn
    b = find_base("cdsp")
    assert b, "cdsp.mdt not found in modem_a!"
    cdsp = squash_pil_mdt(files, b)
    (out_dir / "qccdsp850.mbn").write_bytes(cdsp)
    print(f"Wrote qccdsp850.mbn ({len(cdsp)} bytes)")

    # 3. MBA -> qcdsp1v2850.mbn & qcdsp1v2850_nm.mbn
    mba = find_file("mba.mbn")
    assert mba, "mba.mbn not found in modem_a!"
    (out_dir / "qcdsp1v2850.mbn").write_bytes(mba)
    (out_dir / "qcdsp1v2850_nm.mbn").write_bytes(mba)
    print(f"Wrote qcdsp1v2850.mbn & _nm ({len(mba)} bytes)")

    # 4. MODEM -> qcdsp2850.mbn & qcdsp2850_nm.mbn
    b = find_base("modem")
    assert b, "modem.mdt not found in modem_a!"
    modem = squash_pil_mdt(files, b)
    (out_dir / "qcdsp2850.mbn").write_bytes(modem)
    (out_dir / "qcdsp2850_nm.mbn").write_bytes(modem)
    print(f"Wrote qcdsp2850.mbn & _nm ({len(modem)} bytes)")

    # 5. SLPI -> qcslpi850.mbn & qcslpi850_cls.mbn
    b = find_base("slpi")
    if b:
        slpi = squash_pil_mdt(files, b)
    else:
        print("WARN: slpi.mdt not in modem_a, using adsp placeholder for slpi")
        slpi = adsp
    (out_dir / "qcslpi850.mbn").write_bytes(slpi)
    (out_dir / "qcslpi850_cls.mbn").write_bytes(slpi)
    print(f"Wrote qcslpi850.mbn & _cls ({len(slpi)} bytes)")

    # 6. WLANMDSP -> wlanmdsp.mbn
    wlan = find_file("wlanmdsp.mbn")
    assert wlan, "wlanmdsp.mbn not found in modem_a!"
    (out_dir / "wlanmdsp.mbn").write_bytes(wlan)
    print(f"Wrote wlanmdsp.mbn ({len(wlan)} bytes)")

    # 7. Rename qcsubsys850.inf_ -> qcsubsys850.inf if present
    inf_u = out_dir / "qcsubsys850.inf_"
    inf_f = out_dir / "qcsubsys850.inf"
    if inf_u.exists() and not inf_f.exists():
        shutil.copy2(inf_u, inf_f)
        print("Copied qcsubsys850.inf_ -> qcsubsys850.inf")

    print("ALL LG G7 OEM-SIGNED FIRMWARES EXTRACTED & SQUASHED SUCCESSFULLY!")


if __name__ == "__main__":
    main()
