#!/usr/bin/env python3
"""Extract the Re:coded port's title cursor from a local cartridge dump."""
import argparse
import mmap
import struct
import zlib
from pathlib import Path

from button_sprites import nitrofs, p2_entry


def marker_pixels(rom):
    start, end = nitrofs(rom)["ttl/ttl.p2"]
    data = p2_entry(rom[start:end], 2)
    # Same 16 x 16 crop and 8bpp tile order as kh_load_title_marker in Re:coded.
    palette, tiles = 0x88, 0x2D0
    if (len(data) < max(palette + 512, tiles + 256) or
            data[0x60:0x64] != b"RLCN" or data[0x2A0:0x2A4] != b"RGCN"):
        raise ValueError("unsupported Re:coded title cursor format")
    rows = []
    for y in range(4, 20):
        row = bytearray()
        for x in range(4, 20):
            offset = (y // 8 * 2 + x // 8) * 64 + y % 8 * 8 + x % 8
            index = data[tiles + offset]
            color = struct.unpack_from("<H", data, palette + index * 2)[0]
            channels = [(color >> shift) & 31 for shift in (0, 5, 10)]
            row.extend((c << 3) | (c >> 2) if index else 0 for c in channels)
            row.append(255 if index else 0)
        rows.append(bytes(row))
    return rows


def write_png(path, rows):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", 16, 16, 8, 6, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(b"".join(b"\x00" + row for row in rows))) +
                     chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("rom", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    with args.rom.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as rom:
        write_png(args.output, marker_pixels(rom))


if __name__ == "__main__":
    main()
