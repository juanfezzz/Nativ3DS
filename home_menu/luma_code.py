"""A game's code with the player's changes (Luma3DS: luma/titles/<id>/code.bin, then code.ips), for
install_title.ps1. Usage: luma_code.py <code.bin> <luma folder> <title folder>
Leaves the changed code in place, and in the title's folder luma-code.bin.new (what module.cpp loads) and
copies of what it was made from (native_build.h compares them to know when to build it again)."""
import pathlib
import shutil
import sys


def ips(code, patch):
    if patch[:5] != b"PATCH":
        sys.exit("code.ips is not an IPS patch")
    at = 5
    while patch[at:at + 3] != b"EOF":
        if at + 5 > len(patch):
            sys.exit("code.ips is cut short")
        to, size = int.from_bytes(patch[at:at + 3], "big"), int.from_bytes(patch[at + 3:at + 5], "big")
        at += 5
        if size:
            data, at = patch[at:at + size], at + size
        else:
            data, at = patch[at + 2:at + 3] * int.from_bytes(patch[at:at + 2], "big"), at + 3
        if to + len(data) > len(code):
            sys.exit(f"code.ips writes at {to:#x}, past the game's code: it is for another version")
        code[to:to + len(data)] = data


def main():
    file, luma, title = map(pathlib.Path, sys.argv[1:4])
    code, changed = bytearray(file.read_bytes()), []
    if (luma / "code.bin").is_file():
        code = bytearray((luma / "code.bin").read_bytes())
        changed.append("code.bin")
    if (luma / "code.ips").is_file():
        ips(code, (luma / "code.ips").read_bytes())
        changed.append("code.ips")
    for name in ("code.bin", "code.ips"):
        copy = title / f"luma.{name}"
        if name in changed:
            shutil.copyfile(luma / name, copy)
        else:
            copy.unlink(missing_ok=True)
    # .new only when the module there has other code: while it exists the game doesn't open (same_code in
    # native_build.h), and a build that only improves the module must not stop anybody from playing
    fresh, used = title / "luma-code.bin.new", title / "luma-code.bin"
    if changed:
        file.write_bytes(code)
        print("  with the player's", " and ".join(changed))
    if (used.read_bytes() if used.is_file() else None) == (bytes(code) if changed else None):
        fresh.unlink(missing_ok=True)
    elif changed:
        fresh.write_bytes(code)
    else:
        fresh.write_bytes(b"")  # none: the one there goes


main()
