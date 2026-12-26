"""Builds the console's device certificate (CTCert, 0x180 bytes) from its decrypted OTP
(tools/decrypt_otp.py: system_dumps/identity/otp.bin) and checks Nintendo's signature on it with the
ECC public key in the user's aes_keys.txt (rootPublicXY). The act module sends it to Nintendo's account
server as X-Nintendo-Device-Cert. Writes ctcert.bin next to the OTP; prints only whether it checks out.

OTP (decrypted): 0x00 magic 0xDEADB00F, 0x04 device id (u32), 0x18 CTCert version, 0x19 issuer type
(0 retail), 0x1A manufacturing date, 0x20 expiry (u32), 0x24 private key (0x20 bytes, sect233r1),
0x44 signature (r and s, 30 bytes each). The certificate: signature type 0x00010005 (ECDSA, SHA-256),
the signature padded to 0x7C, issuer, key type 2 (ECC), name "CT<device id>-<issuer type>", expiry,
public key (x, y), padding; the signature covers 0x80-0x180.

    python tools/ctcert.py [system_dumps/identity/otp.bin] [--keys aes_keys.txt]
"""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ncch_crypto import DEFAULT_KEYS, Keys  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent

# sect233r1 (SEC 2): y^2 + xy = x^3 + x^2 + b over GF(2^233), reduction x^233 + x^74 + 1
M = 233
POLY = (1 << 233) | (1 << 74) | 1
B = 0x066647EDE6C332C7F8C0923BB58213B333B20E9CE4281FE115F7D8F90AD
G = (0x0FAC9DFCBAC8313BB2139F1BB755FEF65BC391F8B36F8F8EB7371FD558B,
     0x1006A08A41903350678E58528BEBF8A0BEFF867A7CA36716F7E01F81052)
N = 0x1000000000000000000000000000013E974E72F8A6922031D2603CFE0D7


def fmul(a, b):
    r = 0
    while b:
        if b & 1:
            r ^= a
        b >>= 1
        a <<= 1
        if a >> M:
            a ^= POLY
    return r


def finv(a):
    # a^(2^233 - 2)
    r, e = 1, (1 << M) - 2
    while e:
        if e & 1:
            r = fmul(r, a)
        a = fmul(a, a)
        e >>= 1
    return r


def add(p, q):
    if p is None:
        return q
    if q is None:
        return p
    (x1, y1), (x2, y2) = p, q
    if x1 == x2:
        if y1 ^ y2 == x1 or x1 == 0 and y1 != y2:
            return None
        if y1 != y2:
            return None
        lam = x1 ^ fmul(y1, finv(x1))
        x3 = fmul(lam, lam) ^ lam ^ 1
        return x3, fmul(x1, x1) ^ fmul(lam ^ 1, x3)
    lam = fmul(y1 ^ y2, finv(x1 ^ x2))
    x3 = fmul(lam, lam) ^ lam ^ x1 ^ x2 ^ 1
    return x3, fmul(lam, x1 ^ x3) ^ x3 ^ y1


def mul(k, p):
    r = None
    while k:
        if k & 1:
            r = add(r, p)
        p = add(p, p)
        k >>= 1
    return r


def on_curve(p):
    x, y = p
    return fmul(y, y) ^ fmul(x, y) == fmul(fmul(x, x), x) ^ fmul(x, x) ^ B


def verify(public, digest, r, s):
    if not (0 < r < N and 0 < s < N):
        return False
    e = int.from_bytes(digest, 'big') >> (256 - N.bit_length())
    w = pow(s, -1, N)
    point = add(mul(e * w % N, G), mul(r * w % N, public))
    return point is not None and point[0] % N == r


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('otp', type=Path, nargs='?', default=ROOT / 'system_dumps/identity/otp.bin')
    ap.add_argument('--keys', type=Path, default=DEFAULT_KEYS)
    a = ap.parse_args()
    assert on_curve(G) and mul(N, G) is None, 'sect233r1 constants'
    otp = a.otp.read_bytes()
    if len(otp) < 0x100 or struct.unpack_from('<I', otp, 0)[0] != 0xDEADB00F:
        sys.exit(f'{a.otp}: not a decrypted OTP (tools/decrypt_otp.py)')
    device_id = struct.unpack_from('<I', otp, 4)[0]
    issuer_type = otp[0x19]
    expiry = struct.unpack_from('<I', otp, 0x20)[0]
    private = int.from_bytes(otp[0x24:0x44], 'big')
    signature = otp[0x44:0x80]
    public = mul(private, G)
    root_xy = Keys.load(a.keys).get('rootPublicXY')
    root = (int.from_bytes(root_xy[:30], 'big'), int.from_bytes(root_xy[30:60], 'big'))
    issuers = ['Nintendo CA - G3_NintendoCTR2prod', 'Nintendo CA - G3_NintendoCTR2dev']
    names = [f'CT{device_id:08X}-{issuer_type:02X}', f'CT{device_id:08X}-{otp[0x18]:02X}']
    for issuer in issuers:
        for name in names:
            cert = bytearray(0x180)
            struct.pack_into('>I', cert, 0, 0x00010005)
            cert[4:0x40] = signature
            cert[0x80:0x80 + len(issuer)] = issuer.encode()
            struct.pack_into('>I', cert, 0xC0, 2)
            cert[0xC4:0xC4 + len(name)] = name.encode()
            struct.pack_into('>I', cert, 0x104, expiry)
            cert[0x108:0x126] = public[0].to_bytes(30, 'big')
            cert[0x126:0x144] = public[1].to_bytes(30, 'big')
            r = int.from_bytes(signature[:30], 'big')
            s = int.from_bytes(signature[30:], 'big')
            if verify(root, hashlib.sha256(cert[0x80:]).digest(), r, s):
                out = a.otp.with_name('ctcert.bin')
                out.write_bytes(bytes(cert))
                print(f'the certificate checks out with Nintendo\'s key ({"retail" if issuer.endswith("prod") else "dev"})')
                print(f'written: {out}')
                return
    sys.exit('the signature does not check out: the OTP may be damaged or the layout differs')


if __name__ == '__main__':
    main()
