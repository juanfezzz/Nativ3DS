#!/usr/bin/env python3
"""What a 3DS shows when HOME is pressed in a DS game: its own window, buttons and words, taken from the user's
TWL_FIRM (title 0004013800000102, the system that runs DS games) and written as pictures at 4x for DSGame.dll;
and its sounds (ds_dialog_sounds.py).

    make_ds_dialog.py <firm.bin> <folder>

The layout is DsDlg_A_D_02 (BCLYT). Its materials' blending stages are worked out here, once; the words are
drawn with the small fonts of the same firmware, one language each."""
import os
import struct
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ds_dialog_sounds import sounds  # noqa: E402

K = 4  # pixels per 3DS pixel
LANGUAGES = [6, 8, 1, 2, 3, 4, 9, 10, 5, 0, 7, 11, 1, 2, 9, 5]  # of the firmware's messages, in order (cfg's numbers)


def lz_backwards(code):
    end, extra = struct.unpack_from('<2I', code, len(code) - 8)
    out = bytearray(code) + bytearray(extra)
    src, limit, dst = len(code) - (end >> 24), len(code) - (end & 0xFFFFFF), len(out)
    while src > limit:
        src -= 1
        flags = out[src]
        for bit in range(8):
            if src <= limit:
                break
            if flags & (0x80 >> bit):
                src -= 2
                v = out[src] | out[src + 1] << 8
                back = (v & 0xFFF) + 3
                for _ in range((v >> 12) + 3):
                    dst -= 1
                    out[dst] = out[dst + back]
            else:
                src, dst = src - 1, dst - 1
                out[dst] = out[src]
    return bytes(out)


def twl_bg(firm):
    if firm[:4] != b'FIRM':
        sys.exit('not a FIRM')
    offset, _, size, _ = struct.unpack_from('<4I', firm, 0x40)
    ncch = firm[offset:offset + size]
    if ncch[0x100:0x104] != b'NCCH' or ncch[0x200:0x205] != b'TwlBg':
        sys.exit("TwlBg isn't where TWL_FIRM has it")
    exefs = struct.unpack_from('<I', ncch, 0x1A0)[0] * 0x200
    at, length = struct.unpack_from('<2I', ncch, exefs + 8)
    code = ncch[exefs + 0x200 + at:exefs + 0x200 + at + length]
    return lz_backwards(code) if ncch[0x20D] & 1 else code


def darc(code, wanted):
    p = -1
    while (p := code.find(b'darc\xff\xfe', p + 1)) >= 0:
        a = code[p:p + struct.unpack_from('<I', code, p + 12)[0]]
        table = struct.unpack_from('<I', a, 0x10)[0]
        count = struct.unpack_from('<I', a, table + 8)[0]
        files = {}
        for i in range(count):
            name, off, size = struct.unpack_from('<3I', a, table + 12 * i)
            q = e = table + 12 * count + (name & 0xFFFFFF)
            while a[e:e + 2] != b'\0\0':
                e += 2
            files[a[q:e].decode('utf-16le')] = a[off:off + size]
        if wanted in files:
            return files
    sys.exit(f"{wanted} isn't in this firmware")


def messages(code):
    p = -1
    while (p := code.find(b'MsgStdBn\xff\xfe', p + 1)) >= 0:
        b, at, labels, texts = code[p:], 0x20, {}, []
        for _ in range(struct.unpack_from('<H', b, 14)[0]):
            size, q = struct.unpack_from('<I', b, at + 4)[0], at + 16
            n = struct.unpack_from('<I', b, q)[0]
            if b[at:at + 4] == b'LBL1':
                for k in range(n):
                    count, r = struct.unpack_from('<2I', b, q + 4 + 8 * k)
                    r += q
                    for _ in range(count):
                        end = r + 1 + b[r]
                        labels[b[r + 1:end].decode()] = struct.unpack_from('<I', b, end)[0]
                        r = end + 4
            elif b[at:at + 4] == b'TXT2':
                offs = [struct.unpack_from('<I', b, q + 4 + 4 * k)[0] for k in range(n)] + [size]
                texts = [b[q + offs[k]:q + offs[k + 1]].decode('utf-16le').split('\0')[0] for k in range(n)]
            at = (at + 16 + size + 15) & ~15
        if 'dlg_home' in labels:
            yield {k: texts[v] for k, v in labels.items()}


def morton(i):
    return (i & 1) | (i >> 1 & 2) | (i >> 2 & 4), (i >> 1 & 1) | (i >> 2 & 2) | (i >> 3 & 4)


class Texture:
    """Channels 0..1: L (brightness) and A."""
    def __init__(self, clim):
        i = clim.rfind(b'imag')
        self.w, self.h, fmt = struct.unpack_from('<2HI', clim, i + 8)
        self.l, self.a = [1.0] * (self.w * self.h), [0.0] * (self.w * self.h)
        for n in range(self.w * self.h):
            x, y = morton(n & 63)
            t = n >> 6
            at = (t // (self.w // 8) * 8 + y) * self.w + t % (self.w // 8) * 8 + x
            if fmt == 1:  # A8
                self.a[at] = clim[n] / 255
            elif fmt == 3:  # LA8
                self.a[at], self.l[at] = clim[2 * n] / 255, clim[2 * n + 1] / 255
            else:
                sys.exit(f'texture format {fmt}')

    @staticmethod
    def wrap(i, n, how):
        if how == 1:
            return i % n
        if how == 2:
            i %= 2 * n
            return i if i < n else 2 * n - 1 - i
        return min(max(i, 0), n - 1)

    def at(self, u, v, ws=0, wt=0):
        x, y = u * self.w - 0.5, v * self.h - 0.5
        ix, iy = int(x // 1), int(y // 1)
        fx, fy = x - ix, y - iy
        l = a = 0.0
        for dy, ky in ((0, 1 - fy), (1, fy)):
            row = self.wrap(iy + dy, self.h, wt) * self.w
            for dx, kx in ((0, 1 - fx), (1, fx)):
                if k := kx * ky:
                    i = row + self.wrap(ix + dx, self.w, ws)
                    l, a = l + self.l[i] * k, a + self.a[i] * k
        return l, a


def clamp(v):
    return min(max(v, 0.0), 1.0)


def png(path, w, h, rgba):
    raw = b''.join(b'\0' + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', w, h, 8, 6, 0, 0, 0)) +
                     chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def picture(path, w, h, pixel):
    """w x h 3DS pixels; pixel(fx, fy) -> r, g, b, a of 0..1."""
    out = bytearray()
    for y in range(h * K):
        for x in range(w * K):
            out += bytes(int(clamp(c) * 255 + 0.5) for c in pixel((x + 0.5) / (w * K), (y + 0.5) / (h * K)))
    png(path, w * K, h * K, out)


class Font:
    def __init__(self, d):
        finf = struct.unpack_from('<H', d, 6)[0]
        self.d, self.feed = d, d[finf + 9]
        glyphs, widths, maps = (struct.unpack_from('<I', d, finf + 0x10 + 4 * k)[0] for k in range(3))
        self.height, self.width, self.ascent = d[finf + 0x1C], d[finf + 0x1D], d[finf + 0x1E]
        self.cw, self.ch, self.baseline = d[glyphs], d[glyphs + 1], d[glyphs + 2]
        self.size, _, self.format, self.cols, self.rows, self.sw, self.sh, self.data = struct.unpack_from('<I6HI', d, glyphs + 4)
        self.index, self.widths = {}, {}
        while widths:
            first, last, following = struct.unpack_from('<2HI', d, widths)
            for i in range(first, last + 1):
                self.widths[i] = struct.unpack_from('<b2B', d, widths + 8 + 3 * (i - first))
            widths = following
        while maps:
            begin, end, method, _, following = struct.unpack_from('<4HI', d, maps)
            body = maps + 12
            if method == 0:
                first = struct.unpack_from('<H', d, body)[0]
                self.index.update((c, first + c - begin) for c in range(begin, end + 1))
            elif method == 1:
                for c in range(begin, end + 1):
                    if (i := struct.unpack_from('<H', d, body + 2 * (c - begin))[0]) != 0xFFFF:
                        self.index[c] = i
            else:
                self.index.update(struct.unpack_from('<2H', d, body + 2 + 4 * k) for k in range(struct.unpack_from('<H', d, body)[0]))
            maps = following

    def texel(self, sheet, x, y):  # A4
        n = ((y >> 3) * (self.sw >> 3) + (x >> 3)) * 64
        n += (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2 | (y & 4) << 3
        b = self.d[self.data + sheet * self.size + n // 2]
        return (b >> 4 if n & 1 else b & 15) / 15

    def draw(self, path, text, w, h, size_x, size_y, spacing, vertical):
        """Centred lines, white with their coverage in alpha."""
        sx, sy, W, H = size_x / self.width, size_y / self.height, w * K, h * K
        cover = [0.0] * (W * H)
        lines = text.split('\n')
        step = self.feed * sy + spacing
        top = {0: 0.0, 1: (h - step * len(lines) + spacing) / 2, 2: h - step * len(lines) + spacing}[vertical]
        for n, line in enumerate(lines):
            glyphs = [self.index[ord(c)] for c in line]
            x = (w - sum(self.widths[g][2] for g in glyphs) * sx) / 2
            y = top + n * step + (self.ascent - self.baseline) * sy
            for g in glyphs:
                left, _, advance = self.widths[g]
                per = self.cols * self.rows
                cx, cy = g % per % self.cols * (self.cw + 1) + 1, g % per // self.cols * (self.ch + 1) + 1
                x0 = x + left * sx
                for py in range(max(0, int(y * K)), min(H, int((y + self.ch * sy) * K) + 1)):
                    v = ((py + 0.5) / K - y) / sy - 0.5
                    iy = int(v // 1)
                    for px in range(max(0, int(x0 * K)), min(W, int((x0 + self.cw * sx) * K) + 1)):
                        u = ((px + 0.5) / K - x0) / sx - 0.5
                        ix = int(u // 1)
                        a = 0.0
                        for dy, ky in ((0, 1 - (v - iy)), (1, v - iy)):
                            for dx, kx in ((0, 1 - (u - ix)), (1, u - ix)):
                                if 0 <= ix + dx < self.cw and 0 <= iy + dy < self.ch and kx * ky:
                                    a += self.texel(g // per, cx + ix + dx, cy + iy + dy) * kx * ky
                        a = clamp((a - 0.5) * 2.2 + 0.5)  # enlarged: an outline, not a blur
                        cover[py * W + px] = max(cover[py * W + px], a)
                x += advance * sx
        png(path, W, H, b''.join(b'\xff\xff\xff' + bytes([int(a * 255 + 0.5)]) for a in cover))


def make(firm, folder, job):
    """One job of main's: 'sounds', 'window', 'buttons' or a message's number."""
    code, out = twl_bg(Path(firm).read_bytes()), Path(folder)
    if isinstance(job, int):
        return words_of(code, out, job)
    if job == 'sounds':
        return sounds(code, out)
    files = darc(code, 'DsDlg_A_D_02.bclyt')
    tex = {n: Texture(files[n + '.bclim']) for n in ('DlgBtnL_00', 'DlgBtnL_01', 'DlgBtnLine', 'DlgWndw_00', 'DlgWndwLine_8')}

    def window(fx, fy):  # P_WndwL_00 and P_WndwR_00, its mirror
        half = fx * 2 if fx < 0.5 else 2 - fx * 2
        line = tex['DlgWndwLine_8'].at(0, 25 * fy, 0, 1)[1]
        l, a = tex['DlgWndw_00'].at(0.125 + 4.375 * half, 1.781 - 1.562 * fy, 0, 2)
        shade = clamp(line - (1 - a))
        rgb = 0xF0 / 255 * shade + (1 - shade)
        return rgb, rgb, rgb, clamp(l - (1 - 0xDC / 255) * a)
    if job == 'window':
        return picture(out / 'window.png', 280, 200, window)

    # a button's half, 140 wide: 32 with the texture, the rest its last column; its white colour in each state
    for state, (red, green, blue, gloss) in {'idle': (255, 80, 220, 160), 'held': (80, 255, 130, 160), 'chosen': (80, 255, 255, 0)}.items():
        def button(fx, fy):
            u = min(fx * 140 / 32, 1)
            shape, (l, a) = tex['DlgBtnL_00'].at(u, fy)[1], tex['DlgBtnL_01'].at(u, fy)
            shine, much = (red * l + green * (1 - l)) / 255, a * gloss / 255
            alpha = clamp(a * 0x50 / 255 + shape)
            return *(blue / 255 * (1 + (c / 255 - 1) * fy) * (1 - much) + shine * much for c in (0xEB, 0xF5, 0xFF)), alpha
        picture(out / f'button-{state}.png', 140, 40, button)

    def line(fx, fy):
        l, a = tex['DlgBtnLine'].at(-17 + 35 * fx, 5.25 * fy)
        grey = (0x8C + (255 - 0x8C) * l) / 255
        return grey, grey, grey, a
    picture(out / 'line.png', 280, 42, line)


def words_of(code, out, number):
    language, words = LANGUAGES[number], list(messages(code))[number]
    needed = {ord(c) for k, t in words.items() if k.startswith('dlg') for c in t if c != '\n'}
    p = -1
    while (p := code.find(b'CFNT\xff\xfe', p + 1)) >= 0:
        font = Font(code[p:p + struct.unpack_from('<I', code, p + 12)[0]])
        if needed <= font.index.keys():
            break
    else:
        return print(f'language {language}: no font has its letters')
    for name, w, h, sx, sy, spacing, vertical in (('dlg00', 264, 82, 17.5, 21, 1, 2), ('dlg01', 264, 62, 14.875, 17.85, 1, 0),
                                                   ('dlg_cancel', 124, 25, 18.75, 22.5, 0, 1), ('dlg_home', 124, 25, 18.75, 22.5, 0, 1)):
        font.draw(out / f'{language}-{name}.png', words[name], w, h, sx, sy, spacing, vertical)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    Path(sys.argv[2]).mkdir(parents=True, exist_ok=True)
    # a language of two regions is made once, from the second (America's)
    last = {language: n for n, language in enumerate(LANGUAGES)}
    with ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        for job in [pool.submit(make, sys.argv[1], sys.argv[2], j) for j in ['sounds', 'window', 'buttons', *last.values()]]:
            job.result()
    print(f"the DS system's dialog is in {sys.argv[2]}")


if __name__ == '__main__':
    main()
