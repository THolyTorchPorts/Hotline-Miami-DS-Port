#!/usr/bin/env python3
"""gen_sweep.py - build sweep.txt (input of runtime/gm_perf_gov.c's sweep driver) from the GameMaker project's room files.

usage: gen_sweep.py [--set main|extra|all] [--frames N] [--rooms regex] [--src DIR] > sweep.txt

One line per room:  <room> <drawn frames> @<rel>:<cmd> ...   (rel = drawn frames after entering the room)
Scenario per gameplay room (enemies > 0):
  phase A (calm): the player is where the story puts him (placed in the room) or, for upper floors, spawned next to the
                  stairs / elevator / teleporter (objTeleporter / objTransitioner / objElevator / objLadder).
  phase B (action): at ~40% of the run the player is teleported (nearest free spot) into the middle of the enemies
                  -> full alert, gunfire, player death, blood.
  phase C (carnage, default; --no-carnage skips it): from ~55% bullets are dropped on the enemies and on glass panels
                  (objBullet exactly like a shot) -> natural kills = death animations, corpses, blood, gore pieces, shards.
Rooms without enemies (stores, bars, apartments, story rooms, hospital, janitors...) just run N frames after entering.
"""
import re, os, sys, collections, argparse

SRC = '/home/claude/hm/hotline_miami_source/'

MAIN = """rmTutorial rmTrainstationEntrance rmTrainstationDownstairs rmAlley rmApartment1Entrance rmApartment1Upstairs rmStore1 rmPizzaHut1
rmApartment2Entrance rmApartment2Upstairs rmVideoStore1 rmHouse1Downstairs rmHouse1Upstairs rmBar1 rmHouse5Downstairs rmHouse5Upstairs rmStore2
rmHouse2Downstairs rmHouse2Upstairs rmPizzaHut2 rmHotelEntrance rmHotelSuite rmVideoStore2 rmBuildingFloor1 rmBuildingFloor2 rmBuildingFloor3
rmBuildingFloor4 rmPhoneHomEntrance rmPhoneHomUpstairs rmBoss2 rmBar2 rmHouse3Basement rmHouse3Downstairs rmHouse3Upstairs rmStore3
rmSwatDownstairs rmSwatUpstairs rmPizzaHut3 rmHouse4Left rmHouse4Middle rmHouse4Right rmHouse4Upstairs rmVideoStore3 rmOfficeEntrance
rmOfficeFloor2 rmOfficeFloor3 rmBar3 rmHospitalCutscene rmHospitalTopFloor rmHospitalEntrance rmPoliceHQFloor1 rmPoliceHQFloor2 rmPoliceHQFloor3
rmBossClubFloor1 rmBossClubFloor2 rmBossClubFloor3 rmMansionEntrance rmMansionMainHall rmMansionBalcony rmMCBar rmNoodleShop rmArcadeDownstairs
rmArcadeUpstairs rmPhoneHomEntranceBiker rmPhoneHomUpstairsBiker rmJanitors rmHideout rmSecretSewer rmOldHotel
rmDream1 rmDream2 rmDream3 rmMCSequence2 rmMCSequence2Downstairs rmMCSequence3 rmMCSequence3Downstairs rmMCSequence4 rmMCSequence4Downstairs""".split()
SEQ = ['rmSequence%d' % n for n in range(1, 15)] + ['rmSequence%dDownstairs' % n for n in range(1, 15)] + ['rmSequence12b', 'rmSequence12bDownstairs', 'rmSequence12c']
MAIN += SEQ
EXTRA = ['rmNew%d' % n for n in (2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)] + ['rmTestLevel%d' % n for n in range(1, 11)] + ['rmTestRoom', 'rmTrailer', 'rmEurogamer', 'rmHighballer']

def load():
    par = {}
    od = SRC + 'objects'
    for f in os.listdir(od):
        s = open(od + '/' + f).read(); n = f.split('.')[0]
        m = re.search(r'<parentName>(.*?)</parentName>', s); par[n] = m.group(1) if m else None
    def isa(n, a):
        g = 0
        while n and n in par and g < 40:
            if n == a: return True
            n = par[n]; g += 1
        return False
    info = {}
    for f in sorted(os.listdir(SRC + 'rooms')):
        n = f.split('.')[0]; s = open(SRC + 'rooms/' + f).read()
        w = int(re.search(r'<width>(\d+)', s).group(1)); h = int(re.search(r'<height>(\d+)', s).group(1))
        ins = [(o, int(x), int(y)) for o, x, y in re.findall(r'<instance objName="(\w+)" x="(-?\d+)" y="(-?\d+)"', s)]
        en = [(o, x, y) for o, x, y in ins if (isa(o, 'objEnemy') or isa(o, 'objMiscEnemy') or isa(o, 'objBoss') or o.startswith('objPolice') and not any(k in o for k in ('Desk', 'Hat', 'Tape', 'Sofa', 'Armchair', 'Read', 'Talk')))]
        pl = [(o, x, y) for o, x, y in ins if o in ('objPlayerMouse', 'objPlayerMouseHouse', 'objPlayerBiker', 'objPlayerBikerHouse', 'objPlayerHospital')]
        st = [(o, x, y) for o, x, y in ins if o in ('objTeleporter', 'objTransitioner', 'objElevator', 'objLadder')]
        info[n] = dict(w=w, h=h, ins=ins, en=en, pl=pl, st=st)
    return info

NOMASK = False   # v1.9 SPIKES: --nomask: destroy the mask-selection menu at +30 (the sweep's ENTER never dismisses it: mask-menu hardware path would stay on)
def line(room, i, frames, carnage=True):
    n = i['en']
    cmds = []
    T = frames
    if not n:
        if not i['pl'] and room.startswith('rmHospital'):
            cmds.append('@25:spawn:objPlayerHospital:%d:%d' % (i['w'] // 2, i['h'] - 80))
        return '%s %d %s' % (room, T, ' '.join(cmds))
    cx = sum(x for _, x, _ in n) // len(n); cy = sum(y for _, _, y in n) // len(n)
    # centroid is often inside a wall/table: aim at the enemy closest to the centroid
    o, ex, ey = min(n, key=lambda e: (e[1] - cx) ** 2 + (e[2] - cy) ** 2)
    if any(o == 'objPlayerMouse' for o, _, _ in i['pl']):
        cmds.append('@100:in:ENTER:1'); cmds.append('@106:in:ENTER:0')   # dismiss the mask selection menu of a level's first floor
    if NOMASK: cmds.append('@30:destroy:objMaskMenu')
    if not i['pl']:
        obj = 'objPlayerBiker' if room in ('rmArcadeUpstairs', 'rmPhoneHomUpstairsBiker') else 'objPlayerMouse'
        if i['st']:
            _, sx, sy = i['st'][0]
            # a little towards the room centre from the stairs
            sx += 24 if sx < i['w'] // 2 else -24; sy += 16 if sy < i['h'] // 2 else -16
        else:
            sx, sy = i['w'] // 2, i['h'] - 64
        cmds.append('@20:spawnfree:%s:%d:%d' % (obj, sx, sy))
    cmds.append('@%d:tpfree:%d:%d' % (int(T * 0.4), ex, ey + 20))
    if carnage:
        # carnage phase: bullets dropped on the enemies (natural kills: bodies, blood, gore) and on glass panels (shards)
        k = max(1, (len(n) + 4) // 5)
        for t in range(int(T * 0.55), int(T * 0.95), 15):
            cmds.append('@%d:shoot:%d' % (t, k))
        cmds.append('@%d:shootglass:4' % int(T * 0.6)); cmds.append('@%d:shootglass:4' % int(T * 0.8))
    return '%s %d %s' % (room, T, ' '.join(cmds))

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--set', default='main'); ap.add_argument('--frames', type=int, default=480)
    ap.add_argument('--scene-frames', type=int, default=240); ap.add_argument('--rooms', default=''); ap.add_argument('--no-carnage', action='store_true'); ap.add_argument('--nomask', action='store_true')
    a = ap.parse_args()
    NOMASK = a.nomask
    info = load()
    rooms = MAIN if a.set == 'main' else EXTRA if a.set == 'extra' else MAIN + EXTRA
    for r in rooms:
        if a.rooms and not re.search(a.rooms, r): continue
        if r not in info: continue
        i = info[r]
        fr = a.frames if i['en'] else a.scene_frames
        print(line(r, i, fr, not a.no_carnage))
