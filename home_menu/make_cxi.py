"""Assemble the user's own decrypted dump of a system title (the USA HOME Menu, the Instruction
Manual applet, a built-in application from tools/extract_system_apps.py) into a plain NCCH.

The NCCH header of the (still encrypted) title content is never encrypted itself.
It is used as it is, with the NoCrypto flag set, once the hashes it carries match
the decrypted ExHeader, ExeFS and RomFS.
"""

import argparse
import hashlib
import json
import struct
from pathlib import Path

TITLES = {"home-menu": 0x0004003000008F02, "manual-applet": 0x0004003000009202}
NO_CRYPTO, FIXED_KEY, SEED_CRYPTO = 0x04, 0x01, 0x20


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path,
                        help="folder with the .app (or ncch_header.bin), exheader.bin, exefs.bin and romfs.bin")
    parser.add_argument("output", type=Path, help="the NCCH to write (.cxi)")
    parser.add_argument("recomp", type=Path, help="folder for the recompiler's exheader.bin and code.bin")
    parser.add_argument("--title", default="home-menu", help=f"{', '.join(TITLES)} or a title id (hex)")
    args = parser.parse_args()
    title = TITLES[args.title] if args.title in TITLES else int(args.title, 16)

    # the header of the content as it was dumped (never encrypted), or as extract_system_apps.py kept it
    app = next(args.dump.glob("*.app"), None)
    header = bytearray((app.open("rb").read(0x200) if app else (args.dump / "ncch_header.bin").read_bytes()[:0x200]))
    exheader = (args.dump / "exheader.bin").read_bytes()
    exefs = (args.dump / "exefs.bin").read_bytes()
    romfs = (args.dump / "romfs.bin").read_bytes()
    code = (args.dump / "exefs/code.bin").read_bytes()

    if header[0x100:0x104] != b"NCCH" or struct.unpack_from("<Q", header, 0x118)[0] != title:
        raise SystemExit(f"The .app is not {args.title} ({title:016X}).")
    content_size = struct.unpack_from("<I", header, 0x104)[0] * 0x200

    def region(field):
        offset, size, hashed = struct.unpack_from("<III", header, field)
        return offset * 0x200, size * 0x200, hashed * 0x200

    def check(name, data, size, hashed, digest_at):
        if len(data) != size:
            raise SystemExit(f"{name} is {len(data):#x} bytes; the NCCH header says {size:#x}.")
        if hashlib.sha256(data[:hashed]).digest() != header[digest_at:digest_at + 32]:
            raise SystemExit(f"{name} does not match the NCCH header's hash.")

    check("ExHeader", exheader, 0x800, struct.unpack_from("<I", header, 0x180)[0], 0x160)
    exefs_at, exefs_size, exefs_hashed = region(0x1A0)
    check("ExeFS", exefs, exefs_size, exefs_hashed, 0x1C0)
    romfs_at, romfs_size, romfs_hashed = region(0x1B0)
    check("RomFS", romfs, romfs_size, romfs_hashed, 0x1E0)
    data_end = struct.unpack_from("<I", exheader, 0x30)[0] + struct.unpack_from("<I", exheader, 0x38)[0]
    if len(code) < data_end - struct.unpack_from("<I", exheader, 0x10)[0]:
        raise SystemExit("code.bin is smaller than the ExHeader's segments.")

    header[0x18F] = header[0x18F] & ~(FIXED_KEY | SEED_CRYPTO) | NO_CRYPTO
    header[0x18B] = 0  # no secondary key
    image = bytearray(content_size)
    for offset, data in ((0, header), (0x200, exheader), (exefs_at, exefs), (romfs_at, romfs)):
        if offset + len(data) > content_size:
            raise SystemExit("The NCCH regions do not fit its content size.")
        image[offset:offset + len(data)] = data
    # The logo and plain regions are never encrypted: as they are in the dumped content (the .app, or
    # the one tools/extract_system_apps.py read, from its index.json). The menu reads a title's logo
    # before starting it, and a blank one stops it for good
    source = app
    if source is None and (args.dump.parent / "index.json").exists():
        for entry in json.loads((args.dump.parent / "index.json").read_text(encoding="utf-8")):
            if entry.get("title_id", "").lower() == f"{title:016x}" and entry.get("path") and Path(entry["path"]).exists():
                source = Path(entry["path"])
    for name, field in (("logo", 0x198), ("plain region", 0x190)):
        at, size = (x * 0x200 for x in struct.unpack_from("<II", header, field))
        if not size:
            continue
        if source is None:
            print(f"warning: no dumped content to copy its {name} from")
            continue
        with source.open("rb") as f:
            f.seek(at)
            data = f.read(size)
        if name == "logo" and hashlib.sha256(data).digest() != header[0x130:0x150]:
            raise SystemExit("The logo does not match the NCCH header's hash.")
        image[at:at + size] = data
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    args.recomp.mkdir(parents=True, exist_ok=True)
    (args.recomp / "exheader.bin").write_bytes(exheader)
    (args.recomp / "code.bin").write_bytes(code)
    print(f"{args.output}: {content_size:#x} bytes, ExHeader/ExeFS/RomFS hashes verified")


if __name__ == "__main__":
    main()
