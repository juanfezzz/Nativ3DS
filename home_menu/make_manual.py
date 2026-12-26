"""Write a game's e-manual (content 1 of its card image, a CFA) next to its native port.

The Instruction Manual applet reads it through the NCCH archive (titles.h: Title::manual). It comes
from the decrypted card image (partition 1 of the NCSD) or, without one, from a CFA dumped by itself.
"""

import argparse
import struct
from pathlib import Path


def from_card(card: Path) -> bytes | None:
    with card.open("rb") as f:
        header = f.read(0x200)
        if header[0x100:0x104] != b"NCSD":
            return None
        offset, size = struct.unpack_from("<II", header, 0x128)
        if not size:
            return None
        f.seek(offset * 0x200)
        return f.read(size * 0x200)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("sources", type=Path, nargs="+", help="card images (.3ds) or CFAs, the first found is used")
    args = parser.parse_args()
    for source in args.sources:
        if not source.is_file():
            continue
        data = from_card(source) if source.suffix.lower() in (".3ds", ".cci") else source.read_bytes()
        if not data or data[0x100:0x104] != b"NCCH":
            continue
        if data[0x18F] & 0x04 == 0:
            raise SystemExit(f"{source}: the e-manual is encrypted")
        args.output.write_bytes(data)
        print(f"{args.output}: the e-manual of {struct.unpack_from('<Q', data, 0x118)[0]:016X}, from {source}")
        return
    print("No e-manual found: the Instruction Manual applet will have nothing to show.")


if __name__ == "__main__":
    main()
