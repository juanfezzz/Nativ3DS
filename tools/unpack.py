"""What a decrypted NCCH holds, without any other program: its ExHeader, ExeFS (the code decompressed) and RomFS.

    python tools/unpack.py <content.cxi> <folder>      exheader.bin and code.bin, what the recompiler reads
"""
import struct
import sys
from pathlib import Path


def decompress(data):
    """A program's compressed code: LZ from the end backwards, as its loader undoes it."""
    if len(data) < 8:
        raise ValueError('the code is cut short')
    ends, extra = struct.unpack_from('<II', data, len(data) - 8)
    packed, foot = ends & 0xFFFFFF, ends >> 24
    if not 8 <= foot <= packed <= len(data):
        raise ValueError('the code is damaged')
    out = bytearray(data) + bytearray(extra)
    read, write, stop = len(data) - foot, len(out), len(data) - packed
    while read > stop:
        read -= 1
        flags = out[read]
        for _ in range(8):
            if read <= stop:
                break
            if not flags & 0x80:
                read -= 1
                write -= 1
                out[write] = out[read]
            else:
                read -= 2
                pair = out[read] | out[read + 1] << 8
                count, away = (pair >> 12) + 3, (pair & 0xFFF) + 3
                if read < stop or write - count < stop or write + away > len(out):
                    raise ValueError('the code is damaged')
                if away >= count:
                    out[write - count:write] = out[write - count + away:write + away]
                    write -= count
                else:
                    for _ in range(count):
                        write -= 1
                        out[write] = out[write + away]
            flags <<= 1
    return bytes(out)


def exefs_files(exefs):
    """{name: bytes} of an ExeFS."""
    files = {}
    for i in range(10):
        name, at, size = struct.unpack_from('<8sII', exefs, i * 16)
        name = name.rstrip(b'\0').decode('ascii')
        if name:
            files[name] = exefs[0x200 + at:0x200 + at + size]
            if len(files[name]) != size:
                raise ValueError('the ExeFS is cut short')
    return files


def romfs_files(romfs, folder):
    """Writes the files of a RomFS (with its IVFC header) in a folder."""
    if romfs[:4] != b'IVFC':
        raise ValueError('not a RomFS')
    block = 1 << struct.unpack_from('<I', romfs, 0x4C)[0]
    master = struct.unpack_from('<I', romfs, 8)[0]
    base = (0x60 + master + block - 1) // block * block
    length, dir_hash, _, dirs, _, file_hash, _, files, _, data = struct.unpack_from('<10I', romfs, base)
    view = memoryview(romfs)

    def name_at(at, size):
        name = bytes(view[at:at + size]).decode('utf-16-le')
        if name in ('.', '..') or any(c in name for c in '/\\:\0'):
            raise ValueError('a RomFS with an impossible name')
        return name
    pending = [(0, Path(folder))]
    while pending:
        at, where = pending.pop()
        where.mkdir(parents=True, exist_ok=True)
        _, _, child, file, _, _ = struct.unpack_from('<6I', romfs, base + dirs + at)
        while child != 0xFFFFFFFF:
            _, following, _, _, _, size = struct.unpack_from('<6I', romfs, base + dirs + child)
            pending.append((child, where / name_at(base + dirs + child + 0x18, size)))
            child = following
        while file != 0xFFFFFFFF:
            _, following, start, size, _, letters = struct.unpack_from('<IIQQII', romfs, base + files + file)
            begin = base + data + start
            (where / name_at(base + files + file + 0x20, letters)).write_bytes(view[begin:begin + size])
            file = following


def regions(header):
    """(offset, size) in bytes of the ExeFS and the RomFS."""
    return [tuple(x * 0x200 for x in struct.unpack_from('<II', header, at)) for at in (0x1A0, 0x1B0)]


def program(path):
    """(ExHeader, code) of a decrypted program; only those parts are read: a game can be very big."""
    with open(path, 'rb') as f:
        header = f.read(0xA00)
        if header[0x100:0x104] != b'NCCH' or len(header) < 0xA00:
            raise ValueError('not a program')
        at, size = regions(header)[0]
        f.seek(at)
        table = f.read(0x200)
        name, start, length = struct.unpack_from('<8sII', table, 0)
        if name.rstrip(b'\0') != b'.code' or 0x200 + start + length > size:
            raise ValueError('a program without code')
        f.seek(at + 0x200 + start)
        code = f.read(length)
    if len(code) != length:
        raise ValueError('the file is cut short')
    return header[0x200:0xA00], decompress(code) if header[0x20D] & 1 else code


if __name__ == '__main__':
    out = Path(sys.argv[2])
    try:
        exheader, code = program(sys.argv[1])
    except (ValueError, OSError) as e:
        sys.exit(f'{sys.argv[1]}: {e}')
    out.mkdir(parents=True, exist_ok=True)
    (out / 'exheader.bin').write_bytes(exheader)
    (out / 'code.bin').write_bytes(code)
