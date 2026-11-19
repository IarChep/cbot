import json, os, sys, random, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from tg import call
CHAT = int(sys.argv[1])
for mid in json.load(open(HERE + '/sent_ids.json')):
    call('deleteMessage', chat_id=CHAT, message_id=mid)

def rand_utf8(nbytes, seed):
    # dense mixed UTF-8 like an encoder would emit: random code points of all widths, no surrogates
    rnd, s, n = random.Random(seed), '', 0
    while True:
        w = rnd.choice([1, 2, 3, 4])
        cp = {1: lambda: rnd.randrange(0, 0x80), 2: lambda: rnd.randrange(0x80, 0x800),
              3: lambda: rnd.choice([rnd.randrange(0x800, 0xD800), rnd.randrange(0xE000, 0x10000)]),
              4: lambda: rnd.randrange(0x10000, 0x110000)}[w]()
        if n + w > nbytes: break
        s += chr(cp); n += w
    return s + 'a' * (nbytes - n)

probes = {
  'C0 0x00-0x3F': ''.join(map(chr, range(0x00, 0x40))),
  'ASCII 0x40-0x7F': ''.join(map(chr, range(0x40, 0x80))),
  'edges': '￾￿﻿퟿�\U0010ffff\U0001fffe\x00',
  'dense random A': rand_utf8(64, 1),
  'dense random B': rand_utf8(64, 2),
  'single NUL': '\x00',
}
for k, v in probes.items(): assert len(v.encode()) <= 64, k
rows = [[{'text': k, 'callback_data': v}] for k, v in probes.items()]
r = call('sendMessage', chat_id=CHAT, text='cbot: нажми каждую из 6 кнопок по разу (проверка, что данные возвращаются без изменений)',
         reply_markup={'inline_keyboard': rows})
assert r['ok'], r
json.dump({'mid': r['result']['message_id'], 'probes': probes}, open(HERE + '/press.json', 'w'))
# drain old updates so we only see presses
ups = call('getUpdates', timeout=0)['result']
off = ups[-1]['update_id'] + 1 if ups else 0
got, end = {}, time.time() + 600
inv = {v: k for k, v in probes.items()}
while len(got) < len(probes) and time.time() < end:
    for u in call('getUpdates', offset=off, timeout=50).get('result', []):
        off = u['update_id'] + 1
        q = u.get('callback_query')
        if not q: continue
        d = q.get('data')
        name = inv.get(d)
        call('answerCallbackQuery', callback_query_id=q['id'], text=('OK: ' + name) if name else 'MISMATCH')
        if name: got[name] = 'exact'
        else:
            got.setdefault('MISMATCH', []).append(repr(d)[:200]) if False else print('MISMATCH received', repr(d)[:200], flush=True)
        print('press:', name or '???', flush=True)
print('result:', got, 'missing:', [k for k in probes if k not in got])
