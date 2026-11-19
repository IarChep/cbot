import json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from tg import call
CHAT = int(sys.argv[1])
sent_ids = []

def try_send(datas, label):
    """One message, one button per data string (rows of 8). Returns (ok, error, echoed list)."""
    rows, row = [], []
    for i, d in enumerate(datas):
        row.append({'text': str(i), 'callback_data': d})
        if len(row) == 8: rows.append(row); row = []
    if row: rows.append(row)
    r = call('sendMessage', chat_id=CHAT, text=f'cbot callback probe: {label}', reply_markup={'inline_keyboard': rows},
             disable_notification=True)
    if not r.get('ok'): return False, r.get('description'), None
    sent_ids.append(r['result']['message_id'])
    echo = [b['callback_data'] for rw in r['result']['reply_markup']['inline_keyboard'] for b in rw]
    return True, None, echo

def find_bad(items, label):
    """Bisect: which single items are rejected. Each item is a data string."""
    ok, err, echo = try_send(items, label)
    if ok:
        changed = [(a, b) for a, b in zip(items, echo) if a != b]
        return [], changed
    if len(items) == 1: return [(items[0], err)], []
    m = len(items) // 2
    b1, c1 = find_bad(items[:m], label)
    b2, c2 = find_bad(items[m:], label)
    return b1 + b2, c1 + c2

def report(name, bad, changed):
    print(f'== {name}: rejected {len(bad)}, altered {len(changed)}')
    for d, e in bad[:40]: print('   rejected', repr(d), e)
    for a, b in changed[:40]: print('   altered ', repr(a), '->', repr(b))

# 1. every ASCII code point, as 'x'+c (so leading/trailing position is not the variable)
ascii_items = ['x' + chr(c) + 'x' for c in range(128)]
bad, ch = [], []
for part in (ascii_items[:64], ascii_items[64:]):
    b, c = find_bad(part, 'ascii'); bad += b; ch += c
report('ASCII 0x00-0x7F (inside)', bad, ch)

# 2. edge positions and special strings
special = {
  'leading space': ' ab', 'trailing space': 'ab ', 'only space': ' ', 'leading NUL': '\x00ab', 'trailing NL': 'ab\n',
  'CRLF': 'a\r\nb', 'C1 U+0085': 'a\u0085b', 'C1 U+009F': 'a\u009fb', 'BOM U+FEFF': '﻿ab', 'ZWSP': 'a​b',
  'nonchar U+FFFE': 'a￾b', 'nonchar U+FFFF': 'a￿b', 'U+10FFFF': 'a\U0010ffffb', 'decomposed e+acute': 'é',
  'precomposed e-acute': 'é', 'RTL override': 'a‮b', 'private use U+E000': 'ab',
}
bad, ch = find_bad(list(special.values()), 'special')
names = {v: k for k, v in special.items()}
report('special', [(names[d] + ' ' + repr(d), e) for d, e in bad], [(names[a], b) for a, b in ch])

# 3. lengths: bytes vs chars
lens = {'64 x 1B': 'a' * 64, '65 x 1B': 'a' * 65, '32 x 2B (64B)': 'Ж' * 32, '33 x 2B (66B)': 'Ж' * 33,
        '21 x 3B (63B)+a': '中' * 21 + 'a', '16 x 4B (64B)': '\U0001F600' * 16, '17 x 4B (68B)': '\U0001F600' * 17,
        '64 x 0x01': '\x01' * 64, '64 x 0x7F': '\x7f' * 64}
for k, v in lens.items():
    ok, err, echo = try_send([v], 'len ' + k)
    print(f'== len {k}: {"ok" if ok else "REJECTED " + str(err)}{"" if not ok or echo[0] == v else " ALTERED"}')

json.dump(sent_ids, open(HERE + '/sent_ids.json', 'w'))
print('messages sent:', len(sent_ids))
