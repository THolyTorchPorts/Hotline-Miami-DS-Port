"""Load a GameMaker Studio 1.x .gmx project into python structures."""
import os, re, xml.etree.ElementTree as ET

def _t(e, tag, d=None):
    v = e.find(tag)
    return v.text if v is not None and v.text is not None else d

def _ordered(root, section, item):
    out = []
    sec = root.find(section)
    if sec is None: return out
    for el in sec.iter(item):
        out.append(el.text.replace('\\', '/').split('/')[-1])
    return out

class Project:
    def __init__(self, path):
        self.dir = os.path.dirname(path)
        root = ET.parse(path).getroot()
        self.room_order = _ordered(root, 'rooms', 'room')
        self.object_order = _ordered(root, 'objects', 'object')
        self.script_order = _ordered(root, 'scripts', 'script')
        self.sprite_order = _ordered(root, 'sprites', 'sprite')
        self.sound_order = _ordered(root, 'sounds', 'sound')
        self.bg_order = _ordered(root, 'backgrounds', 'background')
        self.font_order = _ordered(root, 'fonts', 'font')
        self.paths = []
        self.timelines = _ordered(root, 'timelines', 'timeline')
        # constants
        self.constants = {}
        c = root.find('constants')
        if c is not None:
            for k in c.findall('constant'):
                self.constants[k.get('name')] = k.text
        self.scripts = {}
        for s in self.script_order:
            fn = os.path.join(self.dir, 'scripts', s)
            name = os.path.splitext(s)[0]
            try:
                self.scripts[name] = open(fn, encoding='utf-8', errors='replace').read()
            except FileNotFoundError:
                self.scripts[name] = ''
        self.script_names = [os.path.splitext(s)[0] for s in self.script_order]
        self.objects = {}
        for o in self.object_order:
            self.objects[o] = self.load_object(o)
        self.sprites = {}
        for s in self.sprite_order:
            self.sprites[s] = self.load_sprite(s)
        self.rooms = {}
        for r in self.room_order:
            self.rooms[r] = self.load_room(r)
        self.sounds = {}
        for s in self.sound_order:
            self.sounds[s] = self.load_sound(s)
        self.backgrounds = {}
        for b in self.bg_order:
            self.backgrounds[b] = self.load_bg(b)
        self.fonts = {}
        for f in self.font_order:
            self.fonts[f] = self.load_font(f)

    def load_object(self, name):
        r = ET.parse(os.path.join(self.dir, 'objects', name + '.object.gmx')).getroot()
        o = dict(name=name, sprite=_t(r, 'spriteName'), solid=_t(r, 'solid') != '0',
                 visible=_t(r, 'visible') != '0', depth=int(float(_t(r, 'depth', '0'))),
                 persistent=_t(r, 'persistent') != '0', parent=_t(r, 'parentName'),
                 mask=_t(r, 'maskName'), events=[])
        for k in ('sprite', 'parent', 'mask'):
            if o[k] == '<undefined>': o[k] = None
        ev = r.find('events')
        for e in (ev if ev is not None else []):
            t = int(e.get('eventtype'))
            num = e.get('enumb')
            ename = e.get('ename')
            acts = []
            for a in e.findall('action'):
                fid = _t(a, 'id'); kind = _t(a, 'kind')
                args = [(_t(x, 'kind'), _t(x, 'string', '')) for x in a.findall('arguments/argument')]
                acts.append(dict(id=fid, kind=kind, args=args, who=_t(a, 'whoName'),
                                 relative=_t(a, 'relative'), isnot=_t(a, 'isnot'),
                                 lib=_t(a,'libid'), question=_t(a,'isquestion'), fn=_t(a,'functionname'),
                                 exetype=_t(a,'exetype'), code=_t(a,'codestring'), script=[x.findtext('script') for x in a.findall('arguments/argument')]))
            o['events'].append(dict(type=t, num=int(num) if num is not None else None, ename=ename, actions=acts))
        return o

    def load_sprite(self, name):
        fn = os.path.join(self.dir, 'sprites', name + '.sprite.gmx')
        r = ET.parse(fn).getroot()
        s = dict(name=name, xorig=int(_t(r, 'xorig', '0')), yorig=int(_t(r, 'yorigin', '0')),
                 colkind=int(_t(r, 'colkind', '1')), sepmasks=_t(r, 'sepmasks', '0') != '0',
                 bbox_left=int(_t(r, 'bbox_left', '0')), bbox_right=int(_t(r, 'bbox_right', '0')),
                 bbox_top=int(_t(r, 'bbox_top', '0')), bbox_bottom=int(_t(r, 'bbox_bottom', '0')),
                 bboxmode=int(_t(r, 'bboxmode', '0')),
                 width=int(_t(r, 'width', '0')), height=int(_t(r, 'height', '0')),
                 frames=[f.text.replace('\\', '/') for f in r.findall('frames/frame')])
        return s

    def load_room(self, name):
        r = ET.parse(os.path.join(self.dir, 'rooms', name + '.room.gmx')).getroot()
        rm = dict(name=name, width=int(_t(r, 'width')), height=int(_t(r, 'height')),
                  speed=int(_t(r, 'speed', '60')), persistent=_t(r, 'persistent') != '0',
                  colour=int(_t(r, 'colour', '0')), showcolour=_t(r, 'showcolour') != '0',
                  code=_t(r, 'code', '') or '', enableViews=_t(r, 'enableViews') != '0',
                  caption=_t(r,'caption',''))
        rm['backgrounds'] = [dict(b.attrib) for b in r.findall('backgrounds/background')]
        rm['views'] = [dict(v.attrib) for v in r.findall('views/view')]
        rm['instances'] = [dict(i.attrib) for i in r.findall('instances/instance')]
        rm['tiles'] = [dict(t.attrib) for t in r.findall('tiles/tile')]
        return rm

    def load_sound(self, name):
        r = ET.parse(os.path.join(self.dir, 'sound', name + '.sound.gmx')).getroot()
        return dict(name=name, kind=_t(r, 'kind'), ext=_t(r, 'extension'), file=_t(r, 'data'),
                    volume=float(_t(r, 'volume/volume', '1') or 1))

    def load_bg(self, name):
        r = ET.parse(os.path.join(self.dir, 'background', name + '.background.gmx')).getroot()
        return dict(name=name, istileset=_t(r, 'istileset'), tilew=int(_t(r, 'tilewidth', '16')),
                    tileh=int(_t(r, 'tileheight', '16')), data=(_t(r, 'data') or '').replace('\\', '/'),
                    width=int(_t(r,'width','0')), height=int(_t(r,'height','0')))

    def load_font(self, name):
        r = ET.parse(os.path.join(self.dir, 'fonts', name + '.font.gmx')).getroot()
        glyphs = []
        for g in r.findall('glyphs/glyph'):
            glyphs.append({k: int(v) for k, v in g.attrib.items()})
        return dict(name=name, fontname=_t(r, 'name'), size=_t(r, 'size'), bold=_t(r, 'bold'),
                    italic=_t(r, 'italic'), glyphs=glyphs, image=_t(r, 'image'))

if __name__ == '__main__':
    import sys, pickle
    p = Project(sys.argv[1])
    pickle.dump(p, open(sys.argv[2], 'wb'))
    print(len(p.objects), len(p.scripts), len(p.rooms), len(p.sprites), len(p.sounds), len(p.fonts), len(p.backgrounds), 'constants', len(p.constants))
