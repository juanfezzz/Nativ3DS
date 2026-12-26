"""The sounds of the DS system's HOME question, from the user's own TWL_FIRM (see make_ds_dialog.py): TwlBg has
six waves (CWAV) and seven sounds over them. Three are one wave; the others are short sequences in the Nintendo
DS's own format (SSEQ), played here as its sound library does: 192 steps a second, volumes in tenths of a dB."""
import math
import struct
import wave as wavefile
from array import array

RATE, STEP = 48000, 250  # 192 steps a second
NAMES = {b'SE_CTR_DSMENU_HOME': 'home', b'SE_CTR_COMMON_TOUCH': 'touch', b'SE_CTR_COMMON_TOUCHOUT': 'touch-out',
         b'SE_CTR_COMMON_TOUCHIN': 'touch-in', b'SE_CTR_COMMON_BUTTON': 'button', b'SE_CTR_COMMON_CANCEL': 'cancel',
         b'SE_CTR_COMMON_RETURN': 'return'}
IMA = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
       107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
       876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
       4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
       22385, 24623, 27086, 29794, 32767]
ATTACK = [0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143]
SILENT = -723 * 128


class Wave:
    def __init__(self, d, at):
        info, data = (at + struct.unpack_from('<I', d, at + o)[0] for o in (0x18, 0x24))
        kind, self.loops = d[info + 8], d[info + 9]
        data += 8 + struct.unpack_from('<I', d, info + 0x2C)[0]
        self.rate, self.start, n = struct.unpack_from('<3I', d, info + 12)
        if kind == 1:
            self.samples = list(struct.unpack_from(f'<{n}h', d, data))
            return
        if kind != 3:
            raise ValueError('a wave of a kind this firmware is not known to have')
        value, index = struct.unpack_from('<hB', d, info + 0x3C)
        self.samples = []
        for i in range(n):
            nibble = d[data + i // 2] >> (4 * (i & 1)) & 15
            step = IMA[index]
            delta = (step >> 3) + (step if nibble & 4 else 0) + (step >> 1 if nibble & 2 else 0) + (step >> 2 if nibble & 1 else 0)
            value = max(-32768, min(32767, value - delta if nibble & 8 else value + delta))
            index = max(0, min(88, index + (-1, -1, -1, -1, 2, 4, 6, 8)[nibble & 7]))
            self.samples.append(value)

    def at(self, t):
        i = int(t)
        n = len(self.samples)
        if i >= n:
            if not self.loops:
                return 0
            i = self.start + (i - self.start) % (n - self.start)
        k = i + 1 if i + 1 < n else self.start if self.loops else i
        f = t - int(t)
        return self.samples[i] * (1 - f) + self.samples[k] * f


def decibels(v):  # tenths of one, for a volume of 0 to 127
    return max(-723, round(400 * math.log10(v / 127))) if v else -32768


def fall(v):
    return 0xFFFF if v == 127 else 0x3C00 if v == 126 else v * 2 + 1 if v < 50 else 0x1E00 // (126 - v)


class Sound:
    def __init__(self):
        self.left, self.right = array('f'), array('f')

    def add(self, i, l, r):
        if i >= len(self.left):
            more = array('f', bytes(4 * (i + 4096 - len(self.left))))
            self.left.extend(more), self.right.extend(more)
        self.left[i] += l
        self.right[i] += r

    def write(self, path):
        n = max((i + 1 for i in range(len(self.left)) if abs(self.left[i]) >= 1 or abs(self.right[i]) >= 1), default=0)
        out = array('h')
        for i in range(n):
            out.append(max(-32768, min(32767, round(self.left[i]))))
            out.append(max(-32768, min(32767, round(self.right[i]))))
        with wavefile.open(str(path), 'wb') as w:
            w.setnchannels(2), w.setsampwidth(2), w.setframerate(RATE)
            w.writeframes(out.tobytes())


def pan(p):  # equal power
    a = p / 127 * math.pi / 2 if p != 64 else math.pi / 4
    return math.cos(a), math.sin(a)


def note(sound, wave, base, track, key, velocity, begin, ticks_end, gain):
    attack = 255 - track['a'] if track['a'] < 109 else ATTACK[127 - track['a']]
    decay, hold, release = fall(track['d']), decibels(track['s']) * 128, fall(track['r'])
    level = decibels(velocity) + decibels(track['volume']) + decibels(track['expression'])
    l, r = pan(track['pan'])
    semitones = key + track['transpose'] - base + track['bend'] * track['range'] / 128
    amount, phase, state, t, i = SILENT, 0, 'a', 0.0, begin * STEP
    for step in range(192 * 10):
        if begin + step >= ticks_end:
            state = 'r'
        if state == 'a':
            amount = -(-amount * attack >> 8)
            if amount == 0:
                state = 'd'
        elif state == 'd':
            amount = max(hold, amount - decay)
        elif state == 'r':
            amount -= release
        if amount <= SILENT and state != 'a':
            break
        shift = math.sin(phase * 2 * math.pi) * 127 * track['depth'] * 64 / 16384 / 64 * track['spread'] if track['kind'] == 0 else 0
        phase = (phase + track['speed'] * 64 / 32768) % 1
        speed = wave.rate / RATE * 2 ** ((semitones + shift) / 12)
        v = gain * 10 ** ((level + amount / 128) / 200)
        for _ in range(STEP):
            x = wave.at(t) * v
            sound.add(i, x * l, x * r)
            t += speed
            i += 1
        if not wave.loops and t >= len(wave.samples):
            break


def sequence(sound, d, at, waves, instruments, gain):
    if d[at:at + 4] != b'SSEQ':
        raise ValueError(f'no sequence at {at:#x}')
    body = at + struct.unpack_from('<I', d, at + 0x18)[0]
    tempo = 120
    tracks = [(0, 0)]
    while tracks:
        p, tick = tracks.pop(0)
        s = dict(program=0, pan=64, volume=127, expression=127, transpose=0, bend=0, range=2, depth=0, speed=16, kind=0,
                 spread=1, wait=True, a=None, d=None, s=None, r=None)
        names = {0xC0: 'pan', 0xC1: 'volume', 0xC3: 'transpose', 0xC4: 'bend', 0xC5: 'range', 0xC7: 'wait', 0xCA: 'depth',
                 0xCB: 'speed', 0xCC: 'kind', 0xCD: 'spread', 0xD0: 'a', 0xD1: 'd', 0xD2: 's', 0xD3: 'r', 0xD5: 'expression'}

        def number(p):
            v = 0
            while True:
                b = d[body + p]
                v, p = v << 7 | b & 127, p + 1
                if b < 128:
                    return v, p

        for _ in range(1000):
            c = d[body + p]
            p += 1
            if c < 0x80:
                velocity = d[body + p]
                length, p = number(p + 1)
                index, base, envelope = instruments[s['program']]
                full = {**s, **{k: envelope[n] if s[k] is None else s[k] for n, k in enumerate('adsr')}}
                steps = 240 / tempo  # of the 192 a second, for each tick
                note(sound, waves[index], base, full, c, velocity, round(tick * steps), round((tick + length) * steps), gain)
                tick += length if s['wait'] else 0
            elif c == 0x80:
                length, p = number(p)
                tick += length
            elif c == 0x81:
                s['program'], p = number(p)
            elif c == 0x93:
                tracks.append((int.from_bytes(d[body + p + 1:body + p + 4], 'little'), tick))
                p += 4
            elif c == 0x94:
                p = int.from_bytes(d[body + p:body + p + 3], 'little')
            elif c == 0xFE:
                p += 2
            elif c == 0xE1:
                tempo = struct.unpack_from('<H', d, body + p)[0]
                p += 2
            elif c == 0xFF:
                break
            elif 0xC0 <= c < 0xE0:
                v = d[body + p]
                p += 1
                if c in names:
                    s[names[c]] = v - 256 if c in (0xC3, 0xC4) and v > 127 else v
            else:
                raise ValueError(f'command {c:#x} in a sound of this firmware')


def sounds(code, out):
    names = {code.find(b'\0' + n + b'\0') + 1: n for n in NAMES}
    waves_at = []
    p = -1
    while (p := code.find(b'CWAV\xff\xfe', p + 1)) >= 0:
        waves_at.append(p)
    # its data is copied elsewhere when it starts: found by the distance between the table's words
    first = code.find(b'\0SE_CTR_DSMENU_HOME\0') + 1
    for t in range(0, len(code) - 28 * 7, 4):
        words = [struct.unpack_from('<I', code, t + 28 * i + 4)[0] for i in range(7)]
        move = words[6] - first
        if {w - move for w in words} == set(names):
            break
    else:
        raise ValueError('the table of sounds is not in this firmware')
    at = lambda v: v - move
    entries = [struct.unpack_from('<3I', code, t + 28 * i) + struct.unpack_from('<3f', code, t + 28 * i + 12) for i in range(7)]
    table = at(entries[0][2])  # the waves, in the instruments' order
    waves = []
    while at(struct.unpack_from('<I', code, table + 4 * len(waves))[0]) in waves_at:
        waves.append(Wave(code, at(struct.unpack_from('<I', code, table + 4 * len(waves))[0])))
    instruments = [struct.unpack_from('<2I', code, t + 28 * 7 + 12 * i) + (code[t + 28 * 7 + 12 * i + 8:][:4],) for i in range(4)]
    for kind, name, data, gain, _, pitch in entries:
        sound, item = Sound(), at(data)
        if kind == 0:
            wave = waves[(item - table) // 4]
            i, (l, r) = 0, pan(64)
            while (x := i * wave.rate * pitch / RATE) < len(wave.samples):
                sound.add(i, wave.at(x) * gain * l, wave.at(x) * gain * r)
                i += 1
        else:
            sequence(sound, code, at(struct.unpack_from('<I', code, item)[0]), waves, instruments, gain)
        sound.write(out / f'sound-{NAMES[names[at(name)]]}.wav')
