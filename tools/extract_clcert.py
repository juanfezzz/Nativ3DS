"""Decrypts the console's common TLS client certificate (ClCertA, 0004001b00010002) for the online
friends client (home_menu/friends.cpp): the login server (NASC) asks for it.

The CFA's RomFS holds ctr-common-1-cert.bin and ctr-common-1-key.bin: a 16-byte IV, then the DER
certificate / RSA private key encrypted with AES-128-CBC under key slot 0x0D (slot0x0DKeyN in
aes_keys.txt). Writes ctr-common-1-cert.der and ctr-common-1-key.der (trimmed to the DER length)
into the identity folder, which Git ignores. Nothing of it goes into the program or the repository.

    python tools/extract_clcert.py [--cfa system_dumps/system_data/0004001b00010002.cfa]
        [--keys %APPDATA%/AzaharPlus/sysdata/aes_keys.txt] [--out system_dumps/identity]
"""
import argparse
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ncch_crypto  # noqa: E402

MEDIA_UNIT = 0x200


def romfs_files(romfs):
    """{name: bytes} of the root directory of an IVFC RomFS (the level-3 partition)."""
    if romfs[:4] != b'IVFC':
        raise ValueError('not an IVFC RomFS')
    level3_size = struct.unpack_from('<I', romfs, 0x08)[0]  # master hash size
    block = 1 << struct.unpack_from('<I', romfs, 0x4C)[0]
    offset = (0x60 + level3_size + block - 1) // block * block
    level3 = romfs[offset:]
    header = struct.unpack_from('<10I', level3, 0)
    file_meta, file_meta_size, data_offset = header[7], header[8], header[9]
    files = {}
    at = 0
    while at < file_meta_size:
        _parent, _sibling, data, size, _hash_next, name_size = struct.unpack_from('<IIQQII', level3, file_meta + at)
        name = level3[file_meta + at + 0x20:file_meta + at + 0x20 + name_size].decode('utf-16-le')
        files[name] = level3[data_offset + data:data_offset + data + size]
        at += 0x20 + (name_size + 3) // 4 * 4
    return files


def der_length(data):
    if data[0] != 0x30:
        raise ValueError('not DER')
    if data[1] < 0x80:
        return 2 + data[1]
    count = data[1] & 0x7F
    return 2 + count + int.from_bytes(data[2:2 + count], 'big')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--cfa', default='system_dumps/system_data/0004001b00010002.cfa')
    parser.add_argument('--keys', default=os.path.expandvars('%APPDATA%/AzaharPlus/sysdata/aes_keys.txt'))
    parser.add_argument('--out', default='system_dumps/identity')
    args = parser.parse_args()

    text = open(args.keys, encoding='utf-8', errors='replace').read()
    match = re.search(r'slot0x0DKeyN\s*=\s*([0-9A-Fa-f]{32})', text)
    if not match:
        print(f'{args.keys}: no slot0x0DKeyN')
        return 1
    aes = ncch_crypto.Aes(bytes.fromhex(match.group(1)))

    cfa = open(args.cfa, 'rb').read()
    if cfa[0x100:0x104] != b'NCCH':
        print(f'{args.cfa}: not an NCCH')
        return 1
    if ncch_crypto.is_encrypted(cfa[:0x200]):
        print(f'{args.cfa}: still encrypted (tools/extract_system_data.py writes it decrypted)')
        return 1
    romfs_offset, romfs_size = struct.unpack_from('<II', cfa, 0x1B0)
    files = romfs_files(cfa[romfs_offset * MEDIA_UNIT:(romfs_offset + romfs_size) * MEDIA_UNIT])

    os.makedirs(args.out, exist_ok=True)
    for name in ('ctr-common-1-cert', 'ctr-common-1-key'):
        data = files.get(name + '.bin')
        if data is None:
            print(f'no {name}.bin in the RomFS ({", ".join(files)})')
            return 1
        plain = aes.cbc_decrypt(data[16:], data[:16])
        plain = plain[0] if isinstance(plain, tuple) else plain
        plain = plain[:der_length(plain)]
        path = os.path.join(args.out, name + '.der')
        open(path, 'wb').write(plain)
        print(f'{path}: {len(plain)} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main())
