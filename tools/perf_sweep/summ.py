#!/usr/bin/env python3
"""summ.py - summarise melonDS sweep logs (PF / OS / OD / CEN / CED lines of the PERFLOG build) per room.

usage:
  summ.py LOG [LOG...] [--ids gen/gm_ids.h] [--json out.json] [--md] [--sort cost|name|order]
  summ.py --cmp before.json after.json [--top 10]

Per room (first PF window after every room change is skipped: it contains the room load / fade):
  win = number of 60-drawn-frame windows, fps = 60*frames/vblanks, late = frames >= 3 vblanks, wv = worst frame in vblanks,
  L/D/P/S = logic / draw (incl. 3D submit) / 3D submit / sub-screen ms per drawn frame (avg), C = CPU ms per drawn frame (avg / max),
  inst = peak instance census (n total, dyn = dynamic, en enemies, body corpses, cos purely cosmetic) + top object types.
  L is per DRAWN frame = 2 logic steps at 30 fps.
"""
import sys, re, json, collections, argparse

def load_ids(path):
    m = {}
    for l in open(path):
        r = re.match(r'#define RM_(\w+) (\d+)', l)
        if r: m[int(r.group(2))] = r.group(1)
    return m

PF = re.compile(r'PF f(\d+) r(\d+) v(\d+) w(\d+) late(\d+) L(\d+)/(\d+) D(\d+)/(\d+) P(\d+)/(\d+) S(\d+)/(\d+) C(\d+)/(\d+)')

def parse(paths, ids):
    rooms = collections.OrderedDict(); prev = None
    cen = {}; ced = {}; os_ = collections.defaultdict(lambda: collections.defaultdict(list)); od_ = collections.defaultdict(lambda: collections.defaultdict(list))
    order = []
    cur = None; pend = None
    for path in paths:
        lines = open(path, errors='replace').read().split('\n')
        for k, l in enumerate(lines):
            m = PF.match(l)
            if m:
                v = list(map(int, m.groups())); r = v[1]
                if r != prev: prev = r; cur = None; continue
                nm = ids.get(r, 'r%d' % r)
                if nm not in rooms: rooms[nm] = []
                rooms[nm].append(v); cur = nm
                continue
            if l.startswith(' OS') or l.startswith(' OD'):
                if cur is None: continue
                tgt = os_ if l.startswith(' OS') else od_
                toks = l[4:].split()
                seen = {}
                for a in range(0, len(toks) - 1, 2):
                    try: seen[toks[a]] = int(toks[a + 1])
                    except ValueError: pass
                n = len(rooms[cur])
                for o, val in seen.items(): tgt[cur][o].append(val)
                continue
            m = re.match(r'CEN f(\d+) r(\d+) n(\d+) dyn(\d+) en(\d+) body(\d+) cos(\d+) \|(.*)', l)
            if m:
                f, r, n, dyn, en, body, cos = map(int, m.groups()[:7]); nm = ids.get(r, 'r%d' % r)
                c = cen.setdefault(nm, dict(n=0, dyn=0, en=0, body=0, cos=0, top='', f=0))
                c['en'] = max(c['en'], en); c['body'] = max(c['body'], body); c['cos'] = max(c['cos'], cos)
                ismax = n >= c['n']
                if ismax: c.update(n=n, dyn=dyn, top=m.group(8).strip(), f=f)
                pend = (nm, ismax)
                continue
            m = re.match(r'CED \|(.*)', l)
            if m and pend and pend[1]:
                cen[pend[0]]['dtop'] = m.group(1).strip(); pend = None
    res = collections.OrderedDict()
    for nm, d in rooms.items():
        n = len(d); vs = sum(x[2] for x in d); fr = 60 * n
        row = dict(win=n, fps=round(fr * 60.0 / vs, 1), wv=max(x[3] for x in d), late=sum(x[4] for x in d),
                   L=round(sum(x[5] for x in d) / n / 10, 1), D=round(sum(x[7] for x in d) / n / 10, 1), P=round(sum(x[9] for x in d) / n / 10, 1),
                   S=round(sum(x[11] for x in d) / n / 10, 1), C=round(sum(x[13] for x in d) / n / 10, 1), Cmax=round(max(x[14] for x in d) / 10, 1),
                   Lmax=round(max(x[6] for x in d) / 10, 1))
        c = cen.get(nm)
        if c: row.update(n=c['n'], dyn=c['dyn'], en=c['en'], body=c['body'], cos=c['cos'], top=c['top'], dtop=c.get('dtop', ''))
        for tag, src in (('os', os_), ('od', od_)):
            agg = {o: sum(v) / n / 10.0 for o, v in src.get(nm, {}).items()}
            row[tag] = ' '.join('%s %.1f' % (o, x) for o, x in sorted(agg.items(), key=lambda kv: -kv[1])[:4])
        res[nm] = row
    return res

def table(res, sort='cost', md=True):
    items = list(res.items())
    if sort == 'cost': items.sort(key=lambda kv: -kv[1]['C'])
    elif sort == 'name': items.sort()
    hdr = ['room', 'fps', 'late', 'wv', 'L', 'D', 'P', 'S', 'C avg', 'C max', 'inst', 'dyn', 'en', 'body', 'cos', 'top types', 'top step ms (OS)', 'top draw ms (OD)']
    out = []
    if md: out += ['| ' + ' | '.join(hdr) + ' |', '|' + '|'.join(['---'] * len(hdr)) + '|']
    for nm, r in items:
        row = [nm.replace('rm', '', 1), r['fps'], r['late'], r['wv'], r['L'], r['D'], r['P'], r['S'], r['C'], r['Cmax'], r.get('n', ''), r.get('dyn', ''),
               r.get('en', ''), r.get('body', ''), r.get('cos', ''), r.get('top', ''), r.get('os', ''), r.get('od', '')]
        out.append('| ' + ' | '.join(str(x) for x in row) + ' |' if md else '\t'.join(str(x) for x in row))
    return '\n'.join(out)

def cmp_tab(a, b, top):
    rows = []
    for nm in a:
        if nm in b: rows.append((nm, a[nm], b[nm]))
    rows.sort(key=lambda t: -t[1]['C'])
    out = ['| room | fps before | fps after | late b | late a | L b | L a | C avg b | C avg a | C max b | C max a | inst b | inst a | cos b | cos a |', '|' + '|'.join(['---'] * 15) + '|']
    for nm, x, y in rows[:top]:
        out.append('| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |' % (nm.replace('rm', '', 1), x['fps'], y['fps'], x['late'], y['late'], x['L'], y['L'], x['C'], y['C'], x['Cmax'], y['Cmax'], x.get('n', ''), y.get('n', ''), x.get('cos', ''), y.get('cos', '')))
    return '\n'.join(out)

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('logs', nargs='*'); ap.add_argument('--ids', default='/home/claude/port/gen/gm_ids.h')
    ap.add_argument('--json'); ap.add_argument('--md', action='store_true'); ap.add_argument('--sort', default='cost')
    ap.add_argument('--cmp', nargs=2); ap.add_argument('--top', type=int, default=10)
    a = ap.parse_args()
    if a.cmp:
        A = json.load(open(a.cmp[0])); B = json.load(open(a.cmp[1])); print(cmp_tab(A, B, a.top)); sys.exit(0)
    res = parse(a.logs, load_ids(a.ids))
    if a.json: json.dump(res, open(a.json, 'w'), indent=1)
    print(table(res, a.sort, a.md))
