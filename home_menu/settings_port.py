"""«Opciones del port» inside the console's own Settings (0004001000021000): a button on its first screen and
its pages, as files over the RomFS of the user's dump. Every screen of Settings is a table that names its
layouts, its messages and where each button goes, so the pages are more of its own: its buttons, its radio
buttons, its font, its animations. What the options do is in settings_port.cpp.

    python home_menu/settings_port.py romfs <system_dumps/.../romfs> <folder to write>
    python home_menu/settings_port.py hooks <generated C of Settings>
"""
import math
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from make_font import lz11

# ---- the archives ----


def unpack(data):
    """A darc archive: {'folder/file': bytes}."""
    table, _, _ = struct.unpack_from('<III', data, 16)
    count = struct.unpack_from('<I', data, table + 8)[0]
    files, folders = {}, []
    for i in range(count):
        name, offset, size = struct.unpack_from('<III', data, table + i * 12)
        at = end = table + count * 12 + (name & 0xFFFFFF)
        while data[end:end + 2] != b'\0\0':
            end += 2
        text = data[at:end].decode('utf-16le')
        while folders and i >= folders[-1][1]:
            folders.pop()
        if name >> 24:
            folders.append((text, size))
        else:
            files['/'.join([f for f, _ in folders] + [text])] = data[offset:offset + size]
    return files


def pack(files):
    """The files of unpack(), and more, as an archive."""
    tree = {}
    for path, data in files.items():
        at = tree
        *folders, name = path.split('/')
        for folder in folders:
            at = at.setdefault(folder, {})
        at[name] = data
    entries = []

    def add(name, node, parent):
        me = len(entries)
        entries.append([name, isinstance(node, dict), parent, node])
        if isinstance(node, dict):
            for child in node:
                add(child, node[child], me)
            entries[me][3] = len(entries)

    add('', tree[''], 0)
    names, offsets = bytearray(), {}
    for name, *_ in entries:
        if name not in offsets:
            offsets[name] = len(names)
            names += name.encode('utf-16le') + b'\0\0'
    length = 12 * len(entries) + len(names)
    out, table = bytearray(), bytearray()
    start = (0x1C + length + 0x7F) & ~0x7F
    for name, folder, parent, node in entries:
        if folder:
            table += struct.pack('<III', offsets[name] | 1 << 24, parent, node)
            continue
        out += bytes(-len(out) % (0x80 if name.endswith('.bclim') else 0x20))
        table += struct.pack('<III', offsets[name], start + len(out), len(node))
        out += node
    head = struct.pack('<4sHHIIIII', b'darc', 0xFEFF, 0x1C, 0x01000000, start + len(out), 0x1C, length, start)
    return head + table + names + bytes(start - 0x1C - length) + out


def compress(data):
    """LZ11."""
    out, last, at, size = bytearray(struct.pack('<I', len(data) << 8 | 0x11)), {}, 0, len(data)
    while at < size:
        flags, block = 0, bytearray()
        for bit in range(8):
            if at >= size:
                break
            key = data[at:at + 3]
            found, length = last.get(key, -1), 0
            if found >= 0 and at - found <= 0x1000 and len(key) == 3:
                length = 3
                step = 64
                limit = min(size - at, 0x1000)
                while length < limit:
                    n = min(step, limit - length)
                    if data[found + length:found + length + n] == data[at + length:at + length + n]:
                        length += n
                    elif n == 1:
                        break
                    else:
                        step = n // 2
            if length:
                flags |= 0x80 >> bit
                back = at - found - 1
                if length <= 16:
                    block += struct.pack('>H', (length - 1) << 12 | back)
                elif length <= 272:
                    block += struct.pack('>I', (length - 17) << 12 | back)[1:]
                else:
                    block += struct.pack('>I', 1 << 28 | (length - 273) << 12 | back)
                for i in range(at, at + min(length, 32)):
                    last[data[i:i + 3]] = i
                at += length
            else:
                block.append(data[at])
                last[key] = at
                at += 1
        out.append(flags)
        out += block
    return bytes(out + bytes(-len(out) % 4))


# ---- the messages (MSBT) ----


def add_messages(data, messages):
    """More messages, {label: (text, the label of the one whose style they have)}."""
    sections, at = {}, 0x20
    while at < len(data):
        kind, size = data[at:at + 4], struct.unpack_from('<I', data, at + 4)[0]
        sections[kind] = data[at + 16:at + 16 + size]
        at = (at + 16 + size + 15) & ~15
    labels = sections[b'LBL1']
    groups = [[] for _ in range(struct.unpack_from('<I', labels)[0])]
    index = {}
    for i, group in enumerate(groups):
        n, at = struct.unpack_from('<II', labels, 4 + 8 * i)
        for _ in range(n):
            end = at + 1 + labels[at]
            group.append((labels[at + 1:end], struct.unpack_from('<I', labels, end)[0]))
            index[group[-1][0].decode()] = group[-1][1]
            at = end + 4
    texts = sections[b'TXT2']
    count = struct.unpack_from('<I', texts)[0]
    starts = [*struct.unpack_from(f'<{count}I', texts, 4), len(texts)]
    texts = [texts[a:b] for a, b in zip(starts, starts[1:])]
    styles = bytearray(sections[b'TSY1'])
    for label, (text, like) in messages.items():
        value = 0
        for c in label.encode():
            value = (value * 0x492 + c) & 0xFFFFFFFF
        groups[value % len(groups)].append((label.encode(), len(texts)))
        styles += styles[4 * index[like]:4 * index[like] + 4]
        texts.append(text.encode('utf-16le') + b'\0\0')
    table, body = struct.pack('<I', len(groups)), b''
    for group in groups:
        table += struct.pack('<II', len(group), 4 + 8 * len(groups) + len(body))
        body += b''.join(bytes([len(name)]) + name + struct.pack('<I', i) for name, i in group)
    sections[b'LBL1'] = table + body
    sections[b'ATR1'] = struct.pack('<I', len(texts)) + sections[b'ATR1'][4:]
    table, body = struct.pack('<I', len(texts)), b''.join(texts)
    at = 4 + 4 * len(texts)
    for text in texts:
        table += struct.pack('<I', at)
        at += len(text)
    sections[b'TXT2'] = table + body
    sections[b'TSY1'] = bytes(styles)
    out = bytearray(data[:0x20])
    for kind, section in sections.items():
        out += kind + struct.pack('<I', len(section)) + bytes(8) + section
        out += b'\xAB' * (-len(out) % 16)
    struct.pack_into('<I', out, 0x12, len(out))
    return bytes(out)


# ---- the layouts (BCLYT, BCLAN) ----


def sections_of(layout):
    at, out = struct.unpack_from('<H', layout, 6)[0], []
    while at < len(layout):
        size = struct.unpack_from('<I', layout, at + 4)[0]
        out.append(bytearray(layout[at:at + size]))
        at += size
    return out


def layout_of(like, sections):
    head = bytearray(like[:struct.unpack_from('<H', like, 6)[0]])
    body = b''.join(sections)
    struct.pack_into('<IH', head, 12, len(head) + len(body), len(sections))
    return bytes(head) + body


def name_of(section):
    return section[12:28].split(b'\0')[0].decode()


def rename(section, name):
    section[12:28] = name.encode().ljust(16, b'\0')


def place(section, x=None, y=None, w=None, h=None):
    for value, at in ((x, 0x24), (y, 0x28), (w, 0x44), (h, 0x48)):
        if value is not None:
            struct.pack_into('<f', section, at, value)


def with_texture(layout, old, new):
    """The layout with another picture in place of one of its own."""
    parts = sections_of(layout)
    for part in parts:
        if part[:4] != b'txl1':
            continue
        count = struct.unpack_from('<I', part, 8)[0]
        names = [bytes(part[12 + o:]).split(b'\0')[0].decode() for o in struct.unpack_from(f'<{count}I', part, 12)]
        names = [new if n == old else n for n in names]
        offsets, body = [], b''
        for n in names:
            offsets.append(4 * count + len(body))
            body += n.encode() + b'\0'
        body += bytes(-len(body) % 4)
        whole = part[:12] + struct.pack(f'<{count}I', *offsets) + body
        struct.pack_into('<I', whole, 4, len(whole))
        part[:] = whole
    return layout_of(layout, parts)


def list_layout(like, buttons):
    """The page of the languages with other buttons: [(pane, x, y)]."""
    parts, out = sections_of(like), []
    mine = [p for p in parts if p[:4] == b'pan1' and name_of(p).startswith('N_T_')]
    for part in parts:
        if part is mine[0]:
            for name, x, y in buttons:
                pane = bytearray(part)
                rename(pane, name)
                place(pane, x=x, y=y)
                out.append(pane)
        elif not any(part is m for m in mine):
            out.append(part)
    return layout_of(like, out)


def big_button(layout, icon, colours):
    """A big button of the first screen, with another picture in its colours (above, below)."""
    parts = sections_of(with_texture(layout, 'I_TopDataMa.bclim', icon))
    for part in parts:
        if part[:4] == b'pic1' and name_of(part) == 'Icon':
            part[0x4C:0x5C] = b''.join(bytes.fromhex(c) * 2 for c in colours)
    return layout_of(layout, parts)


def with_picture(layout, texture):
    """The window of the comments with a drawing in it, and the text under that."""
    parts, out = sections_of(layout), []
    for part in parts:
        if part[:4] == b'txl1':
            names = [b'UpWndwLT.bclim', texture.encode()]
            body = struct.pack('<II', 8, 8 + len(names[0]) + 1) + b'\0'.join(names) + b'\0'
            part[:] = part[:8] + struct.pack('<I', 2) + body + bytes(-len(body) % 4)
            struct.pack_into('<I', part, 4, len(part))
        elif part[:4] == b'mat1':
            count = struct.unpack_from('<I', part, 8)[0]
            starts = [*struct.unpack_from(f'<{count}I', part, 12), len(part)]
            materials = [bytes(part[a:b]) for a, b in zip(starts, starts[1:])]
            mine = bytearray(materials[1])  # as the window's edge, but in the texture's own colours
            mine[0:20] = b'PortPicture'.ljust(20, b'\0')
            mine[20:28] = bytes(4) + b'\xFF' * 4
            struct.pack_into('<H', mine, 0x34, 1)
            materials.append(bytes(mine))
            at, offsets = 12 + 4 * len(materials), []
            for m in materials:
                offsets.append(at)
                at += len(m)
            part[:] = part[:8] + struct.pack(f'<I{len(offsets)}I', len(materials), *offsets) + b''.join(materials)
            struct.pack_into('<I', part, 4, len(part))
            picture_material = len(materials) - 1
        elif part[:4] == b'txt1':
            place(part, y=-103, h=46)
            pane = bytearray(next(p for p in out if p[:4] == b'pic1'))
            rename(pane, 'PortPicture_00')
            pane[9] = 4  # from its middle
            place(pane, x=0, y=-3, w=192, h=96)
            struct.pack_into('<H', pane, 0x5C, picture_material)
            struct.pack_into('<8f', pane, 0x60, 0, 0, 1, 0, 0, 1, 1, 1)
            out.append(pane)
        out.append(part)
    return layout_of(layout, out)


ROW = {'N_I_TopLBs_00': -97.5, 'N_I_TopRBs_00': 0, 'N_I_TopPt_00': 97.5}  # the first screen's lower row, ours the last: where each is
WIDTH = 93  # of each; the upper row's two are 140


def narrower(layout, width=WIDTH):
    """A big button, less wide: its middle gives way."""
    parts = sections_of(layout)
    for part in parts:
        name = name_of(part) if part[:4] in (b'pic1', b'bnd1', b'wnd1') else ''
        if name.startswith('I_User_'):  # the sides are 16 wide; the shadow, a dot more than the button
            half = width / 2 - 16 + (1 if name[-1] in ('2', '3') or name == 'I_User_C_01' else 0)
            if '_C_' in name:
                place(part, x=-half, w=2 * half)
            else:
                place(part, x=half if name[-1] in '13' else -half)
        elif name == 'Bounding_00':
            place(part, w=width)
        elif name == 'Window_01':  # the shadow around it
            place(part, w=struct.unpack_from('<f', part, 0x44)[0] - 140 + width)
    return layout_of(layout, parts)


def lower(layout, height, icon, text):
    """A big button, less high: (icon: its size and place; text: its place)."""
    parts = sections_of(layout)
    for part in parts:
        name = name_of(part) if part[:4] in (b'pic1', b'bnd1', b'wnd1', b'txt1') else ''
        if name.startswith(('I_User_', 'Bounding', 'Window')):
            place(part, h=struct.unpack_from('<f', part, 0x48)[0] - 78 + height)
        elif name.startswith('Icon'):
            place(part, w=icon[0], h=icon[0], y=icon[1] - (1 if name == 'Icon_Shdw' else 0))
        elif name == 'TextBox_00':
            place(part, y=text, h=26)
    return layout_of(layout, parts)


TILE = (62, 58)  # a game in the list
GRID = [(x, y) for y in (69, 7, -55) for x in (-97.5, -32.5, 32.5, 97.5)]


def game_tile(big, texture, which):
    """A button with a game's icon: the one at that place of the texture, which settings_port.cpp fills in."""
    layout = lower(narrower(with_texture(big, 'I_TopDataMa.bclim', texture), TILE[0]), TILE[1], (46, 1), 0)
    parts, out = sections_of(layout), []
    for part in parts:
        name = name_of(part) if part[:4] in (b'pic1', b'txt1') else ''
        if name == 'Icon_Shdw':
            continue
        if name == 'TextBox_00':
            part[10] = 0  # there is nothing to read
        if name == 'Icon':
            rename(part, 'Game')
            part[0x4C:0x5C] = b'\xFF' * 16
            u, v = (which % 4 * 64 + 8) / 256, (which // 4 * 64 + 8) / 256
            struct.pack_into('<8f', part, 0x60, u, v, u + 48 / 256, v, u, v + 48 / 256, u + 48 / 256, v + 48 / 256)
            mine = struct.unpack_from('<H', part, 0x5C)[0]
        out.append(part)
    for part in out:
        if part[:4] == b'mat1':  # in the texture's own colours
            at = struct.unpack_from('<I', part, 12 + 4 * mine)[0]
            part[at + 20:at + 28] = bytes(4) + b'\xFF' * 4
    return layout_of(layout, out)


def renamed(animation, names):
    """The animation, of other panes: {old: new}."""
    for old, new in names.items():
        animation = animation.replace(old.encode().ljust(20, b'\0'), new.encode().ljust(20, b'\0'))
    return animation


def lower_row(animation, row=ROW):
    """The first screen's animations, for ROW: each pane where it now is, and as large in the end as the others."""
    out = bytearray(animation)
    for pane, x in row.items():
        entry = out.find(pane.encode().ljust(20, b'\0'))
        if entry < 0:
            continue
        for k in range(out[entry + 20]):
            kind = entry + struct.unpack_from('<I', out, entry + 24 + 4 * k)[0]
            if out[kind:kind + 4] != b'CLPA':
                continue
            for i in range(out[kind + 4]):
                curve = kind + struct.unpack_from('<I', out, kind + 8 + 4 * i)[0]
                target, (count, keys) = out[curve + 1], struct.unpack_from('<HxxI', out, curve + 4)
                for key in range(count):
                    at = curve + keys + 12 * key + 4
                    value = struct.unpack_from('<f', out, at)[0]
                    if target == 0 and abs(value) == 74:
                        struct.pack_into('<f', out, at, x)
                    elif target == 6 and value == 2.5:
                        struct.pack_into('<f', out, at, 2.5 if row is not ROW else 3.4)
                    elif target == 6 and value == 1 and row is not ROW:
                        struct.pack_into('<f', out, at, WIDTH / 140)
    return bytes(out)


def also_for(animation, pane, copy):
    """Whatever the animation does to a pane, to another one as well."""
    out, at = bytearray(animation[:0x14]), 0x14
    while at < len(animation):
        size = struct.unpack_from('<I', animation, at + 4)[0]
        part = bytearray(animation[at:at + size])
        if part[:4] == b'pai1':
            count, table = struct.unpack_from('<HI', part, 14)
            starts = [*struct.unpack_from(f'<{count}I', part, table), size]
            entries = [bytes(part[a:b]) for a, b in zip(starts, starts[1:])]
            more = [copy.encode().ljust(20, b'\0') + e[20:] for e in entries if e[:20].split(b'\0')[0].decode() == pane]
            entries += more
            head = part[:table]
            struct.pack_into('<H', head, 14, len(entries))
            begin, offsets = table + 4 * len(entries), []
            for e in entries:
                offsets.append(begin)
                begin += len(e)
            part = head + struct.pack(f'<{len(entries)}I', *offsets) + b''.join(entries)
            struct.pack_into('<I', part, 4, len(part))
        out += part
        at += size
    struct.pack_into('<I', out, 12, len(out))
    return bytes(out)


# ---- the pictures (BCLIM), drawn here ----


# the icons, all of them Nintendo's: this page's button or title: (whose, the picture)
ICONS = {
    'PScr': ('home', 'Icon_Hard'), 'PPad': ('settings', 'I_AnalogPad'), 'PCon': ('settings', 'SMngCTRPict'), 'PMor': ('settings', 'I_Petit'),
    'PLay': ('settings', 'I_Trans'), 'PSwp': ('home', 'Icon_Move'), 'PFul': ('home', 'IllustImageShare_01'), 'P3D': ('settings', 'I_3DTest'),
    'PGyr': ('settings', 'I_Ocam'), 'PTel': ('settings', 'I_Touch'),
    'PImg': ('settings', 'I_About'), 'PFlt': ('settings', 'I_Format'), 'PBck': ('home', 'Icon_Download'),
    'PMnd': ('settings', 'Tes_Ctr'), 'PSen': ('home', 'IconClear'), 'PStk': ('settings', 'I_AnalogPad'), 'PVib': ('home', 'Icon_Move'),
    'PMic': ('settings', 'I_Mic'), 'PCam': ('settings', 'I_OCAM_F'),
    'PGam': ('settings', 'I_TopDataMa'),
    'GLay': ('settings', 'I_Trans'), 'GSwp': ('home', 'Icon_Move'), 'GBck': ('home', 'Icon_Download'), 'GRes': ('home', 'Icon_ZoomIn'), 'GFlt': ('settings', 'I_Format'),
    'G3D': ('settings', 'I_3DTest'), 'GBtn': ('settings', 'I_TopBasic'), 'GGyr': ('settings', 'I_Ocam'),
    'PRes': ('home', 'Icon_ZoomIn'), 'PBtn': ('settings', 'I_TopBasic'), 'PChg': ('home', 'LncApltPictMemo_00'), 'PRst': ('home', 'IconBack'), 'PVol': ('settings', 'I_Sound'),
    'PFps': ('settings', 'I_Date'), 'PDis': ('settings', 'I_User'), 'PRos': ('home', 'Icon_Random_01'),
    'Port': ('home', 'LncPetitIconPetit_01'),
}


def drawn(data):
    """Where a picture of Nintendo's has ink: (x, y), from its middle."""
    data = light_and_alpha(data)
    width, height = struct.unpack_from('<HH', data)
    ink = [a * (255 - l) / 65025 for l, a in zip(data[4::2], data[5::2])]

    def at(x, y):
        return ink[y * width + x] if 0 <= x < width and 0 <= y < height else 0

    def inside(x, y):
        x, y = x + width / 2 - 0.5, y + height / 2 - 0.5
        i, j = math.floor(x), math.floor(y)
        u, v = x - i, y - j
        return (at(i, j) * (1 - u) + at(i + 1, j) * u) * (1 - v) + (at(i, j + 1) * (1 - u) + at(i + 1, j + 1) * u) * v > 0.5
    return inside


def fitted(inside, width=36, height=34):
    """A drawing right in the middle of its picture, and as large as those of the first screen."""
    dots = [(x / 4, y / 4) for y in range(-140, 141) for x in range(-140, 141) if inside(x / 4, y / 4)]
    left, right, top, bottom = min(x for x, _ in dots), max(x for x, _ in dots), min(y for _, y in dots), max(y for _, y in dots)
    k = max((right - left + 0.25) / width, (bottom - top + 0.25) / height)
    return lambda x, y: inside(x * k + (left + right) / 2, y * k + (top + bottom) / 2)


# what settings_pictures.h draws with
DRAWINGS = ('CTR', 'CTR_F', 'CTR_J', 'CTR_SC', '3Dset_02', 'APBllnBtn', 'Wireless', 'OCAMautoObj', 'IconTop', 'Number0', 'Number1', 'Number2', 'Number5', 'Number6', 'Number7', 'I_Sound', 'I_Mic', 'OCAMautoMan')


def light_and_alpha(data):
    """A picture of Settings: its size, then the light and the alpha of each dot."""
    width, height, kind = struct.unpack_from('<HHB', data, len(data) - 0x28 + 0x1C)
    wide = 8
    while wide < width:
        wide *= 2
    out = bytearray(struct.pack('<HH', width, height))
    for y in range(height):
        for x in range(width):
            at = (y // 8 * (wide // 8) + x // 8) * 64
            for b in range(3):
                at |= (x >> b & 1) << 2 * b | (y >> b & 1) << 2 * b + 1
            if kind == 1:
                out += bytes((0, data[at]))
            elif kind == 2:
                out += bytes(((data[at] >> 4) * 17, (data[at] & 15) * 17))
            elif kind == 13:
                out += bytes((0, (data[at // 2] >> 4 * (at & 1) & 15) * 17))
            else:
                sys.exit(f'settings_port: a drawing of kind {kind}')
    return bytes(out)


def picture(inside, like, scale=1):
    """A picture of the size and kind of another of Settings (A4, or LA4 with the light at 0)."""
    foot = like[-0x28:]
    width, height, kind = struct.unpack_from('<HHB', foot, 0x1C)
    out = bytearray(like)
    for i in range(len(like) - 0x28):
        out[i] = 0
    for y in range(height):
        for x in range(width):
            n = sum(inside((x + (i % 4 + 0.5) / 4 - width / 2) / scale, (y + (i // 4 + 0.5) / 4 - height / 2) / scale) for i in range(16))
            alpha = round(n * 15 / 16)
            at = (y // 8 * (width // 8) + x // 8) * 64
            for b in range(3):
                at |= (x >> b & 1) << 2 * b | (y >> b & 1) << 2 * b + 1
            if kind == 13:
                out[at // 2] |= alpha << 4 * (at & 1)
            elif kind == 2:
                out[at] = alpha
            else:
                sys.exit(f'settings_port: a picture of kind {kind}')
    return bytes(out)


MARK = bytes.fromhex('00506f720074506900637475007265 31')  # with no alpha
GAME_MARKS = [b'PortGames of 3D' + n for n in (b'A', b'B')]  # of the two lists' icons

# ---- the pages ----

BLUES, PINKS, GREENS, ORANGES = ('aad8e8ff', '629cb4ff'), ('ffbdc3ff', 'ee7783ff'), ('77d49fff', '32a865ff'), ('ffc479ff', 'e9890eff')
BIG = (  # the pages of big buttons: (the page, [(button, colours)])
    ('port_top', [('PScr', BLUES), ('PImg', PINKS), ('PPad', GREENS), ('PMor', ORANGES), ('PGam', BLUES)]),
    ('port_screens', [('PLay', BLUES), ('PSwp', GREENS), ('PBck', ORANGES), ('PFul', PINKS)]),
    ('port_controls', [('PBtn', GREENS), ('PMnd', PINKS), ('PTel', BLUES), ('PMic', ORANGES), ('PCam', GREENS)]),
    ('port_other', [('PCon', GREENS), ('PVol', ORANGES), ('PDis', BLUES), ('PRos', PINKS)]),
    ('port_keys', [('PChg', GREENS), ('PRst', ORANGES)]),
    ('port_image', [('PRes', BLUES), ('PFlt', GREENS), ('P3D', PINKS), ('PFps', ORANGES)]),
    ('port_padset', [('PGyr', PINKS), ('PSen', BLUES), ('PStk', GREENS), ('PVib', ORANGES)]),
    ('port_game', [('GLay', BLUES), ('GSwp', BLUES), ('GBck', BLUES), ('GRes', PINKS), ('GFlt', PINKS), ('G3D', PINKS), ('GBtn', GREENS), ('GGyr', GREENS)]),
)
NAME = '-' * 40  # settings_port.cpp writes over it: a game's name or a device's
LANGUAGES = ('US_English', 'US_French', 'US_Portuguese', 'US_Spanish')
TITLE, COMMENT, BUTTON, RADIO, MANY, ASK = 'sound_title', 'sound_comm_u', 'top_software', 'stereo', 'net_secu_none', 'dat_dlg_delete4'
YES_NO = ('port_no', 'port_yes')
SMALL = 'top_nnid'  # in smaller letters
MESSAGES = {  # label: (its style, in English, French, Portuguese, Spanish)
    'port_tab': (BUTTON, 'Port\nsettings', 'Options\ndu port', 'Opções\ndo port', 'Opciones\ndel port'),
    'port_title': (TITLE, 'Port settings', 'Options du port', 'Opções do port', 'Opciones del port'),
    'port_comm': (COMMENT, 'Settings that only this PC\nversion has.', 'Les réglages propres à\ncette version PC.', 'Ajustes que só esta versão\npara PC tem.', 'Ajustes que solo tiene\nesta versión para PC.'),
    'port_yes': (RADIO, 'Yes', 'Oui', 'Sim', 'Sí'),
    'port_no': (RADIO, 'No', 'Non', 'Não', 'No'),
    'port_scr': (BUTTON, 'Screens', 'Écrans', 'Telas', 'Pantallas'),
    'port_scr_c': (COMMENT, 'How the window shows the\ntwo screens.', 'Comment la fenêtre affiche\nles deux écrans.', 'Como a janela mostra as\nduas telas.', 'Cómo muestra la ventana\nlas dos pantallas.'),
    'port_pad': (BUTTON, 'Controls', 'Commandes', 'Controles', 'Controles'),
    'port_pad_c': (COMMENT, 'What moves the console and\nwhere its touch screen is.', 'Ce qui fait bouger la console\net où est l\'écran tactile.', 'O que move o console e onde\nfica a tela tátil.', 'Con qué se mueve la consola\ny dónde está la pantalla táctil.'),
    'port_more': (BUTTON, 'Other', 'Autres', 'Outras', 'Más opciones'),
    'port_more_c': (COMMENT, 'Choose an option.', 'Choisissez une option.', 'Escolha uma opção.', 'Elige una opción.'),
    'port_model': (BUTTON, 'Console', 'Console', 'Console', 'Consola'),
    'port_model_c': (COMMENT, 'The console that programs see.\nIt changes when it restarts.', 'La console que voient les\nlogiciels. Change au redémarrage.', 'O console que os programas\nveem. Muda ao reiniciar.', 'La consola que ven los programas.\nCambia al reiniciar.'),
    'port_lay': (BUTTON, 'Layout', 'Disposition', 'Disposição', 'Colocación'),
    'port_lay_c': (COMMENT, 'Where each screen goes in the window.\nKeyboard: F9', 'La place des écrans dans la fenêtre.\nClavier : F9', 'Onde fica cada tela na janela.\nTeclado: F9', 'Dónde va cada pantalla en la ventana.\nTeclado: F9'),
    'port_lay0': (MANY, 'Side by side', 'Côte à côte', 'Lado a lado', 'Una junto a otra'),
    'port_lay1': (MANY, 'One above the other', 'L\'un sur l\'autre', 'Uma sobre a outra', 'Una sobre otra'),
    'port_lay2': (MANY, 'One large, one small', 'Un grand, un petit', 'Grande e pequena', 'Grande y pequeña'),
    'port_lay3': (MANY, 'One in the corner', 'L\'un dans un coin', 'Uma no canto da outra', 'Una en la esquina'),
    'port_lay4': (MANY, 'Only one', 'Un seul', 'Só uma', 'Solo una'),
    'port_swap': (BUTTON, 'Swap the screens', 'Inverser les écrans', 'Trocar as telas', 'Intercambiar'),
    'port_swap_c': (COMMENT, 'The touch screen as the main one?\nKeyboard: Tab', 'L\'écran tactile en principal ?\nClavier : Tab', 'A tela tátil passa a ser a principal?\nTeclado: Tab', '¿La táctil como pantalla principal?\nTeclado: Tab'),
    'port_full': (BUTTON, 'Full screen', 'Plein écran', 'Tela cheia', 'Pantalla completa'),
    'port_full_c': (COMMENT, 'The window over the whole monitor?\nKeyboard: F11', 'La fenêtre sur tout l\'écran du PC ?\nClavier : F11', 'A janela ocupa todo o monitor?\nTeclado: F11', '¿La ventana en todo el monitor?\nTeclado: F11'),
    'port_3d': (BUTTON, '3D picture', 'Image 3D', 'Imagem 3D', 'Imagen 3D'),
    'port_3d_c': (COMMENT, 'With red and cyan glasses, or a 3D TV.\nKeyboard: F3', 'Lunettes rouge et cyan, ou TV 3D.\nClavier : F3', 'Com óculos vermelho e ciano, ou TV 3D.\nTeclado: F3', 'Con gafas rojo y cian, o una tele 3D.\nTeclado: F3'),
    'port_3d1': (RADIO, 'Red and cyan', 'Rouge et cyan', 'Vermelho e ciano', 'Rojo y cian'),
    'port_3d2': (RADIO, 'Side by side', 'Côte à côte', 'Lado a lado', 'Lado a lado'),
    'port_mot': (BUTTON, 'Motion controls', 'Gyroscope', 'Giroscópio', 'Giroscopio'),
    'port_mot_c': (COMMENT, 'What moves the console. Mouse: drag\nwith its right button held.', 'Ce qui fait bouger la console. Souris :\nglissez avec le bouton droit.', 'O que move o console. Mouse:\narraste com o botão direito.', 'Con qué se mueve la consola. Ratón:\narrastra con el botón derecho.'),
    'port_mot0': (MANY, 'Automatic', 'Automatique', 'Automático', 'Automático'),
    'port_mot1': (MANY, 'Controller', 'Manette', 'Controle', 'Mando'),
    'port_mot2': (MANY, 'Mouse', 'Souris', 'Mouse', 'Ratón'),
    'port_mot3': (MANY, 'Phone', 'Téléphone', 'Telefone', 'Teléfono'),
    'port_mot4': (MANY, 'None', 'Aucun', 'Nenhum', 'Ninguno'),
    'port_tel': (BUTTON, 'Phone', 'Téléphone', 'Telefone', 'Teléfono'),
    'port_tel_c': (COMMENT, 'An Android phone as the touch screen?\nKeyboard: F2', 'Un téléphone Android en tactile ?\nClavier : F2', 'Um telefone Android como tela tátil?\nTeclado: F2', '¿Un teléfono Android como táctil?\nTeclado: F2'),
    'port_fps': (BUTTON, 'Show the FPS', 'Afficher les FPS', 'Mostrar os FPS', 'Mostrar los FPS'),
    'port_fps_c': (COMMENT, 'Show the game\'s pictures per second?\nKeyboard: F5', 'Afficher les images par seconde ?\nClavier : F5', 'Mostrar as imagens por segundo?\nTeclado: F5', '¿Ver las imágenes por segundo?\nTeclado: F5'),
    'port_dis': (BUTTON, 'Discord', 'Discord', 'Discord', 'Discord'),
    'port_dis_c': (COMMENT, 'Do you want your profile to\nshow what you are playing?', 'Montrer à quoi vous jouez\ndans votre profil ?', 'Mostrar no seu perfil o que\nvocê está jogando?', '¿Quieres que tu perfil muestre\na qué estás jugando?'),
    'port_res': (BUTTON, 'Sharpness', 'Netteté', 'Nitidez', 'Nitidez'),
    'port_res_c': (COMMENT, 'The picture\'s resolution. It changes in\nthe next program you open.', 'La résolution de l\'image. Change au\nprochain logiciel lancé.', 'A resolução da imagem. Muda no\npróximo programa que você abrir.', 'La resolución de la imagen. Cambia en\nel próximo programa que abras.'),
    'port_res0': (MANY, 'Automatic', 'Automatique', 'Automática', 'Automática'),
    'port_res1': (MANY, 'As on the console', 'Comme la console', 'Como no console', 'Como en la consola'),
    'port_res2': (MANY, 'Double', 'Double', 'Dobro', 'Doble'),
    'port_res3': (MANY, 'Triple', 'Triple', 'Triplo', 'Triple'),
    'port_res4': (MANY, 'Quadruple', 'Quadruple', 'Quádruplo', 'Cuádruple'),
    'port_vol': (BUTTON, 'Volume', 'Volume', 'Volume', 'Volumen'),
    'port_vol_c': (COMMENT, 'Of everything: the HOME Menu\nand all the software.', 'De tout : le menu HOME et\ntous les logiciels.', 'De tudo: o menu HOME e todos\nos programas.', 'De todo: el menú HOME y todos\nlos programas.'),
    'port_vol0': (MANY, *['100 %'] * 4),
    'port_vol1': (MANY, *['75 %'] * 4),
    'port_vol2': (MANY, *['50 %'] * 4),
    'port_vol3': (MANY, *['25 %'] * 4),
    'port_vol4': (MANY, 'No sound', 'Aucun son', 'Sem som', 'Sin sonido'),
    'port_btn': (BUTTON, 'Buttons', 'Boutons', 'Botões', 'Botones'),
    'port_btn_c': (COMMENT, 'Which key or button of the controller\nis each button of the console.', 'La touche ou le bouton de manette de\nchaque bouton de la console.', 'Qual tecla ou botão do controle é\ncada botão do console.', 'Qué tecla o botón del mando es\ncada botón de la consola.'),
    'port_chg': (BUTTON, 'Change', 'Changer', 'Mudar', 'Cambiar'),
    'port_rst': (BUTTON, 'Original\nbuttons', 'Boutons\nd\'origine', 'Botões\noriginais', 'Botones\noriginales'),
    'port_rst_t': (BUTTON, 'Original buttons', 'Boutons d\'origine', 'Botões originais', 'Botones originales'),
    'port_rst_t_c': (COMMENT, 'Do you want every button to be\nas it was at first?', 'Remettre tous les boutons\ncomme au début ?', 'Quer deixar todos os botões\ncomo eram no início?', '¿Quieres dejar todos los botones\ncomo estaban al principio?'),
    # settings_port.cpp puts the button and what it is now in place of the numbers
    'port_press': (ASK, 'Press the key or the button\nthat you want as:\n\n%1\n\nNow: %2\n(Touch here to keep it)', 'Appuyez sur la touche ou\nle bouton voulu pour :\n\n%1\n\nActuel : %2\n(Touchez ici pour le garder)', 'Pressione a tecla ou\no botão que será:\n\n%1\n\nAgora: %2\n(Toque aqui para não mudar)', 'Pulsa la tecla o el botón\nque quieras usar como:\n\n%1\n\nAhora: %2\n(Toca aquí para dejarlo igual)'),
    'port_way0': (ASK, 'D-pad up', 'Croix haut', 'Direcional para cima', 'Cruz de control: arriba'),
    'port_way1': (ASK, 'D-pad down', 'Croix bas', 'Direcional para baixo', 'Cruz de control: abajo'),
    'port_way2': (ASK, 'D-pad left', 'Croix gauche', 'Direcional para a esquerda', 'Cruz de control: izquierda'),
    'port_way3': (ASK, 'D-pad right', 'Croix droite', 'Direcional para a direita', 'Cruz de control: derecha'),
    'port_way4': (ASK, 'Circle Pad up', 'Pad circulaire haut', 'Circle Pad para cima', 'Botón deslizante: arriba'),
    'port_way5': (ASK, 'Circle Pad down', 'Pad circulaire bas', 'Circle Pad para baixo', 'Botón deslizante: abajo'),
    'port_way6': (ASK, 'Circle Pad left', 'Pad circulaire gauche', 'Circle Pad para a esquerda', 'Botón deslizante: izquierda'),
    'port_way7': (ASK, 'Circle Pad right', 'Pad circulaire droite', 'Circle Pad para a direita', 'Botón deslizante: derecha'),
    # on the big buttons, where the title is too wide
    'port_more_b': (BUTTON, 'Other', 'Autres', 'Outras', 'Más\nopciones'),
    'port_swap_b': (BUTTON, 'Swap', 'Inverser', 'Trocar', 'Intercambiar'),
    'port_full_b': (BUTTON, 'Full\nscreen', 'Plein\nécran', 'Tela\ncheia', 'Pantalla\ncompleta'),
    'port_mot_b': (BUTTON, 'Motion\ncontrols', 'Gyroscope', 'Giroscópio', 'Giroscopio'),
    'port_fps_b': (BUTTON, 'Show\nthe FPS', 'Afficher\nles FPS', 'Mostrar\nos FPS', 'Mostrar\nlos FPS'),
    'port_ros_b': (BUTTON, 'Rosalina\nmenu', 'Menu\nRosalina', 'Menu\nRosalina', 'Menú\nRosalina'),
    'port_img': (BUTTON, 'Graphics', 'Graphismes', 'Gráficos', 'Gráficos'),
    'port_img_c': (COMMENT, 'How the games\' picture looks.', 'L\'aspect de l\'image des jeux.', 'Como a imagem dos jogos aparece.', 'Cómo se ve la imagen\nde los juegos.'),
    'port_flt': (BUTTON, 'Filter', 'Filtre', 'Filtro', 'Filtro'),
    'port_flt_c': (COMMENT, 'How the console\'s dots look\nin the window.', 'L\'aspect des points de la\nconsole dans la fenêtre.', 'Como os pontos do console\naparecem na janela.', 'Cómo se ven los puntos de\nla consola en la ventana.'),
    'port_flt0': (MANY, 'Normal', 'Normal', 'Normal', 'Normal'),
    'port_flt1': (MANY, 'Smooth', 'Lissée', 'Suavizada', 'Suavizada'),
    'port_flt2': (MANY, 'Sharp pixels', 'Pixels nets', 'Pixels nítidos', 'Píxeles nítidos'),
    'port_flt3': (MANY, 'LCD screen', 'Écran LCD', 'Tela LCD', 'Pantalla LCD'),
    'port_bck': (BUTTON, 'Background', 'Fond', 'Fundo', 'Fondo'),
    'port_bck_c': (COMMENT, 'What the window has around\nthe two screens.', 'Ce que la fenêtre montre\nautour des deux écrans.', 'O que a janela tem em volta\ndas duas telas.', 'Lo que hay en la ventana\nalrededor de las pantallas.'),
    'port_bck0': (MANY, 'Blurred', 'Flou', 'Desfocado', 'Desenfocado'),
    'port_bck1': (MANY, 'Black', 'Noir', 'Preto', 'Negro'),
    'port_bck2': (MANY, 'White', 'Blanc', 'Branco', 'Blanco'),
    'port_bck3': (MANY, 'Grey', 'Gris', 'Cinza', 'Gris'),
    'port_bck4': (MANY, 'Red', 'Rouge', 'Vermelho', 'Rojo'),
    'port_bck5': (MANY, 'Blue', 'Bleu', 'Azul', 'Azul'),
    'port_set': (BUTTON, 'Controller', 'Manette', 'Controle', 'Mando'),
    'port_set_c': (COMMENT, 'The motion controls, the stick\nand the vibration.', 'Le gyroscope, le stick\net les vibrations.', 'O giroscópio, o analógico\ne a vibração.', 'El giroscopio, la palanca\ny la vibración.'),
    'port_sen': (BUTTON, 'Sensitivity', 'Sensibilité', 'Sensibilidade', 'Sensibilidad'),
    'port_sen_c': (COMMENT, 'How much the console turns when\nthe controller, phone or mouse moves.', 'De combien la console tourne avec\nla manette, le téléphone, la souris.', 'Quanto o console gira com o\ncontrole, o telefone ou o mouse.', 'Cuánto gira la consola al mover\nel mando, el teléfono o el ratón.'),
    'port_sen0': (MANY, 'Very low', 'Très faible', 'Muito baixa', 'Muy baja'),
    'port_sen1': (MANY, 'Low', 'Faible', 'Baixa', 'Baja'),
    'port_sen2': (MANY, 'Normal', 'Normale', 'Normal', 'Normal'),
    'port_sen3': (MANY, 'High', 'Forte', 'Alta', 'Alta'),
    'port_sen4': (MANY, 'Very high', 'Très forte', 'Muito alta', 'Muy alta'),
    'port_stk': (BUTTON, 'Stick', 'Stick', 'Analógico', 'Palanca'),
    'port_stk_c': (COMMENT, 'How far it goes before it counts.\nRaise it if it moves by itself.', 'La course avant qu\'il ne réponde.\nAugmentez-la s\'il bouge tout seul.', 'Quanto se inclina até responder.\nAumente se ele se mover sozinho.', 'Cuánto se inclina antes de responder.\nSúbelo si se mueve sola.'),
    'port_stk0': (MANY, 'Very little', 'Très peu', 'Muito pouco', 'Muy poco'),
    'port_stk1': (MANY, 'Little', 'Peu', 'Pouco', 'Poco'),
    'port_stk2': (MANY, 'Normal', 'Normal', 'Normal', 'Normal'),
    'port_stk3': (MANY, 'Far', 'Beaucoup', 'Muito', 'Mucho'),
    'port_stk4': (MANY, 'Very far', 'Énormément', 'Bastante', 'Muchísimo'),
    'port_vib': (BUTTON, 'Vibration', 'Vibrations', 'Vibração', 'Vibración'),
    'port_vib_c': (COMMENT, 'Only in DS and GBA games.\nFrom the next one you open.', 'Seulement dans les jeux DS et GBA.\nDès le prochain jeu lancé.', 'Só nos jogos de DS e GBA.\nA partir do próximo que você abrir.', 'Solo en los juegos de DS y GBA.\nDesde el próximo que abras.'),
    'port_mic': (BUTTON, 'Microphone', 'Microphone', 'Microfone', 'Micrófono'),
    'port_mic_c': (COMMENT, 'Which of the PC\'s is\nthe console\'s.', 'Lequel de ceux du PC est\ncelui de la console.', 'Qual dos do PC é o\ndo console.', 'Cuál de los del PC es\nel de la consola.'),
    'port_cam': (BUTTON, 'Camera', 'Caméra', 'Câmera', 'Cámara'),
    'port_cam_c': (COMMENT, 'Which of the PC\'s is\nthe console\'s.', 'Laquelle de celles du PC est\ncelle de la console.', 'Qual das do PC é a\ndo console.', 'Cuál de las del PC es\nla de la consola.'),
    'port_dev0': (MANY, 'Automatic', 'Automatique', 'Automático', 'Automático'),
    'port_dev1': (MANY, 'None', 'Aucun', 'Nenhum', 'Ninguno'),
    'port_cam1': (MANY, 'None', 'Aucune', 'Nenhuma', 'Ninguna'),
    'port_gam': (BUTTON, 'Per game', 'Par jeu', 'Por jogo', 'Por juego'),
    'port_list_c': (COMMENT, *[NAME * 3] * 4),
    'port_list_0': (COMMENT, 'Touch a game to change how it is\nplayed. The last ones played:', 'Touchez un jeu pour changer ses\nréglages. Les derniers lancés :', 'Toque em um jogo para mudar seus\najustes. Os últimos jogados:', 'Toca un juego para cambiar sus\najustes. Los últimos jugados:'),
    'port_g_mot': (SMALL, 'Motion', 'Gyroscope', 'Giroscópio', 'Giroscopio'),
    'port_rm': ('base_2b_finish', 'Remove', 'Effacer', 'Remover', 'Quitar'),
    'port_list_1': (COMMENT, 'All the games\n%1', 'Tous les jeux\n%1', 'Todos os jogos\n%1', 'Todos los juegos\n%1'),
    'port_gam_t': (TITLE, *[NAME] * 4),  # the game's name, and what its page says
    'port_gam_t_c': (COMMENT, *[NAME * 3] * 4),
    'port_gam_0': (COMMENT, 'It is like all the others. What you\nchange here is only for it.', 'Il est comme les autres. Ce que vous\nchangez ici n\'est que pour lui.', 'Está como os outros. O que mudar\naqui é só para ele.', 'Está como los demás. Lo que\ncambies aquí es solo para él.'),
    'port_gam_1': (COMMENT, 'It has settings of its own.', 'Il a ses propres réglages.', 'Tem ajustes próprios.', 'Tiene ajustes propios.'),
    'port_only_c': (COMMENT, *[NAME * 3] * 4),  # of the other pages meanwhile
    'port_only_1': (COMMENT, 'Only for:\n%1', 'Seulement pour :\n%1', 'Só para:\n%1', 'Solo para:\n%1'),
    'port_for': (BUTTON, 'Remove its settings', 'Effacer ses réglages', 'Remover seus ajustes', 'Quitar sus ajustes'),
    'port_for_c': (COMMENT, *[NAME * 3] * 4),
    'port_for_1': (COMMENT, 'Make it like the other games?\n%1', 'Le remettre comme les autres ?\n%1', 'Deixar como os outros jogos?\n%1', '¿Dejarlo como los demás juegos?\n%1'),
    **{f'port_dyn{i}': (MANY, *[NAME] * 4) for i in range(4)},
    'port_mod0': (MANY, *['Nintendo 3DS'] * 4),
    'port_mod1': (MANY, *['Nintendo 3DS XL'] * 4),
    'port_mod2': (MANY, *['Nintendo 2DS'] * 4),
    'port_mod3': (MANY, *['New Nintendo 3DS'] * 4),
    'port_mod4': (MANY, *['New Nintendo 3DS XL'] * 4),
    'port_mod5': (MANY, *['New Nintendo 2DS XL'] * 4),
    'port_ask': (ASK, 'The model changes when the\nconsole restarts.\n\nDo you want to restart it now?', 'Le modèle change au redémarrage\nde la console.\n\nLa redémarrer maintenant ?', 'O modelo muda quando o\nconsole reinicia.\n\nReiniciar agora?', 'El modelo cambia al reiniciar\nla consola.\n\n¿Quieres reiniciarla ahora?'),
}


MESSAGES |= {f'port_g_{new}': (SMALL, *MESSAGES[old][1:]) for new, old in (('lay', 'port_lay'), ('swp', 'port_swap_b'), ('bck', 'port_bck'), ('res', 'port_res'), ('flt', 'port_flt'), ('3d', 'port_3d'), ('btn', 'port_btn'))}


def screen(kind, buttons=(), to=(), title='', comment='', layout='', bottom=(), leave=(), ask='', back=1):
    """A table: 36 bytes and 31 names (settings_port.cpp fills in port_pick for each option)."""
    head = bytearray(36)
    head[0], head[1] = kind, len(buttons)
    head[13] = back
    if kind == 2 and buttons:  # radio buttons, with Cancel and OK
        head[2:4] = b'\x03\x01'
        head[5:5 + len(buttons)] = b'\x02' * len(buttons)
        head[14] = 1
    if layout:
        head[24], head[25], head[35] = 4, 2, 1
    elif ask:
        head[24] = 4
    names = [''] * 31
    names[0] = ask
    names[2:2 + len(bottom)] = bottom
    names[5:5 + len(buttons)] = buttons
    names[13:13 + len(leave)] = leave
    names[16:16 + len(to)] = to
    if layout:
        names[24:31] = [layout, 'Port', 'CommonBG_U_00', 'PortBG_U_00', 'IconPort', title, comment]
    return bytes(head) + b''.join(n.encode() + (b'\n' if len(n) < 16 else b'') for n in names)


def list_with_arrows(like, n, which):
    """A page of «Other settings», which slides to the next one with its arrows, with n games in place of the
    three buttons and without the numbers above. (which: of the two lists)"""
    parts, out = sections_of(like), []
    # the arrows, the first two: a table has room for what the first eight do
    named = {name_of(p): i for i, p in enumerate(parts) if p[:4] == b'pan1'}
    arrows = parts[named['Arrow']:named['N_R_ArrowR_00'] + 2]
    assert len(arrows) == 5 and arrows[1][:4] == b'pas1' and arrows[4][:4] == b'pae1'
    del parts[named['Arrow']:named['N_R_ArrowR_00'] + 2]
    parts[named['Scroll']:named['Scroll']] = arrows
    for part in parts:
        name = name_of(part) if part[:4] == b'pan1' else ''
        if part[:4] == b'wnd1' or name.startswith('NN_T_Page') or name in ('N_I_Button_01', 'N_I_Button_02'):
            continue
        if part[:4] == b'pae1' and out[-1][:4] == b'pas1':  # nothing is left in it
            out.pop()
            continue
        if name == 'N_I_Button_00':
            for i in range(n):
                row = bytearray(part)
                rename(row, f'N_I_P{which}{i:02}_00')
                place(row, x=GRID[i][0], y=GRID[i][1])
                out.append(row)
            continue
        out.append(part)
    there = {name_of(p) for p in out if p[:4] == b'pan1'}
    for part in out:
        if part[:4] == b'grp1' and part[8:24].rstrip(b'\0') == b'Group_00':
            names = [part[i:i + 16].rstrip(b'\0').decode() for i in range(28, len(part), 16)]
            assert set(names) <= there, f'the group has {names}'
    return layout_of(like, out)


def pages():
    def of(name, buttons, to, title, before, back=1):
        which = [n for n, _ in BIG].index(name)
        return screen(1, buttons, to, title, 'port_comm' if title == 'port_title' else title + '_c', f'Port_D_{which:02}', ['base_2b_back'], [before], back=back)

    pick = 'port_pick'
    return {
        'port_top': of('port_top', ['port_scr', 'port_img', 'port_pad', 'port_more_b', 'port_gam'], ['port_screens', 'port_image', 'port_controls', 'port_other', 'port_list'], 'port_title', 'top4btn', 0x0B),
        'port_screens': of('port_screens', ['port_lay', 'port_swap_b', 'port_bck', 'port_full_b'], [pick] * 4, 'port_scr', 'port_top'),
        'port_image': of('port_image', ['port_res', 'port_flt', 'port_3d', 'port_fps_b'], [pick] * 4, 'port_img', 'port_top'),
        'port_controls': of('port_controls', ['port_btn', 'port_set', 'port_tel', 'port_mic', 'port_cam'], ['port_keys', 'port_padset', pick, pick, pick], 'port_pad', 'port_top'),
        'port_padset': of('port_padset', ['port_mot_b', 'port_sen', 'port_stk', 'port_vib'], [pick] * 4, 'port_set', 'port_controls'),
        # Rosalina's button goes back to the first page: with its own, Settings waits for ever for the change
        'port_other': of('port_other', ['port_model', 'port_vol', 'port_dis', 'port_ros_b'], [pick, pick, pick, 'port_top'], 'port_more', 'port_top'),
        'port_keys': of('port_keys', ['port_chg', 'port_rst'], ['port_press', pick], 'port_btn', 'port_controls'),
        # settings_port.cpp gives it another button below when there is something to remove
        'port_game': of('port_game', [f'port_g_{i}' for i in ('lay', 'swp', 'bck', 'res', 'flt', '3d', 'btn', 'mot')], [pick] * 6 + ['port_keys', pick], 'port_gam_t', 'port_list'),
        # two, which give way to each other: settings_port.cpp fills in their games
        'port_list': screen(1, [], [], 'port_gam', 'port_list_c', 'Port_LA_01', ['base_2b_back'], ['port_top']),
        'port_list2': screen(1, [], [], 'port_gam', 'port_list_c', 'Port_LB_01', ['base_2b_back'], ['port_top']),
        'port_press': screen(2, ask='port_press', bottom=['dlg_2b_cancel', 'dlg_2b_ok'], leave=['port_keys', 'port_keys']),
        'port_pick': screen(2, YES_NO, [], 'port_swap', 'port_swap_c', 'Port_R_02', ['base_2b_cancel', 'base_2b_decide'], ['port_screens', 'port_screens']),
        'port_ask': screen(2, ask='port_ask', bottom=['dlg_2b_no', 'dlg_2b_yes'], leave=['port_other', 'port_other']),
    }


UNUSED = ['debug', 'language_tw', 'start_lang_tw', 'language_eu', 'start_lang_eu',
          'datamng_top_cn', 'net_bg24_top_cn', 'net_new_set_sac', 'net_new_set2_sac',
          '3d_qtm_dlg_pre', '3d_qtm_dlg_pre2']  # other countries' and the makers', and two that nothing opens: there is room for three more names


def romfs(source, out):
    source, out = Path(source), Path(out)
    drawings, icons_of = {}, {}

    read = {}

    def archive(name):
        if name in read:
            return dict(read[name])
        files = unpack(lz11((source / name).read_bytes()))
        for path, data in files.items():
            if (called := path.split('/')[-1][:-6]) in DRAWINGS and path.endswith('.bclim'):
                drawings[called] = max(drawings.get(called, b''), data, key=len)  # some names are used twice, for a small one too
            if any(called == i[1] for i in ICONS.values()) and path.endswith('.bclim'):
                icons_of.setdefault(called, data)
        read[name] = files
        return dict(files)

    home = source.resolve().parents[2] / 'home_menu/romfs'  # the HOME Menu's own

    def icon(name):
        whose, called = ICONS[name]
        for one in [home / 'launcher_LZ.bin', *sorted(home.glob('*_LZ.bin'))] if whose == 'home' else [f'{n}_LZ.bin' for n in ('button', 'up', 'layout', 'hud')]:
            if called in icons_of:
                break
            archive(one)
        return drawn(icons_of[called])

    def save(name, files):
        data = pack(files)
        assert unpack(data) == files
        packed = compress(data)
        assert lz11(packed) == data
        out.mkdir(parents=True, exist_ok=True)
        (out / name).write_bytes(packed)

    tables = archive('table_LZ.bin')
    folder = next(iter(tables)).rsplit('/', 1)[0] + '/'
    names = tables[folder + 'mset_table_file_name.bin']
    names = [names[i:i + 16].rstrip(b'\0').decode() for i in range(0, len(names), 16)]
    names = [n for n in names if n not in UNUSED]
    for name, table in pages().items():
        tables[f'{folder}{name}.bin'] = table
        names.append(name)
    tables[folder + 'mset_table_file_name.bin'] = b''.join(n.encode().ljust(16, b'\0') for n in names)
    first = tables[folder + 'top4btn.bin']  # the first screen: a sixth button
    fields = first[36:].split(b'\n')
    assert first[1] == 5 and fields[9] == b'top_nnid' and fields[10] == b'' and fields[21] == b'', 'the first screen is another'
    fields[10], fields[21] = b'port_tab', b'port_top'
    tables[folder + 'top4btn.bin'] = first[:1] + b'\6' + first[2:21] + b'\6' + first[22:36] + b'\n'.join(fields)
    save('table_LZ.bin', tables)

    files = archive('message_US_LZ.bin')
    for path in list(files):
        language = next((i for i, l in enumerate(LANGUAGES) if f'/{l}/' in path), None)
        if path.endswith('mset.msbt') and language is not None:
            files[path] = add_messages(files[path], {k: (v[1 + language], v[0]) for k, v in MESSAGES.items()})
    save('message_US_LZ.bin', files)

    files = archive('layout_LZ.bin')
    like = files['/./blyt/LanguageUS_D_00.bclyt']
    column = lambda pane, n: [(f'{pane}_{i:02}', None, {1: 28, 2: 58, 3: 74, 4: 90, 5: 91, 6: 98}[n] - i * {1: 0, 2: 64, 3: 56, 4: 48, 5: 37, 6: 32}[n]) for i in range(n)]
    for n, (page, icons) in enumerate(BIG):
        places = {8: [*((x, y) for y in (76, 12) for x in ROW.values()), (-48.75, -52), (48.75, -52)], 5: [(-74, 55), (74, 55), *((x, -30) for x in ROW.values())], 4: [(-74, 55), (74, 55), (-74, -30), (74, -30)], 3: [(-74, 55), (74, 55), (0, -30)], 2: [(-74, 12), (74, 12)]}[len(icons)]
        files[f'/./blyt/Port_D_{n:02}.bclyt'] = list_layout(like, [(f'N_I_{i[0]}_00', x, y) for i, (x, y) in zip(icons, places)])
    for which in 'AB':
        for n in range(1, len(GRID) + 1):
            files[f'/./blyt/Port_L{which}_{n:02}.bclyt'] = list_with_arrows(files['/./blyt/BasicTop_D_00.bclyt'], n, which)
            for path in list(files):
                if path.startswith('/./anim/BasicTop_D_00_'):
                    files[path.replace('BasicTop_D_00', f'Port_L{which}_{n:02}')] = files[path]
    # going back to the first screen (0x0B) plays this one of the page it leaves
    files['/./anim/Port_D_00_SpecialIn_00.bclan'] = files['/./anim/PareTop_D_00_SpecialIn_00.bclan']
    for n in (2, 3):
        files[f'/./blyt/Port_R_{n:02}.bclyt'] = list_layout(like, column('N_T_OnOff', n))
    for n in range(1, 7):
        files[f'/./blyt/Port_M_{n:02}.bclyt'] = list_layout(like, column('N_T_Many', n))
    top = sections_of(files['/./blyt/Top_D_02.bclyt'])
    named = {name_of(p): i for i, p in enumerate(top) if p[:4] == b'pan1'}
    more = bytearray(top[named['N_I_TopRBs_00']])
    rename(more, 'N_I_TopPt_00')
    top.insert(named['N_I_TopTs_00'] + 1, more)  # the last: they are numbered as they come
    for part in top:
        if part[:4] == b'pan1' and name_of(part) in ROW:
            place(part, x=ROW[name_of(part)])
        if part[:4] == b'grp1' and part[8:24].rstrip(b'\0') == b'Group_00':  # the group its animations act on
            struct.pack_into('<I', part, 24, struct.unpack_from('<I', part, 24)[0] + 1)
            part += b'N_I_TopPt_00'.ljust(16, b'\0')
            struct.pack_into('<I', part, 4, len(part))
    files['/./blyt/Top_D_02.bclyt'] = layout_of(files['/./blyt/Top_D_02.bclyt'], top)
    # Special_00 to _03: each button comes near as it is pressed. Ours, _04, is the last one's
    left, right, ours = ROW
    last = files['/./anim/Top_D_02_Special_03.bclan']
    near = lower_row(also_for(renamed(last, {right: ours}), left, right))
    for path in list(files):
        if re.search(r'/Top_D_02_\w+\.bclan$', path):
            files[path] = lower_row(also_for(files[path], left if path.endswith('Special_03.bclan') else right, ours))
    files['/./anim/Top_D_02_Special_04.bclan'] = near
    # and the page it opens, which appears in it meanwhile: Picture_02 for the first of the row, _03 for the second
    shown = '/./anim/Test_Top_Fade_02_Special_0%d.bclan'
    files[shown % 4] = lower_row(files[shown % 2], {'Picture_02': ROW[ours]})
    files[shown % 2] = lower_row(files[shown % 2], {'Picture_02': ROW[left]})
    files[shown % 3] = lower_row(files[shown % 3], {'Picture_03': ROW[right]})
    save('layout_LZ.bin', files)

    files = archive('button_LZ.bin')
    big = files['/./blyt/I_TopLBs.bclyt']
    for name in ('I_TopLBs', 'I_TopRBs'):
        files[f'/./blyt/{name}.bclyt'] = narrower(files[f'/./blyt/{name}.bclyt'])
    files['/./blyt/I_TopPt.bclyt'] = narrower(big_button(big, 'I_TopPt.bclim', BLUES))
    files['/./timg/I_TopPt.bclim'] = picture(fitted(icon('Port')), files['/./timg/I_TopDataMa.bclim'])
    for what in ('Select', 'Decide'):
        files[f'/./anim/I_TopPt_{what}.bclan'] = files[f'/./anim/I_TopLBs_{what}.bclan']
    for _, icons in BIG:
        for i, (name, colours) in enumerate(icons):
            files[f'/./blyt/I_{name}.bclyt'] = big_button(big, f'I_{name}.bclim', colours)
            if len(icons) == 8:
                files[f'/./blyt/I_{name}.bclyt'] = lower(narrower(files[f'/./blyt/I_{name}.bclyt']), 60, (42, 10), -17)
            if len(icons) == 5 and i > 1:  # as the first screen's lower row
                files[f'/./blyt/I_{name}.bclyt'] = narrower(files[f'/./blyt/I_{name}.bclyt'])
            files[f'/./timg/I_{name}.bclim'] = picture(fitted(icon(name)), files['/./timg/I_TopDataMa.bclim'])
            for what in ('Select', 'Decide'):
                files[f'/./anim/I_{name}_{what}.bclan'] = files[f'/./anim/I_TopLBs_{what}.bclan']
    for which, mark in zip('AB', GAME_MARKS):  # 256x256, RGB565: settings_port.cpp finds it and draws in it, as PortPicture
        foot = bytearray(files['/./timg/I_TopDataMa.bclim'][-0x28:])
        size = 256 * 256 * 2
        struct.pack_into('<I', foot, 0x0C, size + 0x28)
        struct.pack_into('<HHB', foot, 0x1C, 256, 256, 5)
        struct.pack_into('<I', foot, 0x24, size)
        files[f'/./timg/PortGames{which}.bclim'] = mark + bytes(size - len(mark)) + foot
        for i in range(len(GRID)):
            files[f'/./blyt/I_P{which}{i:02}.bclyt'] = game_tile(big, f'PortGames{which}.bclim', i)
            for what in ('Select', 'Decide'):
                files[f'/./anim/I_P{which}{i:02}_{what}.bclan'] = files[f'/./anim/I_TopLBs_{what}.bclan']
    save('button_LZ.bin', files)

    files = archive('up_LZ.bin')
    files['/./blyt/IconPort.bclyt'] = with_texture(files['/./blyt/IconSound.bclyt'], 'I_Sound.bclim', 'I_Port.bclim')
    files['/./timg/I_Port.bclim'] = picture(fitted(icon('Port'), 28, 28), files['/./timg/I_Sound.bclim'])
    files['/./blyt/PortBG_U_00.bclyt'] = with_picture(files['/./blyt/TextBG_U_00.bclyt'], 'PortPicture.bclim')
    files['/./anim/PortBG_U_00_TextFadeIn.bclan'] = files['/./anim/TextBG_U_00_TextFadeIn.bclan']
    # 512x256, RGBA8: settings_port.cpp finds it by its first bytes (its first dots, which can't be seen) and draws in it
    foot = bytearray(files['/./timg/UpWndwLT.bclim'][-0x28:])
    size = 512 * 256 * 4
    struct.pack_into('<I', foot, 0x0C, size + 0x28)
    struct.pack_into('<HHB', foot, 0x1C, 512, 256, 9)
    struct.pack_into('<I', foot, 0x24, size)
    files['/./timg/PortPicture.bclim'] = MARK + bytes(size - len(MARK)) + foot
    save('up_LZ.bin', files)

    for name in ('hud_LZ.bin', 'base_LZ.bin', 'dialog_LZ.bin', 'helper_LZ.bin'):
        if len(drawings) < len(DRAWINGS):
            archive(name)
    assert len(drawings) == len(DRAWINGS), f'without {set(DRAWINGS) - set(drawings)}'
    (out.parent / 'port-pictures.bin').write_bytes(b''.join(n.encode().ljust(16, b'\0') + light_and_alpha(d) for n, d in sorted(drawings.items())))


HOOKS = {
    0x00210a30: 'port_top_event',  # the first screen: its own class knows five buttons
    0x00231174: 'port_first',   # the screens are loaded and the first one is chosen
    0x00235d20: 'port_moves',   # the animations of a screen are loaded
    0x00197fec: 'port_change',  # one screen gives way to another
    0x0023a01c: 'port_back',    # back in the first screen: the page left goes into its button
    0x0021e5d8: 'port_enter',   # a screen of the plain class is entered
    0x0021e90c: 'port_event',   # something is pressed there
    0x00216d5c: 'port_frame',   # each frame, also with a notice open
}

if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[1] == 'romfs':
        romfs(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 3 and sys.argv[1] == 'hooks':
        from menu_hooks import insert
        insert(sys.argv[2], HOOKS, {'port_enter', 'port_top_event', 'port_moves', 'port_change', 'port_back'})
    else:
        sys.exit(__doc__)
