"""Writes docs/site/games.json, the games of the compatibility page, from GameTDB's list of titles.

    python tools/make_game_list.py 3dstdb.txt      (https://www.gametdb.com/3dstdb.txt?LANG=EN)

One entry per game: [cover id, name, regions, 1 if its cover is the eShop's frame]. How each one works is written by hand in docs/site/compatibility.json."""
import json, re, sys, unicodedata
from pathlib import Path

ORDER = 'EPAJKW'
REGION = {'E': 'U', 'P': 'E', 'A': 'UEJ', 'J': 'J', 'K': 'K', 'W': 'T', 'C': 'C'}   # the rest are European languages


def key(name):
    name = ''.join(c for c in unicodedata.normalize('NFD', name.lower()) if not unicodedata.combining(c))
    return re.sub(r'[\W_]+', '', name)


def main():
    root = Path(__file__).resolve().parent.parent / 'docs' / 'site'
    shown = json.loads((root / 'compatibility.json').read_text(encoding='utf8'))
    found = re.findall(r'^([A-Z0-9]{4}) = (.+?)\s*$', Path(sys.argv[1]).read_text(encoding='utf8'), re.M)
    group, of_name = {}, {}
    for title, name in found:
        if re.search(r'\b(demo|update)\b', name, re.I) and title not in shown:
            continue
        known = group.get(title[:3]) or of_name.get(key(name)) or []        # other regions, by code or by name
        known.append((title, name))
        group[title[:3]] = of_name[key(name)] = known
    out, seen = [], set()
    before = root / 'games.json'
    framed = {e[0] for e in json.loads(before.read_text(encoding='utf8')) if len(e) > 3} if before.exists() else set()
    for entries in group.values():
        if id(entries) in seen:
            continue
        seen.add(id(entries))
        entries.sort(key=lambda e: (e[0] not in shown, ORDER.find(e[0][3]) % 99))
        title, name = entries[0]
        regions = ''.join(r for r in 'UEJKTC' if any(r in REGION.get(i[3], 'E') for i, _ in entries))
        out.append([title, shown.get(title, {}).get('name', name), regions] + ([1] if title[0] in 'CGHJKLMNQRSTUP' or title in framed else []))
    out.sort(key=lambda e: key(e[1]))
    for title in set(shown) - {e[0] for e in out}:
        sys.exit(f'{title} is not in the list')
    (root / 'games.json').write_text('[\n' + ',\n'.join(json.dumps(e, ensure_ascii=False, separators=(',', ':')) for e in out) + '\n]\n', encoding='utf8', newline='\n')
    print(len(out), 'games')


main()
