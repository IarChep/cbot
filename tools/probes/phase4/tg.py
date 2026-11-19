import json, os, sys, urllib.request
TOKEN = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../../bot/config.json')))['token']
def call(method, **params):
    req = urllib.request.Request(f'https://api.telegram.org/bot{TOKEN}/{method}',
        data=json.dumps(params).encode(), headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(req, timeout=40) as r: return json.load(r)
    except urllib.error.HTTPError as e: return json.load(e)
if __name__ == '__main__':
    me = call('getMe'); print('bot:', me['result']['username'])
    ups = call('getUpdates', timeout=0)
    chats = {}
    for u in ups.get('result', []):
        for k in ('message', 'callback_query', 'edited_message'):
            m = u.get(k)
            if m:
                ch = (m.get('message') or m).get('chat') or {}
                chats[ch.get('id')] = (ch.get('type'), ch.get('username') or ch.get('title'))
    print('updates:', len(ups.get('result', [])), 'chats:', chats)
    print(call('getWebhookInfo')['result'].get('url') or 'no webhook')
