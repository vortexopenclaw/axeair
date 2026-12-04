#!/usr/bin/env python3
"""Make the otadata image that selects the slot this firmware goes into.

The Bitair partition table matches ESP-Miner: ota_0 at 0x710000, ota_1 at
0xb10000, otadata at 0xf10000 (0x2000). The stock firmware runs from one OTA
slot. Install this firmware into the OTHER slot so the stock image stays on
the device, then write an otadata that selects it.

From your own backup (recommended). Reads only the otadata and partition
table, finds the slot the stock firmware runs from, and writes an otadata that
selects the other slot while keeping the stock entry:

    python3 -I tools/make_otadata.py --backup my_bitair_backup.bin -o otadata-install.bin

Generic files (for release assets, no backup needed):

    python3 -I tools/make_otadata.py --select ota_0 -o otadata-select-ota0.bin
    python3 -I tools/make_otadata.py --select ota_1 -o otadata-select-ota1.bin

otadata entry: ota_seq (u32), seq_label[20], ota_state (u32), crc32 of ota_seq.
The bootloader boots slot (max_valid_seq - 1) % 2.
"""
import argparse
import binascii
import struct
import sys

OTADATA_OFF, OTADATA_LEN, SECTOR = 0xF10000, 0x2000, 0x1000
SLOT_OFFSET = {"ota_0": 0x710000, "ota_1": 0xB10000}


def crc(seq):
    return binascii.crc32(struct.pack("<I", seq), 0xFFFFFFFF)


def entry(seq):
    return struct.pack("<I", seq) + b"\xff" * 20 + struct.pack("<I", 0xFFFFFFFF) + struct.pack("<I", crc(seq))


def read_seqs(od):
    seqs = []
    for i in range(2):
        e = od[i * SECTOR:i * SECTOR + 32]
        seq, = struct.unpack("<I", e[:4])
        ok = seq != 0xFFFFFFFF and struct.unpack("<I", e[28:32])[0] == crc(seq)
        seqs.append(seq if ok else 0)
    return seqs


def generic(slot):
    od = bytearray(b"\xff" * OTADATA_LEN)
    seq = 1 if slot == "ota_0" else 2
    od[0:32] = entry(seq)
    return bytes(od)


def from_backup(path):
    with open(path, "rb") as f:
        f.seek(OTADATA_OFF)
        od = bytearray(f.read(OTADATA_LEN))
    if len(od) != OTADATA_LEN:
        sys.exit("backup is too small: pass a full 16 MB flash dump")
    seqs = read_seqs(od)
    cur = max(seqs)
    if cur == 0:
        running = "factory"
        target = "ota_0"
    else:
        running = "ota_%d" % ((cur - 1) % 2)
        target = "ota_1" if running == "ota_0" else "ota_0"
    new_seq = cur + 1
    if (new_seq - 1) % 2 != int(target[-1]):
        new_seq += 1
    victim = seqs.index(min(seqs))   # overwrite the older sector, keep the current entry
    od[victim * SECTOR:(victim + 1) * SECTOR] = b"\xff" * SECTOR
    od[victim * SECTOR:victim * SECTOR + 32] = entry(new_seq)
    return bytes(od), running, target


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--backup", help="your own full flash backup")
    g.add_argument("--select", choices=["ota_0", "ota_1"], help="make a generic otadata for this slot")
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args()
    if a.select:
        data, target = generic(a.select), a.select
        print(f"generic otadata selecting {target}")
    else:
        data, running, target = from_backup(a.backup)
        print(f"stock firmware runs from: {running}")
        print(f"install this firmware into: {target} (offset {SLOT_OFFSET[target]:#x}), keep {running} as is")
    with open(a.output, "wb") as f:
        f.write(data)
    print(f"wrote {a.output} ({len(data)} bytes) for offset {OTADATA_OFF:#x}")
    print("esptool write-flash --flash-mode keep --flash-freq keep --flash-size keep "
          f"{SLOT_OFFSET[target]:#x} esp-miner.bin {OTADATA_OFF:#x} {a.output}")


if __name__ == "__main__":
    main()
