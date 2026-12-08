# Test fixture only (never shipped): lays out Gen 3 data tables from pret source text
# into a fake 16 MB "ROM" at odd offsets, so gen3.js discovery can be tested by signature.
import re, struct, sys
R='/tmp/ref/pokeemerald/'
defs={}
def load_defs(path):
    for l in open(R+path):
        m=re.match(r'#define\s+(\w+)\s+(.+?)\s*(//.*)?$',l)
        if m: defs[m.group(1)]=m.group(2)
for p in ['include/constants/species.h','include/constants/moves.h','include/constants/pokemon.h','include/constants/abilities.h','include/constants/battle_move_effects.h','include/constants/items.h','include/constants/battle.h','include/battle.h','include/constants/global.h','include/constants/items.h']:
    load_defs(p)
def load_enum(path):
    src=open(R+path).read()
    for body in re.findall(r'enum\s*\w*\s*\{(.*?)\}',src,re.S):
        v=-1
        for line in re.sub(r'//.*','',body).split(','):
            line=line.strip()
            if not line: continue
            if '=' in line: k,e=line.split('=',1); defs[k.strip()]=e.strip(); v=None; last=k.strip()
            else:
                defs[line]= str(v+1) if v is not None else '(%s)+1'%last
                v = v+1 if v is not None else None; last=line
load_enum('include/constants/items.h')
load_enum('include/constants/pokedex.h')
def ev(x):
    x=x.strip()
    for _ in range(20):
        x2=re.sub(r'\b([A-Z_][A-Z0-9_]*)\b',lambda m: '('+defs[m.group(1)]+')' if m.group(1) in defs else m.group(1),x)
        if x2==x: break
        x=x2
    try: return int(eval(x))
    except Exception: return 0
CH={' ':0}
for i,c in enumerate('0123456789'): CH[c]=0xA1+i
CH['!']=0xAB;CH['?']=0xAC;CH['.']=0xAD;CH['-']=0xAE;CH["'"]=0xB4;CH['♂']=0xB5;CH['♀']=0xB6;CH[',']=0xB8;CH['/']=0xBA
for i in range(26): CH[chr(65+i)]=0xBB+i; CH[chr(97+i)]=0xD5+i
def enc(s,n):
    s=s.replace('{PKMN}','PK')
    b=bytes(CH.get(c,0) for c in s)+b'\xff'
    return (b+b'\x00'*n)[:n]
rom=bytearray(b'\xff'*(16<<20))
rom[0xA0:0xAC]=b'POKEMON EMER'; rom[0xAC:0xB0]=b'BPEE'
def put(off,data): rom[off:off+len(data)]=data
# species names
NS=412
names=[b'\x00'*11]*NS
for m in re.finditer(r'\[(SPECIES_\w+)\]\s*=\s*_\("([^"]*)"\)',open(R+'src/data/text/species_names.h').read()):
    names[ev(m.group(1))]=enc(m.group(2),11)
put(0x3185C8,b''.join(names))
# move names
mn=[b'\x00'*13]*355
for m in re.finditer(r'\[(MOVE_\w+)\]\s*=\s*_\("([^"]*)"\)',open(R+'src/data/text/move_names.h').read()):
    mn[ev(m.group(1))]=enc(m.group(2),13)
put(0x31977C,b''.join(mn))
# abilities names
an=[b'\x00'*13]*78
for m in re.finditer(r'\[(ABILITY_\w+)\]\s*=\s*_\("([^"]*)"\)',open(R+'src/data/text/abilities.h').read()):
    an[ev(m.group(1))]=enc(m.group(2),13)
put(0x31B6DB,b''.join(an))
# battle moves
src=open(R+'src/data/battle_moves.h').read()
mv=[b'\x00'*12]*355
for m in re.finditer(r'\[(MOVE_\w+)\]\s*=\s*\{(.*?)\n    \}',src,re.S):
    f=dict(re.findall(r'\.(\w+)\s*=\s*([^,\n]+),',m.group(2)))
    g=lambda k: ev(f[k]) if k in f and 'FLAG' not in f[k] else 0
    mv[ev(m.group(1))]=struct.pack('<9B3x',g('effect'),g('power'),g('type'),g('accuracy'),g('pp'),g('secondaryEffectChance'),g('target'),g('priority')&255,(1 if 'FLAG_MAKES_CONTACT' in f.get('flags','') else 0))
put(0x31C898,b''.join(mv))
# species info
defs['STANDARD_FRIENDSHIP']='70'
src=open(R+'src/data/pokemon/species_info.h').read()
def gr(b):
    m=re.search(r'PERCENT_FEMALE\(([\d.]+)\)',b)
    if m: return min(254,int(float(m.group(1))*255/100))
    m=re.search(r'genderRatio\s*=\s*(\w+)',b); return {'MON_GENDERLESS':255,'MON_MALE':0,'MON_FEMALE':254}.get(m.group(1),0)
si=[b'\x00'*28]*NS
for m in re.finditer(r'\[(SPECIES_\w+)\]\s*=\s*\n\s*\{(.*?)\n    \}',src,re.S):
    b=m.group(2)
    try: sp=ev(m.group(1))
    except Exception: continue
    def g(k):
        mm=re.search(r'\.'+k+r'\s*=\s*([^,\n]+)',b); 
        return ev(mm.group(1)) if mm else 0
    t=re.search(r'\.types\s*=\s*\{\s*(\w+)\s*,\s*(\w+)',b); a=re.search(r'\.abilities\s*=\s*\{\s*(\w+)\s*,\s*(\w+)',b)
    if not t: continue
    si[sp]=struct.pack('<6B2BBB',g('baseHP'),g('baseAttack'),g('baseDefense'),g('baseSpeed'),g('baseSpAttack'),g('baseSpDefense'),ev(t.group(1)),ev(t.group(2)),g('catchRate'),g('expYield'))+b'\x00'*6+bytes([gr(b),0,0,g('growthRate'),0,0])+bytes([ev(a.group(1)),ev(a.group(2))])+b'\x00'*4
put(0x3203CC,b''.join(si))
# type chart
src=open(R+'src/battle_main.c').read()
body=re.search(r'gTypeEffectiveness\[336\]\s*=\s*\{(.*?)\};',src,re.S).group(1)
defs.update(TYPE_MUL_NO_EFFECT='0',TYPE_MUL_NOT_EFFECTIVE='5',TYPE_MUL_NORMAL='10',TYPE_MUL_SUPER_EFFECTIVE='20',TYPE_FORESIGHT='0xFE',TYPE_ENDTABLE='0xFF')
vals=[ev(x) for x in re.findall(r'\w+',re.sub(r'//.*','',body))]
put(0x31ACE8,bytes(vals))
# learnsets + pointer table
src=open(R+'src/data/pokemon/level_up_learnsets.h').read()
off=0x32937C; lp={}
for m in re.finditer(r'static const u16 (\w+)\[\]\s*=\s*\{(.*?)\};',src,re.S):
    arr=[]
    for lv,mo in re.findall(r'LEVEL_UP_MOVE\(\s*(\d+),\s*(\w+)\)',m.group(2)): arr.append(int(lv)<<9|ev(mo))
    arr.append(0xFFFF); lp[m.group(1)]=off; put(off,struct.pack('<%dH'%len(arr),*arr)); off+=2*len(arr)
ptrs=[0]*412
for m in re.finditer(r'\[(SPECIES_\w+)\]\s*=\s*(\w+),',open(R+'src/data/pokemon/level_up_learnset_pointers.h').read()):
    ptrs[ev(m.group(1))]=0x08000000+lp[m.group(2)]
put(0x32937C+0x8000-((0x32937C)&3),struct.pack('<412I',*ptrs))
# item names (44-byte struct, name first)
src=open(R+'src/data/items.h').read()
it=[b'\x00'*44]*377
for m in re.finditer(r'\[(ITEM_\w+)\]\s*=\s*\{\s*\.name\s*=\s*_\("([^"]*)"\),\s*\.itemId\s*=\s*(\w+)',src):
    iid=0 if m.group(3)=='ITEM_NONE' else ev(m.group(1))  # unused "????????" items store ITEM_NONE, like the real game
    it[ev(m.group(1))]=enc(m.group(2),14)+struct.pack('<H',iid)+b'\x00'*28
put(0x5839A0,b''.join(it))
src=open(R+'src/pokemon.c').read()
nd=[0]*411
for m in re.finditer(r'SPECIES_TO_NATIONAL\((\w+)\)',src):
    nd[ev('SPECIES_'+m.group(1))-1]=ev('NATIONAL_DEX_'+m.group(1))
for i in range(251,276): nd[i]=201 if nd[i]==0 else nd[i]
put(0x31DC82,struct.pack('<411H',*nd))
open(sys.argv[1],'wb').write(rom)
print('ok')
