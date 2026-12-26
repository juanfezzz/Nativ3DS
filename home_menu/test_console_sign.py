"""Checks home_menu/console_sign.h without the network: a made-up console key signs, and
tools/ctcert.py's verifier must accept the certificate and the message.

    python home_menu/test_console_sign.py [rounds]
"""
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import ctcert  # noqa: E402
from ctcert import G, N, POLY, fmul, mul, verify  # noqa: E402


def fast_inverse(a):  # extended Euclid: ctcert's a^(2^233 - 2) takes minutes over these rounds
    u, v, g, h = a, POLY, 1, 0
    while u != 1:
        j = u.bit_length() - v.bit_length()
        if j < 0:
            u, v, g, h, j = v, u, h, g, -j
        u ^= v << j
        g ^= h << j
    return g


assert fmul(fast_inverse(G[0]), G[0]) == 1
ctcert.finv = fast_inverse

MAIN = r'''
#include "console_sign.h"
int main(int argc, char **argv) {
    std::vector<uint8_t> otp(256), device(0x180);
    FILE *f = fopen(argv[1], "rb");
    fread(otp.data(), 1, 256, f), fread(device.data(), 1, 0x180, f), fclose(f);
    const auto s = console_sign::sign_as(0x0004013000002c02, otp, device, "<Challenge>123456789</Challenge>");
    if (!s) return 1;
    for (uint8_t b : s->certificate) printf("%02x", b);
    for (uint8_t b : s->signature) printf("%02x", b);
}
'''


def point(b):
    return int.from_bytes(b[:30], 'big'), int.from_bytes(b[30:60], 'big')


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / 'main.cpp').write_text(MAIN)
        exe = d / 'sign.exe'
        cxx = ROOT / 'build/p/llvm/bin/clang++.exe'
        subprocess.run([cxx, '-std=c++20', '-O2', '-D_WIN32_WINNT=0x0A00', '-static', '-I', ROOT / 'home_menu', d / 'main.cpp', '-o', exe, '-lbcrypt'], check=True)
        for i in range(rounds):
            # a console's own key takes the 32 bytes and can be above the order
            key = int.from_bytes(os.urandom(32 if i % 2 else 29), 'big') | 1
            device = bytearray(0x180)
            device[0x80:0x80 + 34] = b'Nintendo CA - G3_NintendoCTR2prod\0'
            device[0xC4:0xC4 + 13] = b'CT01234567-00'
            (d / 'in').write_bytes(b'\0' * 0x24 + key.to_bytes(32, 'big') + b'\0' * (256 - 0x44) + device)
            out = bytes.fromhex(subprocess.run([exe, d / 'in'], check=True, capture_output=True, text=True).stdout)
            cert, sig = out[:0x180], out[0x180:]
            assert cert[0x80:0xC0].rstrip(b'\0') == b'Nintendo CA - G3_NintendoCTR2prod-CT01234567-00'
            assert verify(mul(key % N, G), hashlib.sha256(cert[0x80:]).digest(), *point(cert[4:0x40])), 'certificate'
            assert verify(point(cert[0x108:0x144]), hashlib.sha256(b'<Challenge>123456789</Challenge>').digest(), *point(sig)), 'message'
            assert not verify(point(cert[0x108:0x144]), hashlib.sha256(b'other').digest(), *point(sig)), 'any message passes'
    print(f'{rounds} of {rounds} certificates and signatures check out')


if __name__ == '__main__':
    main()
