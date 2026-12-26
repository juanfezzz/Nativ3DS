"""Decrypts the console's OTP (GodMode9's [M:]/otp.mem, 0x100 bytes as the chip holds it) with the
user's own otpKey/otpIV (the emulator's aes_keys.txt) and writes otp.bin next to it. It prints only
whether it checks out (magic 0xDEADB00F and the SHA-256 at 0xE0), never its contents: it holds the
console's device certificate (CTCert) and its private key, which the act module sends to Nintendo's
account server.

    python tools/decrypt_otp.py [system_dumps/identity/otp.mem] [--keys aes_keys.txt]
"""
import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ncch_crypto import DEFAULT_KEYS, Aes, Keys, sha256  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
MAGIC = 0xDEADB00F


def valid(otp):
    return len(otp) == 0x100 and struct.unpack_from('<I', otp, 0)[0] == MAGIC and sha256(otp[:0xE0]) == otp[0xE0:]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('otp', type=Path, nargs='?', default=ROOT / 'system_dumps/identity/otp.mem')
    ap.add_argument('--keys', type=Path, default=DEFAULT_KEYS)
    a = ap.parse_args()
    data = a.otp.read_bytes()[:0x100]
    if len(data) != 0x100:
        sys.exit(f'{a.otp}: {len(data)} bytes, an OTP has 256')
    out = a.otp.with_name('otp.bin')
    if valid(data):
        print(f'{a.otp}: already decrypted')
    else:
        keys = Keys.load(a.keys)
        data, _ = Aes(keys.get('otpKey')).cbc_decrypt(data, keys.get('otpIV'))
        if struct.unpack_from('<I', data, 0)[0] != MAGIC:
            sys.exit(f'{a.otp}: does not decrypt with these keys (wrong magic)')
        if valid(data):
            print(f'{a.otp}: decrypted, magic and SHA-256 check out')
        else:  # the certificate in it is what matters: tools/ctcert.py checks Nintendo's signature on it
            print(f'{a.otp}: decrypted (magic right; the SHA-256 at 0xE0 does not match)')
    out.write_bytes(data)
    print(f'written: {out}')


if __name__ == '__main__':
    main()
