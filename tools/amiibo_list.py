"""The list of amiibo (ID, name, series) the HOME Menu's amiibo picker offers to create (F6:
home_menu/amiibo_picker.h): from the public AmiiboAPI database (its GitHub repository: amiiboapi.com
itself no longer answers), written to dist/amiibo-list.txt
(one per line: 16 hex digits, tab, name, tab, series). Only names and IDs: no amiibo data.

    python tools/amiibo_list.py [--out dist/amiibo-list.txt]
"""
import argparse
import json
import sys
import urllib.request
from pathlib import Path

URL = 'https://raw.githubusercontent.com/N3evin/AmiiboAPI/master/database/amiibo.json'


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--out', default=str(Path(__file__).resolve().parent.parent / 'dist' / 'amiibo-list.txt'))
    args = parser.parse_args()
    request = urllib.request.Request(URL, headers={'User-Agent': 'amiibo-list/1.0'})
    with urllib.request.urlopen(request, timeout=60) as r:
        data = json.load(r)
    rows = set()
    series_names = {k.lower(): v for k, v in data.get('amiibo_series', {}).items()}
    for key, a in data.get('amiibos', {}).items():
        hex_id = key.lower().removeprefix('0x') if hasattr(str, 'removeprefix') else key.lower()[2:]
        if len(hex_id) != 16:
            continue
        name = ' '.join(a.get('name', '').split())
        series = ' '.join(series_names.get('0x' + hex_id[12:14], '').split())
        rows.add('\t'.join((hex_id, name, series)))
    if not rows:
        sys.exit('amiibo_list: the database answered no amiibo')
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text('\n'.join(sorted(rows, key=lambda r: (r.split('\t')[2].lower(), r.split('\t')[1].lower()))) + '\n',
                   encoding='utf-8')
    print(f'amiibo_list: {len(rows)} amiibo -> {out}')


if __name__ == '__main__':
    main()
