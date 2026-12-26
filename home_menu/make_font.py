"""Decompress the user's own dump of the 3DS shared font (cbf_std.bcfnt.lz, LZ11)."""

import argparse
import struct
from pathlib import Path


def lz11(data):
    if data[0] != 0x11:
        raise SystemExit("The shared font is not LZ11-compressed.")
    size = int.from_bytes(data[1:4], "little")
    at = 4
    if not size:
        size, at = struct.unpack_from("<I", data, 4)[0], 8
    out = bytearray()
    while len(out) < size:
        flags = data[at]
        at += 1
        for bit in range(7, -1, -1):
            if len(out) >= size:
                break
            if not flags >> bit & 1:
                out.append(data[at])
                at += 1
                continue
            kind = data[at] >> 4
            if kind == 0:
                count = ((data[at] & 0xF) << 4 | data[at + 1] >> 4) + 0x11
                at += 1
            elif kind == 1:
                count = ((data[at] & 0xF) << 12 | data[at + 1] << 4 | data[at + 2] >> 4) + 0x111
                at += 2
            else:
                count = kind + 1
            distance = ((data[at] & 0xF) << 8 | data[at + 1]) + 1
            at += 2
            if distance > len(out):
                raise SystemExit("The shared font's compressed data is damaged.")
            for _ in range(count):
                out.append(out[-distance])
    if len(out) != size:
        raise SystemExit("The shared font's compressed data is damaged.")
    return bytes(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compressed", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    font = lz11(args.compressed.read_bytes())
    if font[:4] != b"CFNT" or struct.unpack_from("<I", font, 12)[0] != len(font):
        raise SystemExit("The decompressed file is not a complete BCFNT font.")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(font)
    print(f"{args.output}: {len(font):#x} bytes")


if __name__ == "__main__":
    main()
