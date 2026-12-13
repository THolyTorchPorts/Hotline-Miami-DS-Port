#!/usr/bin/env python3
"""spk.py - v1.9 SPIKES: worst drawn frames per room from the PERFLOG logs (PF windows + " SPK" lines).
usage: spk.py LOG... [--fade N] [--thr MS] [--json out.json] [--detail]
Room entry = the SPK/PF line whose z18 (room change zone) is > 100 ms or the first line of a room; frames with f - entry <= --fade (default 8 drawn frames:
fade-out hold 4 vblanks + 8 fade = ~6 drawn frames) are excluded ("after the room-entry fade").  C max = worst SPK C after the fade (frames >= SPK_THR_MS=24 are logged);
if none, the PF window max (windows after the first of the room) is used and marked '<24'.
"""
import sys, re, json, argparse, collections
ids = {}
for l in open('/home/claude/port/gen/gm_ids.h'):
    m = re.match(r'#define RM_(\w+) (\d+)', l)
    if m: ids[int(m.group(2))] = m.group(1)
ap = argparse.ArgumentParser(); ap.add_argument('logs', nargs='+'); ap.add_argument('--fade', type=int, default=8)
ap.add_argument('--thr', type=float, default=28.0); ap.add_argument('--json'); ap.add_argument('--detail', action='store_true')
a = ap.parse_args()
SPK = re.compile(r' SPK f(\d+) r(\d+) C(\d+) L(\d+) D(\d+) P(\d+) S(\d+) \| (.*)')
PF = re.compile(r'PF f(\d+) r(\d+) v(\d+) w(\d+) late(\d+) L(\d+)/(\d+) D(\d+)/(\d+) P(\d+)/(\d+) S(\d+)/(\d+) C(\d+)/(\d+)')
rooms = collections.OrderedDict()
for path in a.logs:
    entry = {}; seen = {}; pfwin = collections.defaultdict(int)
    for l in open(path, errors='replace'):
        m = PF.match(l)
        if m:
            v = list(map(int, m.groups())); r = v[1]; f = v[0]
            d = rooms.setdefault(r, dict(spk=[], pf=[], wins=0, entry=None))
            d['wins'] += 1
            if d['wins'] > 1: d['pf'].append(v[14] / 10.0)
            continue
        m = SPK.match(l)
        if m:
            f, r, C, L, D, P, S = map(int, m.groups()[:7]); rest = m.group(8)
            d = rooms.setdefault(r, dict(spk=[], pf=[], wins=0, entry=None))
            z18 = re.search(r' z18:(\d+)', rest)
            if (z18 and int(z18.group(1)) > 1000) or d['entry'] is None or f - d['entry'] > 1000000:
                if d['entry'] is None or (z18 and int(z18.group(1)) > 1000): d['entry'] = f
            d['spk'].append((f, C / 10.0, L / 10.0, D / 10.0, P / 10.0, S / 10.0, rest))
out = collections.OrderedDict()
for r, d in rooms.items():
    nm = ids.get(r, 'r%d' % r)
    e = d['entry'] if d['entry'] is not None else -1
    late = [s for s in d['spk'] if s[0] - e > a.fade]
    cm = max([s[1] for s in late], default=0)
    pfm = max(d['pf'], default=0)
    out[nm] = dict(cmax=max(cm, pfm), spk_max=cm, pf_max=pfm, n28=sum(1 for s in late if s[1] >= a.thr), n24=len(late), top=sorted(late, key=lambda s: -s[1])[:3])
if a.json: json.dump({k: {x: y for x, y in v.items() if x != 'top'} for k, v in out.items()}, open(a.json, 'w'), indent=1)
print('| room | C max (ms, after fade) | frames >= %.0f ms | frames >= 24 ms | worst frame cause |' % a.thr); print('|---|---|---|---|---|')
for nm, v in out.items():
    if nm in ('Devolver',) or not v['pf_max'] and not v['spk_max']: continue
    t = v['top'][0] if v['top'] else None
    cause = ''
    if t: cause = 'f%d C%.1f L%.1f D%.1f P%.1f S%.1f | %s' % (t[0], t[1], t[2], t[3], t[4], t[5], t[6][:150])
    print('| %s | %.1f | %d | %d | %s |' % (nm.replace('rm', '', 1), v['cmax'], v['n28'], v['n24'], cause))
    if a.detail:
        for t in v['top'][1:]: print('|  | | | | f%d C%.1f L%.1f D%.1f P%.1f S%.1f | %s |' % (t[0], t[1], t[2], t[3], t[4], t[5], t[6][:150]))
