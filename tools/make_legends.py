#!/usr/bin/env python3
"""Builds the Kestrel legendary/mythical pack (app/editor/legends.json + the LEGEND_PACK block in gen1layout.js).

How a pack Pokemon lives in a Gen 1 save (no ROM change, no MissingNo slots):
  * species byte = a real Gen 1 "look-alike" (its sprite, cry, growth rate and Pokedex entry are used),
  * the catch-rate byte (unused by Gen 1 after capture) = the legend's tag, so the editor knows what it is,
  * types and stats written into the Pokemon itself = the legend's (Gen 1 battles, link battles too, read these),
  * nickname = the legend's name.
Base stats are facts; moves are mapped to the nearest move that exists in Kestrel Blue (PureRGB 2.7.8 move list).
"""
import json, os, re, sys

# name, gen, national dex, class, types, base (HP Atk Def SpA SpD Spe), look-alike, moves, evolves
# class: restricted (box legend), sub (sub-legendary), mythical
# a move is "MOVE" or ("MOVE", "Original move it stands in for", "why")
R, S, M = 'restricted', 'sub', 'mythical'
P = [
 ('Raikou',2,243,S,'Electric',(90,85,75,115,100,115),'Jolteon',['THUNDERBOLT',('PSYCHIC','Extrasensory','same type, Gen 1 has no Extrasensory'),('BITE','Crunch','nearest biting move'),('AMNESIA','Calm Mind','Gen 1 Special is one stat, Amnesia is the closest boost')]),
 ('Entei',2,244,S,'Fire',(115,115,85,90,75,100),'Arcanine',[('FIRE BLAST','Sacred Fire','strongest Fire move'),'FLAMETHROWER',('QUICK ATTACK','Extreme Speed','priority Normal move'),'STOMP']),
 ('Suicune',2,245,S,'Water',(100,75,115,90,115,85),'Vaporeon',['SURF','ICE BEAM',('AMNESIA','Calm Mind','closest Special boost'),'REST']),
 ('Lugia',2,249,R,'Psychic/Flying',(106,90,130,90,154,110),'Articuno',['PSYCHIC',('SKY ATTACK','Aeroblast','strongest Flying move'),'ROOST','ICE BEAM']),
 ('Ho-Oh',2,250,R,'Fire/Flying',(106,130,90,110,154,90),'Moltres',[('FIRE BLAST','Sacred Fire','strongest Fire move'),('DRILL PECK','Brave Bird','strong Flying move without recoil'),'ROOST','EARTHQUAKE']),
 ('Celebi',2,251,M,'Psychic/Grass',(100,100,100,100,100,100),'Mew',['PSYCHIC',('MEGA DRAIN','Giga Drain','draining Grass move'),'RECOVER','LEECH SEED']),
 ('Regirock',3,377,S,'Rock',(80,100,200,50,100,50),'Golem',[('ROCK SLIDE','Stone Edge','strongest Rock move'),'EARTHQUAKE','BODY SLAM','EXPLOSION']),
 ('Regice',3,378,S,'Ice',(80,50,100,100,200,50),'Cloyster',['ICE BEAM','THUNDERBOLT','AMNESIA','EXPLOSION']),
 ('Registeel',3,379,S,'Steel',(80,75,150,75,150,50),'Magneton',[('ROCK SLIDE','Flash Cannon','Gen 1 has no Steel moves'),'EARTHQUAKE','AMNESIA','REST']),
 ('Latias',3,380,S,'Dragon/Psychic',(80,80,90,110,130,110),'Dragonair',[('PSYCHIC','Mist Ball','strong Psychic move'),'SURF','RECOVER','REFLECT']),
 ('Latios',3,381,S,'Dragon/Psychic',(80,90,80,130,110,110),'Dragonite',[('PSYCHIC','Luster Purge','strong Psychic move'),'SURF','THUNDERBOLT','RECOVER']),
 ('Kyogre',3,382,R,'Water',(100,100,90,150,140,90),'Lapras',[('HYDRO PUMP','Origin Pulse','strongest Water move'),'SURF','ICE BEAM','THUNDER']),
 ('Groudon',3,383,R,'Ground',(100,150,140,100,90,90),'Rhydon',[('EARTHQUAKE','Precipice Blades','strongest Ground move'),'ROCK SLIDE','FIRE BLAST','SWORDS DANCE']),
 ('Rayquaza',3,384,R,'Dragon/Flying',(105,150,90,150,90,95),'Gyarados',[('DRILL PECK','Dragon Ascent','strong Flying move'),('THRASH','Outrage','same lock-in rampage'),'EARTHQUAKE',('QUICK ATTACK','Extreme Speed','priority Normal move')]),
 ('Jirachi',3,385,M,'Steel/Psychic',(100,100,100,100,100,100),'Clefable',[('PSYCHIC','Doom Desire','strong special move'),('HEADBUTT','Iron Head','flinching contact move, no Steel in Gen 1'),('SOFTBOILED','Wish','healing move'),'THUNDER WAVE']),
 ('Deoxys',3,386,M,'Psychic',(50,150,50,150,50,150),'Mr.Mime',[('PSYCHIC','Psycho Boost','strongest Psychic move'),('SUBMISSION','Superpower','strong Fighting move'),('QUICK ATTACK','Extreme Speed','priority Normal move'),'ICE BEAM']),
 ('Uxie',4,480,S,'Psychic',(75,75,130,75,130,95),'Abra',['PSYCHIC','REFLECT','THUNDER WAVE',('REST','Yawn','no Yawn in Gen 1')]),
 ('Mesprit',4,481,S,'Psychic',(80,105,105,105,105,80),'Kadabra',['PSYCHIC','ICE BEAM','THUNDERBOLT','LIGHT SCREEN']),
 ('Azelf',4,482,S,'Psychic',(75,125,70,125,70,115),'Alakazam',['PSYCHIC','FIRE BLAST','EXPLOSION',('AMNESIA','Nasty Plot','closest Special boost')]),
 ('Dialga',4,483,R,'Steel/Dragon',(100,120,120,150,100,90),'Nidoking',[('HYPER BEAM','Roar of Time','same recharge turn'),'FLAMETHROWER','THUNDERBOLT','EARTHQUAKE']),
 ('Palkia',4,484,R,'Water/Dragon',(90,120,100,150,120,100),'Nidoqueen',['HYDRO PUMP',('SLASH','Spacial Rend','high critical-hit move'),'THUNDERBOLT','FIRE BLAST']),
 ('Heatran',4,485,S,'Fire/Steel',(91,90,106,130,106,77),'Magmar',['FIRE BLAST',('FIRE SPIN','Magma Storm','trapping Fire move'),'EARTHQUAKE',('ROCK SLIDE','Flash Cannon','no Steel moves in Gen 1')]),
 ('Regigigas',4,486,S,'Normal',(110,160,110,80,110,100),'Golem',[('BODY SLAM','Crush Grip','strong Normal move'),'EARTHQUAKE','ROCK SLIDE','THUNDER WAVE']),
 ('Giratina',4,487,R,'Ghost/Dragon',(150,100,120,100,120,90),'Gengar',[('DIG','Shadow Force','two-turn move that hides'),'NIGHT SHADE',('SLASH','Dragon Claw','Gen 1 Dragon moves are only Dragon Rage'),'REST']),
 ('Cresselia',4,488,S,'Psychic',(120,70,120,75,130,85),'Starmie',['PSYCHIC','ICE BEAM','REFLECT',('REST','Lunar Dance','healing')]),
 ('Phione',4,489,M,'Water',(80,80,80,80,80,80),'Poliwag',['SURF','BUBBLEBEAM','ACID ARMOR','REST']),
 ('Manaphy',4,490,M,'Water',(100,100,100,100,100,100),'Poliwhirl',['SURF','ICE BEAM',('AMNESIA','Tail Glow','big Special boost'),'REST']),
 ('Darkrai',4,491,M,'Dark',(70,90,90,135,90,125),'Haunter',[('HYPNOSIS','Dark Void','sleep move'),'DREAM EATER',('NIGHT SHADE','Dark Pulse','no Dark moves in Gen 1'),'ICE BEAM']),
 ('Shaymin',4,492,M,'Grass',(100,100,100,100,100,100),'Oddish',[('RAZOR LEAF','Seed Flare','strong one-turn Grass move'),('PSYCHIC','Earth Power','special coverage'),'LEECH SEED','STUN SPORE']),
 ('Arceus',4,493,M,'Normal',(120,120,120,120,120,120),'Rapidash',[('TRI ATTACK','Judgment','strong special Normal move'),'EARTHQUAKE','RECOVER','SWORDS DANCE']),
 ('Victini',5,494,M,'Psychic/Fire',(100,100,100,100,100,100),'Pikachu',[('FIRE BLAST','V-create','strongest Fire move'),('PSYCHIC','Zen Headbutt','Psychic STAB'),('THUNDERBOLT','Bolt Strike','Electric coverage'),'AGILITY']),
 ('Cobalion',5,638,S,'Steel/Fighting',(91,90,129,90,72,108),'Tauros',[('DRAIN PUNCH','Sacred Sword','Fighting STAB'),('ROCK SLIDE','Iron Head','no Steel moves in Gen 1'),'SWORDS DANCE','THUNDER WAVE']),
 ('Terrakion',5,639,S,'Rock/Fighting',(91,129,90,72,90,108),'Rhyhorn',[('ROCK SLIDE','Stone Edge','Rock STAB'),('SUBMISSION','Close Combat','strong Fighting move'),'EARTHQUAKE','SWORDS DANCE']),
 ('Virizion',5,640,S,'Grass/Fighting',(91,90,72,90,129,108),'Ponyta',[('RAZOR LEAF','Leaf Blade','high-crit Grass move'),('DRAIN PUNCH','Sacred Sword','Fighting STAB'),'SWORDS DANCE','STUN SPORE']),
 ('Tornadus',5,641,S,'Flying',(79,115,70,125,80,111),'Pidgeot',[('DRILL PECK','Hurricane','strong Flying move'),'HYPER BEAM','AGILITY','THUNDER WAVE']),
 ('Thundurus',5,642,S,'Electric/Flying',(79,115,70,125,80,111),'Zapdos',['THUNDERBOLT','THUNDER','THUNDER WAVE','AGILITY']),
 ('Landorus',5,645,S,'Ground/Flying',(89,125,90,115,80,101),'Sandslash',['EARTHQUAKE',('ROCK SLIDE','Stone Edge','Rock coverage'),'SWORDS DANCE','FLY']),
 ('Reshiram',5,643,R,'Dragon/Fire',(100,120,100,150,120,90),'Charizard',[('FIRE BLAST','Blue Flare','strongest Fire move'),('FLAMETHROWER','Fusion Flare','Fire STAB'),('DRAGON RAGE','Dragon Pulse','only Dragon attack in Gen 1'),'REST']),
 ('Zekrom',5,644,R,'Dragon/Electric',(100,150,120,120,100,90),'Aerodactyl',[('THUNDER','Bolt Strike','strongest Electric move'),('THUNDERPUNCH','Fusion Bolt','physical Electric move'),('SLASH','Dragon Claw','no Dragon claw in Gen 1'),'EARTHQUAKE']),
 ('Kyurem',5,646,R,'Dragon/Ice',(125,130,90,130,90,95),'Dewgong',['ICE BEAM',('BLIZZARD','Glaciate','strong Ice move'),'EARTHQUAKE',('SLASH','Dragon Claw','no Dragon claw in Gen 1')]),
 ('Keldeo',5,647,M,'Water/Fighting',(91,72,90,129,90,108),'Seaking',['HYDRO PUMP',('DRAIN PUNCH','Secret Sword','Fighting STAB'),'SURF','AGILITY']),
 ('Meloetta',5,648,M,'Normal/Psychic',(100,77,77,128,128,90),'Jynx',[('TRI ATTACK','Relic Song','special Normal move'),'PSYCHIC','SING',('DRAIN PUNCH','Close Combat','Pirouette Forme Fighting move')]),
 ('Genesect',5,649,M,'Bug/Steel',(71,120,95,120,95,99),'Venomoth',[('TRI ATTACK','Techno Blast','signature special move'),('LEECH LIFE','X-Scissor','Bug STAB'),'FLAMETHROWER','THUNDERBOLT']),
 ('Xerneas',6,716,R,'Fairy',(126,131,95,131,98,99),'Rapidash',[('PSYCHIC','Moonblast','no Fairy type in Gen 1'),('GROWTH','Geomancy','stat boost'),'THUNDERBOLT',('HORN ATTACK','Megahorn','horn move')]),
 ('Yveltal',6,717,R,'Dark/Flying',(126,131,95,131,98,99),'Fearow',[('DRILL PECK','Oblivion Wing','Flying STAB'),('NIGHT SHADE','Dark Pulse','no Dark moves in Gen 1'),'ROOST','HYPER BEAM']),
 ('Zygarde',6,718,R,'Dragon/Ground',(108,100,121,81,95,95),'Arbok',[('EARTHQUAKE','Thousand Arrows','Ground STAB'),('THRASH','Outrage','same rampage'),'GLARE','ROCK SLIDE']),
 ('Diancie',6,719,M,'Rock/Fairy',(50,100,150,100,150,50),'Omastar',[('ROCK SLIDE','Diamond Storm','Rock STAB'),('PSYCHIC','Moonblast','no Fairy moves in Gen 1'),'REFLECT','LIGHT SCREEN']),
 ('Hoopa',6,720,M,'Psychic/Ghost',(80,110,60,150,130,70),'Gengar',[('PSYCHIC','Hyperspace Hole','Psychic STAB'),('NIGHT SHADE','Shadow Ball','Gen 1 Ghost attacks are weak'),'THUNDERBOLT','REFLECT']),
 ('Volcanion',6,721,M,'Fire/Water',(80,110,120,130,90,70),'Blastoise',[('HYDRO PUMP','Steam Eruption','strongest Water move'),'FLAMETHROWER','FIRE BLAST','EARTHQUAKE']),
 ('Type Null',7,772,S,'Normal',(95,95,95,95,95,59),'Kangaskhan',[('SLASH','Crush Claw','claw move'),'TRI ATTACK','SWORDS DANCE','REST'],True),
 ('Silvally',7,773,S,'Normal',(95,95,95,95,95,95),'Persian',[('TRI ATTACK','Multi-Attack','signature Normal move'),'SLASH','SWORDS DANCE','FLAMETHROWER']),
 ('Tapu Koko',7,785,S,'Electric/Fairy',(70,115,85,95,75,130),'Electabuzz',['THUNDERBOLT',('DRILL PECK','Brave Bird','Flying move without recoil'),('PSYBEAM','Dazzling Gleam','no Fairy moves in Gen 1'),'LIGHT SCREEN']),
 ('Tapu Lele',7,786,S,'Psychic/Fairy',(70,85,75,130,115,95),'Hypno',['PSYCHIC',('PSYBEAM','Moonblast','no Fairy moves in Gen 1'),'THUNDERBOLT',('AMNESIA','Calm Mind','closest Special boost')]),
 ('Tapu Bulu',7,787,S,'Grass/Fairy',(70,130,115,85,95,75),'Victreebel',[('RAZOR LEAF','Wood Hammer','Grass STAB'),('MEGA DRAIN','Horn Leech','draining Grass move'),('SUBMISSION','Superpower','Fighting coverage'),'SWORDS DANCE']),
 ('Tapu Fini',7,788,S,'Water/Fairy',(70,75,115,95,130,85),'Starmie',['SURF','ICE BEAM',('PSYBEAM','Moonblast','no Fairy moves in Gen 1'),'HAZE']),
 ('Cosmog',7,789,R,'Psychic',(43,29,31,29,31,37),'Gastly',['SPLASH','TELEPORT'],True),
 ('Solgaleo',7,791,R,'Psychic/Steel',(137,137,107,113,89,97),'Arcanine',[('PSYCHIC','Psychic Fangs','Psychic STAB'),('BODY SLAM','Sunsteel Strike','no Steel moves in Gen 1'),'EARTHQUAKE','FLAMETHROWER']),
 ('Lunala',7,792,R,'Psychic/Ghost',(137,113,89,137,107,97),'Golbat',['PSYCHIC',('NIGHT SHADE','Moongeist Beam','Gen 1 Ghost attacks are weak'),'ICE BEAM','ROOST']),
 ('Necrozma',7,800,R,'Psychic',(97,107,101,127,89,79),'Starmie',[('PSYCHIC','Photon Geyser','Psychic STAB'),('ROCK SLIDE','Power Gem','Rock coverage'),'EARTHQUAKE','REFLECT']),
 ('Magearna',7,801,M,'Steel/Fairy',(80,95,115,130,115,65),'Magneton',[('PSYCHIC','Fleur Cannon','no Fairy moves in Gen 1'),('THUNDERBOLT','Volt Switch','Electric coverage'),'ICE BEAM','AMNESIA']),
 ('Marshadow',7,802,M,'Fighting/Ghost',(90,125,80,90,90,125),'Hitmonchan',['DRAIN PUNCH',('SUBMISSION','Close Combat','strong Fighting move'),('NIGHT SHADE','Spectral Thief','Gen 1 Ghost attacks are weak'),'ROCK SLIDE']),
 ('Zeraora',7,807,M,'Electric',(88,112,75,102,80,143),'Raichu',[('THUNDERPUNCH','Plasma Fists','physical Electric move'),('DRAIN PUNCH','Close Combat','Fighting coverage'),'QUICK ATTACK',('FIRE PUNCH','Blaze Kick','Fire coverage')]),
 ('Meltan',7,808,M,'Steel',(46,65,65,55,35,34),'Grimer',['THUNDERSHOCK','HEADBUTT','ACID ARMOR','HARDEN'],True),
 ('Melmetal',7,809,M,'Steel',(135,143,143,80,65,34),'Muk',[('HEADBUTT','Double Iron Bash','flinching contact move'),'THUNDERPUNCH','EARTHQUAKE','ACID ARMOR']),
 ('Zacian',8,888,R,'Fairy',(92,120,115,80,115,138),'Ninetales',[('SLASH','Behemoth Blade','high-crit blade move'),('SUBMISSION','Close Combat','strong Fighting move'),'SWORDS DANCE',('QUICK ATTACK','Play Rough','no Fairy moves in Gen 1')]),
 ('Zamazenta',8,889,R,'Fighting',(92,120,115,80,115,138),'Primeape',[('SUBMISSION','Close Combat','strong Fighting move'),('BODY SLAM','Behemoth Bash','strong Normal move'),('BITE','Crunch','biting move'),'REFLECT']),
 ('Eternatus',8,890,R,'Poison/Dragon',(140,85,95,145,95,130),'Weezing',[('HYPER BEAM','Dynamax Cannon','strongest special Normal move'),('SLUDGE','Sludge Bomb','Poison STAB'),'FLAMETHROWER','RECOVER']),
 ('Kubfu',8,891,S,'Fighting',(60,90,60,53,50,72),'Mankey',['KARATE CHOP','HEADBUTT','FOCUS ENERGY','BITE'],True),
 ('Urshifu',8,892,S,'Fighting/Dark',(100,130,100,63,60,97),'Machamp',[('SLASH','Wicked Blow','always-crit move becomes high-crit'),('SUBMISSION','Close Combat','strong Fighting move'),'ROCK SLIDE','BITE']),
 ('Zarude',8,893,M,'Dark/Grass',(105,120,105,70,95,105),'Primeape',[('RAZOR LEAF','Power Whip','Grass STAB'),('BITE','Darkest Lariat','no Dark moves in Gen 1'),'DRAIN PUNCH',('SOFTBOILED','Jungle Healing','healing move')]),
 ('Regieleki',8,894,S,'Electric',(80,100,50,100,50,200),'Electrode',[('THUNDERBOLT','Thunder Cage','Electric STAB'),'THUNDER',('QUICK ATTACK','Extreme Speed','priority Normal move'),'EXPLOSION']),
 ('Regidrago',8,895,S,'Dragon',(200,100,50,100,50,80),'Dragonite',[('HYPER BEAM','Dragon Energy','strongest special move'),('THRASH','Outrage','same rampage'),'FIRE BLAST','DRAGON RAGE']),
 ('Glastrier',8,896,S,'Ice',(100,145,130,65,110,30),'Rapidash',[('ICE PUNCH','Glacial Lance','physical Ice move'),'STOMP',('EARTHQUAKE','High Horsepower','Ground coverage'),'SWORDS DANCE']),
 ('Spectrier',8,897,S,'Ghost',(100,65,60,145,80,130),'Ponyta',[('NIGHT SHADE','Astral Barrage','Gen 1 Ghost attacks are weak'),'HYPNOSIS','DREAM EATER','AGILITY']),
 ('Calyrex',8,898,R,'Psychic/Grass',(100,80,80,80,80,80),'Exeggutor',['PSYCHIC',('MEGA DRAIN','Giga Drain','draining Grass move'),'LEECH SEED','LIGHT SCREEN']),
 ('Koraidon',9,1007,R,'Fighting/Dragon',(100,135,115,85,100,135),'Charizard',[('SUBMISSION','Collision Course','strong Fighting move'),('THRASH','Outrage','same rampage'),('FIRE PUNCH','Flare Blitz','Fire coverage without recoil'),'EARTHQUAKE']),
 ('Miraidon',9,1008,R,'Electric/Dragon',(100,85,100,135,115,135),'Jolteon',[('THUNDERBOLT','Electro Drift','Electric STAB'),'THUNDER',('HYPER BEAM','Draco Meteor','strongest special move'),'AGILITY']),
 ('Ting-Lu',9,1003,S,'Dark/Ground',(155,110,125,55,80,45),'Rhydon',['EARTHQUAKE',('SUPER FANG','Ruination','both halve the foe\'s HP'),'ROCK SLIDE',('BITE','Throat Chop','no Dark moves in Gen 1')]),
 ('Chien-Pao',9,1002,S,'Dark/Ice',(80,120,80,90,65,135),'Persian',[('ICE PUNCH','Icicle Crash','physical Ice move'),('SUPER FANG','Ruination','both halve the foe\'s HP'),('QUICK ATTACK','Sucker Punch','priority move'),'SWORDS DANCE']),
 ('Wo-Chien',9,1001,S,'Dark/Grass',(85,85,100,95,135,70),'Tangela',[('MEGA DRAIN','Giga Drain','draining Grass move'),('SUPER FANG','Ruination','both halve the foe\'s HP'),'LEECH SEED','STUN SPORE']),
 ('Chi-Yu',9,1004,S,'Dark/Fire',(55,80,80,135,120,100),'Vulpix',[('FIRE BLAST','Overheat','strong Fire move'),'FLAMETHROWER',('SUPER FANG','Ruination','both halve the foe\'s HP'),('NIGHT SHADE','Dark Pulse','no Dark moves in Gen 1')]),
 ('Ogerpon',9,1017,S,'Grass',(80,120,84,60,96,110),'Exeggutor',[('RAZOR LEAF','Ivy Cudgel','high-crit Grass move'),'LOW KICK','SWORDS DANCE','LEECH SEED']),
 ('Terapagos',9,1024,R,'Normal',(90,65,85,65,85,60),'Lapras',[('TRI ATTACK','Tera Starstorm','special Normal move'),('ROCK SLIDE','Meteor Beam','Rock coverage'),'REST','WITHDRAW']),
 ('Pecharunt',9,1025,M,'Poison/Ghost',(88,88,160,88,88,88),'Koffing',[('SLUDGE','Malignant Chain','Poison STAB'),('NIGHT SHADE','Shadow Ball','Gen 1 Ghost attacks are weak'),'TOXIC','RECOVER']),
]

GEN1 = {'Normal','Fighting','Flying','Poison','Ground','Rock','Bug','Ghost','Fire','Water','Grass','Electric','Psychic','Ice','Dragon'}
STANDIN = {'Steel': 'Rock', 'Dark': 'Ghost', 'Fairy': 'Psychic'}
TYPE_ID = {'Normal':0,'Fighting':1,'Flying':2,'Poison':3,'Ground':4,'Rock':5,'Bug':7,'Ghost':8,'Fire':20,'Water':21,'Grass':22,'Electric':23,'Psychic':24,'Ice':25,'Dragon':26}

def gen1_types(ts):
    keep = [t for t in ts if t in GEN1]
    if keep:
        dropped = [t for t in ts if t not in GEN1]
        note = (f"{'/'.join(dropped)} does not exist in Gen 1, so it keeps only its {'/'.join(keep)} type") if dropped else ''
        return keep, note
    mapped = [STANDIN[t] for t in ts]
    return mapped, f"{ts[0]} does not exist in Gen 1; it uses {mapped[0]} instead"

def tags():
    # catch-rate byte values no Gen 1 species uses naturally (they use 3, 127 and multiples of 5)
    v = 4
    while True:
        if v % 5 and v != 127: yield v
        v += 1

def main(repo):
    gen1_moves = set(re.findall(r'"([^"]*)"', re.search(r'kMoves\[256\] = \{(.*?)\};', open(os.path.join(repo, 'src/gb/gen1_data.inc')).read(), re.S).group(1)))
    gen1_moves = {m.upper() for m in gen1_moves}
    out, tg = [], tags()
    for row in P:
        name, gen, natdex, cls, types, b, look, moves = row[:8]
        evolves = len(row) > 8 and row[8]
        ts = types.split('/')
        g1, tnote = gen1_types(ts)
        hp, atk, de, spa, spd, spe = b
        special = round((spa + spd) / 2)
        mv = []
        for m in moves:
            if isinstance(m, str): m = (m, None, None)
            assert m[0] in gen1_moves, (name, m[0])
            e = {'move': m[0]}
            if m[1]: e['replaces'] = m[1]; e['note'] = m[2]
            mv.append(e)
        nick = name.upper()
        assert len(nick) <= 10, nick
        e = {'id': re.sub(r'[^a-z0-9]', '', name.lower()), 'name': nick, 'display': name, 'gen': gen, 'natdex': natdex, 'class': cls,
             'evolves': bool(evolves), 'types': ts, 'gen1_types': g1, 'gen1_type_ids': [TYPE_ID[g1[0]], TYPE_ID[g1[-1]]],
             'base': {'hp': hp, 'atk': atk, 'def': de, 'spa': spa, 'spd': spd, 'spe': spe},
             'gen1_base': [hp, atk, de, spe, special], 'looks_like': look, 'tag': next(tg), 'moves': mv}
        if tnote: e['type_note'] = tnote
        out.append(e)
    doc = {'version': 1, 'name': 'Kestrel legendary & mythical pack',
           'how_it_works': ("Each one is stored as its look-alike Gen 1 species (sprite, cry, growth rate, Pokedex entry) with its own name, "
                            "types and stats written into the Pokemon, and its tag in the unused catch-rate byte. Gen 1 battles read types and stats "
                            "from the Pokemon itself, so it battles as the legend. If the game recomputes stats (level up, taking it out of a box), "
                            "Apply in the editor puts the legend's stats back."),
           'stat_rule': 'Gen 1 base stats are HP, Attack, Defense, Speed, Special; Special = average of Sp. Atk and Sp. Def, rounded.',
           'type_rule': 'Steel, Dark and Fairy do not exist in Gen 1: a dual type keeps its Gen 1 type; a pure one uses Rock (Steel), Ghost (Dark) or Psychic (Fairy).',
           'move_rule': 'Moves come from the Kestrel Blue move list; each stand-in names the original move and why.',
           'legends': out}
    js = json.dumps(doc, indent=1, ensure_ascii=False)
    open(os.path.join(repo, 'app/editor/legends.json'), 'w').write(js + '\n')
    lay = os.path.join(repo, 'app/editor/gen1layout.js')
    src = open(lay).read()
    src = re.sub(r'\n// LEGEND_PACK begin.*?// LEGEND_PACK end\n', '\n', src, flags=re.S).rstrip('\n') + '\n'
    src += '// LEGEND_PACK begin (generated by tools/make_legends.py from app/editor/legends.json; served on the PC from this file)\nconst LEGEND_PACK = ' + json.dumps(doc, separators=(',', ':'), ensure_ascii=False) + ';\n// LEGEND_PACK end\n'
    open(lay, 'w').write(src)
    print(len(out), 'legends')

main(sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
