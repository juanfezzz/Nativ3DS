"""Decrypts what the console keeps encrypted (NCCHs, CIA contents and tickets) with the user's own keys
(an emulator's aes_keys.txt), so the HOME Menu can read them. Windows only: AES and SHA-256
come from the system's CNG (bcrypt.dll), with no Python packages.

NCCH (3dbrew, "NCCH"):
- key: the hardware scrambler, NormalKey = ROL128((ROL128(KeyX, 2) ^ KeyY) + C, 87), KeyY = the first
  16 bytes of the NCCH's signature; KeyX of slot 0x2C for the ExHeader, the ExeFS header and its
  files but .code; .code and the RomFS use the secondary slot the header names (0x25, 0x18, 0x1B).
  With a seed (flag 0x20, newer eShop titles) the secondary KeyY is SHA-256(KeyY + seed)[:16]; the
  seeds come from the emulator's seeddb.bin
- AES-CTR, counter per section: versions 0 and 2, the partition ID big-endian + the section (1
  ExHeader, 2 ExeFS, 3 RomFS); version 1, the partition ID as stored + the byte offset
CIA (3dbrew, "CIA", "Ticket"): the title key in the ticket, AES-CBC with slot 0x3D (KeyY = common
key N, the ticket's index; IV = the title ID + zeros); each encrypted content AES-CBC with the
title key (IV = the content index, big-endian, + zeros).

Large files are processed in pieces, in place.
"""
import ctypes
import io
import os
import struct
from pathlib import Path

DEFAULT_KEYS = Path(os.environ.get('APPDATA', '')) / 'AzaharPlus/sysdata/aes_keys.txt'
DEFAULT_SEEDS = Path(os.environ.get('APPDATA', '')) / 'AzaharPlus/sysdata/seeddb.bin'
MEDIA = 0x200
SECONDARY = {0x00: 0x2C, 0x01: 0x25, 0x0A: 0x18, 0x0B: 0x1B}  # flags[3] -> key slot
PIECE = 16 << 20
_bcrypt = None


def _cng():
    global _bcrypt
    if _bcrypt is None:
        _bcrypt = ctypes.WinDLL('bcrypt')
    return _bcrypt


def _check(status):
    if status:
        raise OSError(f'CNG failed: {status & 0xFFFFFFFF:#x}')


def sha256(data):
    out = ctypes.create_string_buffer(32)
    _check(_cng().BCryptHash(ctypes.c_void_p(0x41), None, 0, ctypes.c_char_p(bytes(data)), len(data),
                             out, 32))  # BCRYPT_SHA256_ALG_HANDLE
    return out.raw


class Keys:
    def __init__(self, values, seeds=None):
        self.values = values
        self.seeds = seeds or {}

    @classmethod
    def load(cls, path=DEFAULT_KEYS, seeds=DEFAULT_SEEDS):
        values = {}
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            line = line.strip()
            if not line or line[0] in '#:' or '=' not in line:
                continue
            name, value = (s.strip() for s in line.split('=', 1))
            try:
                values[name.lower()] = bytes.fromhex(value)
            except ValueError:
                pass
        found = {}
        if seeds and Path(seeds).is_file():  # count, 12 bytes, then (title id, seed, 8 bytes) each
            d = Path(seeds).read_bytes()
            count = struct.unpack_from('<I', d, 0)[0]
            for i in range(count):
                at = 0x10 + i * 0x20
                if at + 0x18 > len(d):
                    break
                found[struct.unpack_from('<Q', d, at)[0]] = d[at + 8:at + 0x18]
        return cls(values, found)

    def get(self, name):
        k = self.values.get(name.lower())
        if not k:
            raise KeyError(f'aes_keys.txt has no {name}')
        return k

    def key_x(self, slot):
        return self.get(f'slot0x{slot:02X}KeyX')

    def generator(self):
        return self.get('generatorConstant')

    def normal(self, slot, key_y):
        return scramble(self.key_x(slot), key_y, self.generator())


def _rol(x, n):
    return ((x << n) | (x >> (128 - n))) & ((1 << 128) - 1)


def scramble(key_x, key_y, constant):
    x, y, c = (int.from_bytes(b, 'big') for b in (key_x, key_y, constant))
    return _rol((_rol(x, 2) ^ y) + c & ((1 << 128) - 1), 87).to_bytes(16, 'big')


def _xor(a, b):
    return (int.from_bytes(a, 'little') ^ int.from_bytes(b, 'little')).to_bytes(len(a), 'little')


class Aes:
    """AES-128-ECB from CNG; CTR and CBC are made from it."""

    def __init__(self, key):
        b = _cng()
        self.alg = ctypes.c_void_p()
        self.key = ctypes.c_void_p()
        _check(b.BCryptOpenAlgorithmProvider(ctypes.byref(self.alg), ctypes.c_wchar_p('AES'), None, 0))
        mode = ctypes.create_unicode_buffer('ChainingModeECB')
        _check(b.BCryptSetProperty(self.alg, ctypes.c_wchar_p('ChainingMode'), mode, ctypes.sizeof(mode), 0))
        _check(b.BCryptGenerateSymmetricKey(self.alg, ctypes.byref(self.key), None, 0,
                                            ctypes.c_char_p(bytes(key)), len(key), 0))

    def _run(self, function, data):
        out = ctypes.create_string_buffer(len(data))
        done = ctypes.c_ulong()
        _check(function(self.key, ctypes.c_char_p(bytes(data)), len(data), None, None, 0, out, len(data),
                        ctypes.byref(done), 0))
        return out.raw

    def ecb(self, data):
        return self._run(_cng().BCryptEncrypt, data)

    def ecb_decrypt(self, data):
        return self._run(_cng().BCryptDecrypt, data)

    def __del__(self):
        if _bcrypt:
            if self.key:
                _bcrypt.BCryptDestroyKey(self.key)
            if self.alg:
                _bcrypt.BCryptCloseAlgorithmProvider(self.alg, 0)

    def ctr(self, data, counter, block=0):
        """data XOR the keystream from counter (a 16-byte big-endian number) + block."""
        out = bytearray(len(data))
        start = int.from_bytes(counter, 'big') + block
        chunk = 1 << 20
        for pos in range(0, len(data), chunk):
            piece = data[pos:pos + chunk]
            n = (len(piece) + 15) // 16
            first = start + pos // 16
            blocks = b''.join(((first + i) & ((1 << 128) - 1)).to_bytes(16, 'big') for i in range(n))
            out[pos:pos + len(piece)] = _xor(piece, self.ecb(blocks)[:len(piece)])
        return bytes(out)

    def cbc_decrypt(self, data, iv):
        """(plain text, the IV for what follows); data is a whole number of blocks."""
        if not data:
            return b'', iv
        return _xor(self.ecb_decrypt(data), iv + data[:-16]), data[-16:]


def _ctr_region(f, aes, offset, size, counter, block=0):
    """Decrypts size bytes at offset of the file f in place, keystream from counter + block."""
    done = 0
    while done < size:
        n = min(PIECE, size - done)
        f.seek(offset + done)
        data = f.read(n)
        f.seek(offset + done)
        f.write(aes.ctr(data, counter, block + done // 16))
        done += n


def is_encrypted(header):
    return not header[0x18F] & 0x04


def decrypt_ncch_file(f, keys, base=0):
    """Decrypts in place the NCCH at `base` of the file f (opened r+b). False if it wasn't encrypted."""
    f.seek(base)
    header = f.read(0x200)
    if header[0x100:0x104] != b'NCCH':
        raise ValueError('not an NCCH')
    if not is_encrypted(header):
        return False
    flags = header[0x188:0x190]
    if flags[7] & 0x01:
        raise ValueError('fixed-key NCCH (development titles) not handled')
    if flags[3] not in SECONDARY:
        raise ValueError(f'unknown crypto method {flags[3]:#x}')
    key_y = header[0:16]
    secondary_y = key_y
    if flags[7] & 0x20:  # seed
        program = struct.unpack_from('<Q', header, 0x118)[0]
        seed = keys.seeds.get(program)
        if not seed:
            raise ValueError(f'no seed for {program:016x} in seeddb.bin')
        if sha256(seed + header[0x118:0x120])[:4] != header[0x114:0x118]:
            raise ValueError(f'the seed for {program:016x} does not match')
        secondary_y = sha256(key_y + seed)[:16]
    primary = Aes(keys.normal(0x2C, key_y))
    secondary = Aes(keys.normal(SECONDARY[flags[3]], secondary_y))
    version = struct.unpack_from('<H', header, 0x112)[0]
    partition = header[0x108:0x110]

    def counter(section, offset):
        if version == 1:
            return partition + offset.to_bytes(8, 'big')
        return partition[::-1] + bytes([section]) + bytes(7)

    if struct.unpack_from('<I', header, 0x180)[0]:  # the ExHeader with its access descriptor: 0x800 bytes
        _ctr_region(f, primary, base + 0x200, 0x800, counter(1, 0x200))
    exefs_off, exefs_size = (v * MEDIA for v in struct.unpack_from('<II', header, 0x1A0))
    if exefs_size:
        f.seek(base + exefs_off)
        original = f.read(exefs_size)
        base_counter = counter(2, exefs_off)
        plain = bytearray(primary.ctr(original, base_counter))
        if SECONDARY[flags[3]] != 0x2C or flags[7] & 0x20:
            for i in range(10):
                name, off, size = struct.unpack_from('<8sII', plain, i * 16)
                if name.rstrip(b'\0') != b'.code' or not size:
                    continue
                start = 0x200 + off  # the keystream goes on from the ExeFS's start
                plain[start:start + size] = secondary.ctr(original[start:start + size], base_counter, start // 16)
        f.seek(base + exefs_off)
        f.write(plain)
    romfs_off, romfs_size = (v * MEDIA for v in struct.unpack_from('<II', header, 0x1B0))
    if romfs_size:
        _ctr_region(f, secondary, base + romfs_off, romfs_size, counter(3, romfs_off))
    f.seek(base + 0x188 + 3)
    f.write(b'\0')
    f.seek(base + 0x188 + 7)
    f.write(bytes([(flags[7] & ~0x21) | 0x04]))
    return True


def decrypt_ncch(data, keys):
    """The NCCH in data (bytes) decrypted, with its flags saying NoCrypto. Unchanged if not encrypted."""
    f = io.BytesIO(bytes(data))
    decrypt_ncch_file(f, keys)
    return f.getvalue()


def title_key(ticket, keys):
    """The decrypted title key of a ticket (the whole ticket, with its signature)."""
    sig = struct.unpack_from('>I', ticket, 0)[0]
    body = 4 + {0x10003: 0x23C, 0x10004: 0x13C, 0x10005: 0x7C}[sig]
    encrypted = ticket[body + 0x7F:body + 0x8F]
    title = ticket[body + 0x9C:body + 0xA4]
    index = ticket[body + 0xB1]
    aes = Aes(keys.normal(0x3D, keys.get(f'common{index}')))
    return aes.cbc_decrypt(encrypted, title + bytes(8))[0]
