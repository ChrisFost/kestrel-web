# Test fixture only: adds Emerald map headers, layouts, events, connections, wild encounters and map
# section names (from pret text/bin data) into the fake ROM made by make_fixture.py.
import json, os, re, struct, sys
R = '/tmp/ref/pokeemerald/'
rom = bytearray(open(sys.argv[1], 'rb').read())
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
CH = {' ': 0}
for i, c in enumerate('0123456789'): CH[c] = 0xA1 + i
CH.update({'!': 0xAB, '?': 0xAC, '.': 0xAD, '-': 0xAE, "'": 0xB4, ',': 0xB8, '/': 0xBA})
for i in range(26): CH[chr(65 + i)] = 0xBB + i; CH[chr(97 + i)] = 0xD5 + i
enc = lambda s: bytes(CH.get(c, 0) for c in s) + b'\xff'
P = [0x700001]
def alloc(data, align=4):
    P[0] = (P[0] + align - 1) & ~(align - 1); o = P[0]; rom[o:o + len(data)] = data; P[0] += len(data); return o
ptr = lambda o: 0x08000000 + o if o else 0
# species / constants
defs = {}
for l in open(R + 'include/constants/species.h'):
    m = re.match(r'#define\s+(SPECIES_\w+)\s+(\d+)', l)
    if m: defs[m.group(1)] = int(m.group(2))
# mapsec names (Emerald region map entries: x,y,w,h,name ptr)
secs = json.load(open(R + 'src/data/region_map/region_map_sections.json'))['map_sections']
secid = {}
ents = b''
for i, s in enumerate(secs):
    secid[s['id']] = i
    nm = alloc(enc(s.get('name', '')), 1)
    ents += struct.pack('<4BI', s.get('x', 0), s.get('y', 0), s.get('width', 1), s.get('height', 1), ptr(nm))
alloc(ents)
regstart = rom.find(ents[:8])
# tilesets
ts = {}
src = open(R + 'src/data/tilesets/headers.h').read()
attr = dict(re.findall(r'const u16 (gMetatileAttributes_\w+)\[\] = INCBIN_U16\("([^"]+)"\)', open(R + 'src/data/tilesets/metatiles.h').read()))
for name, body in re.findall(r'const struct Tileset (gTileset_\w+) =\s*\{(.*?)\};', src, re.S):
    a = re.search(r'metatileAttributes = (\w+)', body).group(1)
    sec = 'TRUE' in re.search(r'isSecondary = (\w+)', body).group(1)
    ab = alloc(open(R + attr[a], 'rb').read()) if a in attr else 0
    ts[name] = alloc(struct.pack('<BBxxIIIII', 1, sec, 0, 0, 0, ptr(ab), 0))
# layouts
lay = {}
for L in json.load(open(R + 'data/layouts/layouts.json'))['layouts']:
    if 'width' not in L: continue
    blk = alloc(open(R + L['blockdata_filepath'], 'rb').read()); brd = alloc(open(R + L['border_filepath'], 'rb').read())
    lay[L['id']] = alloc(struct.pack('<iiIIII', L['width'], L['height'], ptr(brd), ptr(blk), ptr(ts.get(L['primary_tileset'], 0)), ptr(ts.get(L['secondary_tileset'], 0))))
# maps
groups = json.load(open(R + 'data/maps/map_groups.json'))
order = groups['group_order']
mapid = {}
for gi, g in enumerate(order):
    for mi, m in enumerate(groups[g]): mapid['MAP_' + re.sub(r'(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])', '_', m).upper()] = (gi, mi)
maps = {}
for g in order:
    for m in groups[g]:
        maps[m] = json.load(open(R + 'data/maps/%s/map.json' % m))
for m, J in maps.items(): mapid[J['id']] = mapid.get(J['id'])
gi_of = {}
for gi, g in enumerate(order):
    for mi, m in enumerate(groups[g]): gi_of[maps[m]['id']] = (gi, mi)
hdr = {}
DIR = {'down': 1, 'up': 2, 'left': 3, 'right': 4, 'dive': 5, 'emerge': 6}
for g in order:
    for m in groups[g]:
        J = maps[m]
        objs = b''.join(struct.pack('<BBBxhhBBHHHIHxx', i + 1, 0, 0, o.get('x', 0), o.get('y', 0), 0, 0, 0, 1 if 'TRAINER_TYPE_NORMAL' in str(o.get('trainer_type', '')) else 0, 0, 0, 0) for i, o in enumerate(J.get('object_events') or []))
        warps = b''.join(struct.pack('<hhBBBB', w['x'], w['y'], 0, int(w.get('dest_warp_id', 0)) if str(w.get('dest_warp_id', 0)).isdigit() else 0, gi_of.get(w['dest_map'], (0, 0))[1], gi_of.get(w['dest_map'], (0, 0))[0]) for w in (J.get('warp_events') or []))
        ob = alloc(objs) if objs else 0; wb = alloc(warps) if warps else 0
        ev = alloc(struct.pack('<BBBBIIII', len(J.get('object_events') or []), len(J.get('warp_events') or []), 0, 0, ptr(ob), ptr(wb), 0, 0))
        cons = J.get('connections') or []
        cb = alloc(b''.join(struct.pack('<BxxxiBBxx', DIR[c['direction']], c['offset'], gi_of.get(c['map'], (0, 0))[0], gi_of.get(c['map'], (0, 0))[1]) for c in cons)) if cons else 0
        cn = alloc(struct.pack('<iI', len(cons), ptr(cb))) if cons else 0
        hdr[J['id']] = alloc(struct.pack('<IIIIHHBBBBxxBB', ptr(lay.get(J['layout'], 0)), ptr(ev), 0, ptr(cn), 0, 0, secid.get(J['region_map_section'], 0), 0, 0, 0, 0, 0))
gtab = []
for g in order: gtab.append(alloc(b''.join(struct.pack('<I', ptr(hdr[maps[m]['id']])) for m in groups[g])))
gm = alloc(b''.join(struct.pack('<I', ptr(x)) for x in gtab))
# wild encounters
W = json.load(open(R + 'src/data/wild_encounters.json'))['wild_encounter_groups'][0]
heads = b''
for e in W['encounters']:
    if e['map'] not in gi_of: continue
    ps = []
    for k in ['land_mons', 'water_mons', 'rock_smash_mons', 'fishing_mons']:
        if k not in e: ps.append(0); continue
        mons = alloc(b''.join(struct.pack('<BBH', x['min_level'], x['max_level'], defs.get(x['species'], 0)) for x in e[k]['mons']))
        ps.append(ptr(alloc(struct.pack('<BxxxI', e[k]['encounter_rate'], ptr(mons)))))
    g, n = gi_of[e['map']]
    heads += struct.pack('<BBxxIIII', g, n, *ps)
heads += struct.pack('<BBxxIIII', 0xFF, 0xFF, 0, 0, 0, 0)
alloc(heads)
open(sys.argv[1], 'wb').write(rom)
print('maps', len(hdr), 'groups', len(order), 'wild', len(heads) // 20 - 1, 'end 0x%x' % P[0], 'mapGroups 0x%x' % gm)
print('route101', gi_of['MAP_ROUTE101'], 'petalburg woods', gi_of.get('MAP_PETALBURG_WOODS'))
