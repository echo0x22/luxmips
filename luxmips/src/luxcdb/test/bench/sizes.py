# SPDX-License-Identifier: GPL-2.0-only
# sizes.py GAMES_JSON N -> latest release size/url/sha256 for the first N games (ContentDB order)
import json, sys, time, urllib.request
g = json.load(open(sys.argv[1]))
rows = []
for p in g[:int(sys.argv[2])]:
    url = 'https://content.luanti.org/api/packages/%s/%s/releases/' % (p['author'], p['name'])
    for attempt in range(4):
        try:
            rel = json.load(urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'luxanti-study'}), timeout=20))
            break
        except Exception as e:
            time.sleep(2)
    else:
        print('FAILED', url, flush=True); continue
    r = [x for x in rel if x['id'] == p['release']] or rel[:1]
    if r:
        rows.append((r[0].get('size') or 0, p['author'] + '/' + p['name'], r[0]['url'], r[0].get('sha256') or ''))
        print('%8.1f MB  %-36s %s %s' % (rows[-1][0] / 1e6, rows[-1][1], rows[-1][2], rows[-1][3][:16]), flush=True)
sz = sorted(s for s, *_ in rows)
print('n', len(sz), 'min %.1f median %.1f max %.1f sum %.0f MB' % (sz[0] / 1e6, sz[len(sz) // 2] / 1e6, sz[-1] / 1e6, sum(sz) / 1e6))
