#!/usr/bin/env python3
"""Build a source-free pt-BR backlog and a private parallel table from GS-9183."""
import argparse
import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from wachlib.disc import open_disc


def unpack(block):
    """Decode one u24-sized byte-pair stream. Sector padding is not part of it."""
    size = int.from_bytes(block[:3], 'big')
    data = memoryview(block)[3:3 + size]
    if not size or len(data) != size:
        raise ValueError('bad compressed size')
    pos = 0
    result = bytearray()

    def byte():
        nonlocal pos
        if pos >= size:
            raise ValueError('truncated byte-pair block')
        pos += 1
        return data[pos - 1]

    while pos < size:
        pairs = {}
        key = 0
        while key < 256:
            run = byte()
            if run >= 128:
                key += run - 127
                if key == 256:
                    break
                run = 0
            if key + run >= 256:
                raise ValueError('dictionary overflow')
            for _ in range(run + 1):
                left = byte()
                if left != key:
                    pairs[key] = (byte(), left)  # stack order
                key += 1
        count = byte() * 256 + byte()
        if pos + count > size:
            raise ValueError('truncated symbol stream')
        for symbol in data[pos:pos + count]:
            stack = [symbol]
            while stack:
                symbol = stack.pop()
                if symbol in pairs:
                    stack.extend(pairs[symbol])
                    if len(stack) > 256:
                        raise ValueError('cyclic dictionary')
                else:
                    result.append(symbol)
                    if len(result) > 2 ** 20:
                        raise ValueError('oversized script')
        pos += count
    return bytes(result)


def offsets(data, start=0, alignment=1):
    end = int.from_bytes(data[start:start + 4], 'big')
    if not start < end <= len(data) or (end - start) % 4:
        raise ValueError('bad offset table')
    pointers = [p for p, in struct.iter_unpack('>I', data[start:end])] + [len(data)]
    if any(a >= b or a % alignment or b % alignment for a, b in zip(pointers, pointers[1:])):
        raise ValueError('invalid record boundaries')
    return pointers


# Slots reused by the Japanese 16x16 font instead of JIS symbols.
SPECIAL = {100: '烙', 101: '爛', 103: '刹', 104: '鬱', 112: '恍', 113: '靡',
           118: '憺', 119: '猥', 120: '蜘', 121: '蛛', 122: '邂', 123: '逅',
           124: '埃', 125: '贄', 126: '唸', 127: '拉', 128: 'β', 129: '璧',
           130: '軋', 131: '喘', 132: '酩', 134: '酊', 139: '攫'}


def glyph(x):
    if x in SPECIAL:
        return SPECIAL[x]
    if 140 <= x < 202:
        return '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz'[x - 140]
    for base, row in ((371, 16), (285, 5), (202, 4), (32, 1)):
        if x >= base:
            dy, dx = divmod(x - base, 94)
            return bytes((160 + row + dy, 161 + dx)).decode('euc_jp')
    raise ValueError(f'unknown control {x}')


def text(words):
    it = iter(words)
    out = []
    for code in it:
        if code in (6, 7):
            if next(it, None) is None:
                raise ValueError('missing command argument')
        elif code in (0, 1):
            out.append('\n' * (code + 1))
        else:
            out.append(glyph(code))
    return ''.join(out).strip()


def records(data):
    # Plain UI tables start with pointers; dialogue has a speaker bank first.
    start = 0 if data[4:6] == b'\0\0' else int.from_bytes(data[:4], 'big')
    ptr = offsets(data, start, 2)
    result = []
    for a, b in zip(ptr, ptr[1:]):
        words = struct.unpack(f'>{(b-a)//2}H', data[a:b])
        if len(words) < 2 or words[-1] not in (2, 3, 4, 5):
            raise ValueError(f'bad terminator at {b}')
        result.append(words)
    return result


SLOTS = {'MES_TLE.PS': [None], 'TITLE.PAC': [3], 'BUP_DATA.PAC': [4],
         'STDAT.PAC': [0], 'SHOPDATA.PAC': [0], 'OPMES.PAC': range(12),
         'VTKALL.PAC': range(18), 'TACTEVT.PAC': range(1, 118, 2)}


def scripts(disc):
    for name in sorted(r.display_name for r in disc.list_files()):
        slots = SLOTS.get(name)
        if re.fullmatch(r'EVTTK\d\d\.PAC', name):
            slots = [1]
        elif re.fullmatch(r'MM\d\d\.PS', name):
            slots = [2, 5, 9, 10]
        elif re.fullmatch(r'MEM\d\d\.PAC', name):
            slots = [2, 5, 9, 10, 11]
        if not slots:
            continue
        raw = disc.read_file(name)
        ptr = offsets(raw) if slots != [None] else None
        for slot in slots:
            block = raw if slot is None else raw[ptr[slot]:ptr[slot + 1]]
            data = unpack(block)
            if name == 'EVTTK58.PAC' and data[1924:] == b'\0\0':
                continue  # empty speaker bank, no records
            if name.startswith('MEM') and slot == 5 and data.endswith(b'\0\2\0\0'):
                data = data[:-2]
            yield (name, slot), data


def fields(name, slot, body):
    # Widths here are slots in fixed arrays, not pixel measurements.
    if name.startswith(('MM', 'MEM')) and slot == 9:
        return [(i, 10) for i in range(0, len(body), 10)]
    if name.startswith(('MM', 'MEM')) and slot in (10, 11):
        return ([(i, 12) for i in range(0, 468, 12)] +
                [(i, 48) for i in range(468, 2340, 48)])
    if name.startswith('MM') and slot == 2:
        return [(i, 16) for i in range(0, len(body), 16)]
    return [(0, None)]


def reference(body):
    it = iter(body)
    for x in it:
        if x in (6, 7):
            next(it, None)
        elif x > 201:
            return None
    value = text(body).replace('　', ' ')
    return value if re.search('[a-zA-Z]', value) else None


def extract(jp, en):
    seen = {}
    entries = []
    aliases = {}
    for key, data in jp.items():
        name, slot = key
        label = f'{name}:{slot if slot is not None else "root"}'
        if data in seen:
            aliases[label] = seen[data]
            continue
        seen[data] = label
        rows = records(data)
        refs = []
        # Patched save/menu tables include custom packed glyphs and appended code.
        custom = name == 'BUP_DATA.PAC' or (name.startswith('MM') and slot in (2, 9))
        if key in en and en[key] != data and not custom:
            refs = records(en[key])
            if len(refs) != len(rows):
                refs = []  # e.g. t148 re-paginates the opening
        for index, row in enumerate(rows):
            body = row[1:-1]
            other = refs[index][1:-1] if refs else ()
            speaker = None
            sid = row[0] & 0x7fff
            if sid and data[4:6] != b'\0\0' and sid * 24 + 4 <= int.from_bytes(data[:4], 'big'):
                bank = struct.unpack_from('>12H', data, 4 + (sid - 1) * 24)
                speaker = text(bank).strip() or None
            for pos, width in fields(name, slot, body):
                end = pos + width if width else None
                source = text(body[pos:end])
                if not source:
                    continue
                aligned = not width or len(other) == len(body)
                ref = reference(other[pos:end]) if aligned else None
                stem = name.split('.')[0].lower()
                ident = f'{stem}.{slot or 0:02}.{index:04}'
                if width:
                    ident += f'.{pos:04}'
                entries.append(dict(id=ident, context=f'{label}/{index}' + (f'+{pos}' if width else ''),
                                    speaker=speaker, original_jp=source, ref_en=ref,
                                    target_pt_br=None, max_width=width, control_codes=[], status='todo'))
    return entries, aliases


def public_table(table):
    return {**table, 'entries': [dict(e, original_jp=None, ref_en=None, speaker=None)
                                 for e in table['entries']]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--disc', required=True)
    parser.add_argument('--english')
    parser.add_argument('--publish', action='store_true', help='write sanitized backlog under strings/')
    args = parser.parse_args()
    destination = ROOT / 'strings/pt-BR.json'
    table = json.loads(destination.read_text(encoding='utf8'))
    with open_disc(args.disc) as disc:
        jp = dict(scripts(disc))
    en = {}
    if args.english:
        with open_disc(args.english) as disc:
            en = dict(scripts(disc))
    entries, aliases = extract(jp, en)
    if not entries:
        raise ValueError('no scripts found')
    old = {e['id']: e for e in table['entries']}
    if old and old.keys() != {e['id'] for e in entries}:
        raise ValueError('backlog IDs changed; reconcile manually')
    for entry in entries:
        previous = old.get(entry['id'], {})
        for field in ('target_pt_br', 'status', 'notes', 'max_width', 'max_lines', 'control_codes'):
            if field in previous:
                entry[field] = previous[field]
    table.update(entries=entries, notes='Source and speaker names: cache/strings/pt-BR.json (extract_pac.py).')
    cache = ROOT / 'cache/strings'
    cache.mkdir(parents=True, exist_ok=True)
    for path, obj in [(cache / 'pt-BR.json', table), (cache / 'aliases.json', aliases)]:
        path.write_text(json.dumps(obj, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    if args.publish:
        if any(e.get('target_pt_br') or e['status'] != 'todo' for e in old.values()):
            raise ValueError('refusing to overwrite translations')
        destination.write_text(json.dumps(public_table(table), ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    print(len(jp), 'blocks,', len(aliases), 'aliases,', len(entries), 'entries,',
          sum(bool(e['ref_en']) for e in entries), 'references')


if __name__ == '__main__':
    main()
