// Kestrel battle engine: Gen 1 rules (Kestrel Blue per-move physical/special split), singles and doubles.
// Deterministic: both players run the same engine with the same seed and the same choices (lockstep over the relay).
// Pure logic, no DOM. Move numbers (power/type/accuracy/PP) come from the player's own game data.
'use strict';
const KBattle = (() => {
  let CUR = null; // battle being worked on (for its type chart and physical/special rule)
  // ---------- type chart (Gen 1, with the Ghost -> Psychic bug fixed) ----------
  const CHART = {
    NORMAL: { ROCK: .5, GHOST: 0 },
    FIGHTING: { NORMAL: 2, FLYING: .5, POISON: .5, ROCK: 2, BUG: .5, GHOST: 0, PSYCHIC: .5, ICE: 2 },
    FLYING: { FIGHTING: 2, ROCK: .5, BUG: 2, GRASS: 2, ELECTRIC: .5 },
    POISON: { POISON: .5, GROUND: .5, ROCK: .5, BUG: 2, GHOST: .5, GRASS: 2 },
    GROUND: { FLYING: 0, POISON: 2, ROCK: 2, BUG: .5, FIRE: 2, GRASS: .5, ELECTRIC: 2 },
    ROCK: { FIGHTING: .5, FLYING: 2, GROUND: .5, BUG: 2, FIRE: 2, ICE: 2 },
    BUG: { FIGHTING: .5, FLYING: .5, POISON: 2, GHOST: .5, FIRE: .5, GRASS: 2, PSYCHIC: 2 },
    GHOST: { NORMAL: 0, GHOST: 2, PSYCHIC: 2 },
    FIRE: { ROCK: .5, BUG: 2, FIRE: .5, WATER: .5, GRASS: 2, ICE: 2, DRAGON: .5 },
    WATER: { GROUND: 2, ROCK: 2, FIRE: 2, WATER: .5, GRASS: .5, DRAGON: .5 },
    GRASS: { FLYING: .5, POISON: .5, GROUND: 2, ROCK: 2, BUG: .5, FIRE: .5, WATER: 2, GRASS: .5, DRAGON: .5 },
    ELECTRIC: { FLYING: 2, GROUND: 0, WATER: 2, GRASS: .5, ELECTRIC: .5, DRAGON: .5 },
    PSYCHIC: { FIGHTING: 2, POISON: 2, PSYCHIC: .5 },
    ICE: { FLYING: 2, GROUND: 2, WATER: .5, GRASS: 2, ICE: .5, DRAGON: 2 },
    DRAGON: { DRAGON: 2 },
  };
  // PureRGB's extra move types, treated as their nearest real type
  const TYPE_ALIAS = { BONEMERANG: 'GROUND', MAGMA: 'FIRE', CRYSTAL: 'ROCK', FLOATING: 'FLYING', '???': '' };
  const normType = (t) => { t = String(t || '').toUpperCase().replace('_TYPE', ''); return (t in TYPE_ALIAS && !(CUR && CUR.chart && CUR.chart[t])) ? TYPE_ALIAS[t] : t; };
  function effectiveness(atkType, defTypes) {
    const C = (CUR && CUR.chart) || CHART;
    if (!atkType || !C[atkType]) return 1;
    let m = 1; for (const t of new Set(defTypes)) { const v = C[atkType][t]; if (v !== undefined) m *= v; }
    return m;
  }

  // ---------- moves ----------
  const SPECIAL = new Set(['GUST', 'WHIRLWIND', 'ROAR', 'SONICBOOM', 'ACID', 'EMBER', 'FLAMETHROWER', 'WATER GUN', 'HYDRO PUMP', 'SURF', 'ICE BEAM', 'BLIZZARD',
    'PSYBEAM', 'BUBBLEBEAM', 'AURORA BEAM', 'HYPER BEAM', 'ABSORB', 'MEGA DRAIN', 'SOLARBEAM', 'PETAL DANCE', 'DRAGON RAGE', 'FIRE SPIN', 'THUNDERSHOCK',
    'THUNDERBOLT', 'THUNDER', 'CONFUSION', 'PSYCHIC', 'NIGHT SHADE', 'SMOG', 'SLUDGE', 'FIRE BLAST', 'SWIFT', 'FIREWALL', 'KINESIS', 'DREAM EATER', 'POISON GAS',
    'BUBBLE', 'FLASH', 'PSYWAVE', 'TRI ATTACK']);
  // effect specs: crit (high crit), hits [min,max], sec [status|stat, chance%], self {stat:+n}, foe {stat:-n}, status, fixed, drain, recoil, ...
  const FX = {
    'KARATE CHOP': { crit: 1 }, 'RAZOR LEAF': { crit: 1 }, 'CRABHAMMER': { crit: 1 }, 'SLASH': { crit: 1 },
    'DOUBLESLAP': { hits: [2, 5] }, 'COMET PUNCH': { hits: [2, 5] }, 'FURY ATTACK': { hits: [2, 5] }, 'PIN MISSILE': { hits: [2, 5] },
    'SPIKE CANNON': { hits: [2, 5] }, 'BARRAGE': { hits: [2, 5] }, 'FURY SWIPES': { hits: [2, 5] },
    'DOUBLE KICK': { hits: [2, 2] }, 'BONEMERANG': { hits: [2, 2] }, 'TWINEEDLE': { hits: [2, 2], sec: ['psn', 20] },
    'FIRE PUNCH': { sec: ['brn', 10] }, 'EMBER': { sec: ['brn', 10] }, 'FLAMETHROWER': { sec: ['brn', 10] }, 'FIRE BLAST': { sec: ['brn', 30] },
    'ICE PUNCH': { sec: ['frz', 10] }, 'ICE BEAM': { sec: ['frz', 10] }, 'BLIZZARD': { sec: ['frz', 10] },
    'THUNDERPUNCH': { sec: ['par', 10] }, 'THUNDERSHOCK': { sec: ['par', 10] }, 'THUNDERBOLT': { sec: ['par', 10] }, 'THUNDER': { sec: ['par', 10] },
    'BODY SLAM': { sec: ['par', 30] }, 'LICK': { sec: ['par', 30] },
    'POISON STING': { sec: ['psn', 20] }, 'SMOG': { sec: ['psn', 40] }, 'SLUDGE': { sec: ['psn', 40] },
    'PSYBEAM': { sec: ['cnf', 10] }, 'CONFUSION': { sec: ['cnf', 10] }, 'DIZZY PUNCH': {},
    'BITE': { sec: ['flinch', 10] }, 'HEADBUTT': { sec: ['flinch', 30] }, 'STOMP': { sec: ['flinch', 30] }, 'ROLLING KICK': { sec: ['flinch', 30] },
    'LOW KICK': { sec: ['flinch', 30] }, 'HYPER FANG': { sec: ['flinch', 10] }, 'BONE CLUB': { sec: ['flinch', 10] },
    'ACID': { sec: ['def', 33] }, 'AURORA BEAM': { sec: ['atk', 33] }, 'BUBBLEBEAM': { sec: ['spd', 33] }, 'BUBBLE': { sec: ['spd', 33] },
    'CONSTRICT': { sec: ['spd', 33] }, 'PSYCHIC': { sec: ['spc', 33] },
    'GUILLOTINE': { ohko: 1 }, 'HORN DRILL': { ohko: 1 }, 'FISSURE': { ohko: 1 },
    'SWORDS DANCE': { self: { atk: 2 } }, 'MEDITATE': { self: { atk: 1 } }, 'SHARPEN': { self: { atk: 1 } }, 'GROWTH': { self: { spc: 1 } },
    'HARDEN': { self: { def: 1 } }, 'WITHDRAW': { self: { def: 1 } }, 'DEFENSE CURL': { self: { def: 1 } }, 'BARRIER': { self: { def: 2 } },
    'ACID ARMOR': { self: { def: 2 } }, 'AMNESIA': { self: { spc: 2 } }, 'AGILITY': { self: { spd: 2 } }, 'DOUBLE TEAM': { self: { eva: 1 } }, 'MINIMIZE': { self: { eva: 1 } },
    'GROWL': { foe: { atk: -1 } }, 'LEER': { foe: { def: -1 } }, 'TAIL WHIP': { foe: { def: -1 } }, 'SCREECH': { foe: { def: -2 } },
    'STRING SHOT': { foe: { spd: -1 } }, 'SAND-ATTACK': { foe: { acc: -1 } }, 'SMOKESCREEN': { foe: { acc: -1 } }, 'FLASH': { foe: { acc: -1 } },
    'SING': { status: 'slp' }, 'SLEEP POWDER': { status: 'slp' }, 'HYPNOSIS': { status: 'slp' }, 'LOVELY KISS': { status: 'slp' }, 'SPORE': { status: 'slp' },
    'THUNDER WAVE': { status: 'par' }, 'STUN SPORE': { status: 'par' }, 'GLARE': { status: 'par' },
    'POISONPOWDER': { status: 'psn' }, 'POISON GAS': { status: 'psn' }, 'TOXIC': { status: 'tox' },
    'CONFUSE RAY': { status: 'cnf' }, 'SUPERSONIC': { status: 'cnf' },
    'SEISMIC TOSS': { fixed: 'level' }, 'NIGHT SHADE': { fixed: 'level' }, 'DRAGON RAGE': { fixed: 40 }, 'SONICBOOM': { fixed: 20 },
    'PSYWAVE': { fixed: 'psywave' }, 'SUPER FANG': { fixed: 'half' },
    'ABSORB': { drain: 1 }, 'MEGA DRAIN': { drain: 1 }, 'LEECH LIFE': { drain: 1 }, 'DRAIN PUNCH': { drain: 1 }, 'DREAM EATER': { drain: 1, needSleep: 1 },
    'TAKE DOWN': { recoil: 4 }, 'DOUBLE-EDGE': { recoil: 4 }, 'SUBMISSION': { recoil: 4 }, 'STRUGGLE': { recoil: 2 },
    'JUMP KICK': { crash: 1 }, 'HI JUMP KICK': { crash: 1 },
    'HYPER BEAM': { recharge: 1 },
    'SOLARBEAM': { charge: 'took in sunlight' }, 'SKULL BASH': { charge: 'lowered its head' }, 'SKY ATTACK': { charge: 'is glowing' }, 'RAZOR WIND': { charge: 'made a whirlwind' },
    'DIG': { charge: 'dug a hole', hide: 1 }, 'FLY': { charge: 'flew up high', hide: 1 },
    'WRAP': { trap: 1 }, 'BIND': { trap: 1 }, 'FIRE SPIN': { trap: 1 }, 'CLAMP': { trap: 1 },
    'THRASH': { rampage: 1 }, 'PETAL DANCE': { rampage: 1 },
    'QUICK ATTACK': { prio: 1 }, 'COUNTER': { prio: -1, counter: 1 },
    'RECOVER': { heal: 2 }, 'SOFTBOILED': { heal: 2 }, 'ROOST': { heal: 2 }, 'REST': { rest: 1 },
    'REFLECT': { screen: 'reflect' }, 'LIGHT SCREEN': { screen: 'light' },
    'HAZE': { haze: 1 }, 'LEECH SEED': { seed: 1 }, 'SUBSTITUTE': { sub: 1 }, 'MIST': { mist: 1 }, 'FOCUS ENERGY': { focus: 1 },
    'SELFDESTRUCT': { boom: 1 }, 'EXPLOSION': { boom: 1 },
    'SWIFT': { sure: 1 }, 'METRONOME': { metronome: 1 }, 'MIRROR MOVE': { mirror: 1 }, 'MIMIC': { mimic: 1 }, 'TRANSFORM': { transform: 1 },
    'CONVERSION': { conversion: 1 }, 'DISABLE': { disable: 1 }, 'SPLASH': { splash: 1 }, 'TELEPORT': { splash: 1 }, 'BIDE': { bide: 1 }, 'RAGE': {},
  };
  // Kestrel Blue / PureBlue (PureRGB 2.7.8) reworked many moves. These override FX by name; read from PureRGB's
  // data/moves/moves.asm and engine/battle/effects.asm (side-effect chances: 10/30% status, 20/40% poison, 33% stat drops).
  const PFX = {
    'COMET PUNCH': { prio: 1 }, 'WING ATTACK': { prio: 1 }, 'SONICBOOM': { prio: 1, sec: ['flinch', 10] }, 'QUICK ATTACK': { prio: 1 },
    'MIRROR MOVE': { prio: 1, mirror: 1 }, 'SWIFT': { prio: 1, sure: 1 }, 'TRANSFORM': { prio: 1, transform: 1 }, 'FLASH': { prio: 1, sec: ['flinch', 10] },
    'MEGA PUNCH': { sec: ['flinch', 10], secType: ['FIGHTING', 30] }, 'VICEGRIP': { sec: ['par', 30] }, 'RAZOR WIND': { heal: 1 },
    'WHIRLWIND': { sec: ['cnf', 30] }, 'ROAR': { sec: ['atk', 33] }, 'DIZZY PUNCH': { sec: ['cnf', 30] },
    'FURY ATTACK': { hits: [2, 2] }, 'BARRAGE': { hits: [2, 2] }, 'FURY SWIPES': {}, 'SPIKE CANNON': { hits: [2, 3] },
    'BONEMERANG': { hits: [2, 2], sec: ['spd', 30] }, 'DRILL PECK': { sec: ['flinch', 30] }, 'WATERFALL': { sec: ['flinch', 30] },
    'ROCK SLIDE': { sec: ['flinch', 10] }, 'LOW KICK': { sec: ['flinch', 30] },
    'TAKE DOWN': { heatRush: 1 }, 'DOUBLE-EDGE': { recoil: 4 }, 'SKY ATTACK': { recoil: 4 }, 'SKULL BASH': { crash: 1 }, 'SOLARBEAM': { sec: ['brn', 10] },
    'POISON STING': { sec: ['psn', 40] }, 'SMOG': { sec: ['psn', 40] }, 'SLUDGE': { sec: ['psn', 40] }, 'POISON GAS': { sec: ['psn', 20], crit: 1 },
    'ACID': { atkOrDef: 33 }, 'PSYWAVE': { sec: ['spc', 33] }, 'SUBMISSION': { selfHit: { atk: 1 } }, 'RAGE': { selfHit: { atk: 1 } },
    'COUNTER': { drain: 1 }, 'SEISMIC TOSS': { fixed: 'level' }, 'NIGHT SHADE': {}, 'DRAGON RAGE': {}, 'SUPER FANG': { fixed: 'twothirds' }, 'EGG BOMB': {},
    'GROWTH': { self: { spc: 1 }, healFrac: 3 }, 'WITHDRAW': { self: { def: 1 }, healFrac: 3 }, 'DEFENSE CURL': { self: { def: 1 }, curl: 1 },
    'MEDITATE': { self: { atk: 1, spc: 1, spd: 1 } }, 'SHARPEN': { self: { atk: 1, acc: 1 } }, 'BIDE': { self: { atk: 1, def: 1 } },
    'TELEPORT': { self: {}, healFrac: 4 }, 'CONSTRICT': { siphon: 1 }, 'KINESIS': { firewall: 1, sec: ['brn', 30] },
    'SELFDESTRUCT': { recoil: 2, missRecoil: 4 },
    // the game's own names for renamed moves
    'ROOST': { heal: 1 }, 'FILTHY SLAM': {}, 'HEAT RUSH': { heatRush: 1 }, 'DRAIN PUNCH': { drain: 1 }, 'SIPHON SNAG': { siphon: 1 },
    'FIREWALL': { firewall: 1, sec: ['brn', 30] }, 'DUST CLAW': {}, 'EXPLOSION': { recoil: 2, missRecoil: 4 },
  };
  // doubles targeting
  const ALL_ADJ = new Set(['EARTHQUAKE', 'SURF', 'SELFDESTRUCT', 'EXPLOSION']);
  const ALL_FOES = new Set(['BLIZZARD', 'ROCK SLIDE', 'RAZOR WIND', 'GROWL', 'LEER', 'TAIL WHIP', 'STRING SHOT', 'POISON GAS', 'SMOG', 'SWIFT', 'ACID']);
  const fxOf = (m) => (!(CUR && CUR.pure === false) && m.name in PFX ? PFX[m.name] : FX[m.name]) || {};
  const isSelfMove = (m) => { const f = fxOf(m); return !!(f.self || f.heal || f.rest || f.screen || f.sub || f.mist || f.focus || f.splash || f.conversion || f.haze || f.metronome || f.bide); };
  const targetKind = (m) => ALL_ADJ.has(m.name) ? 'alladj' : ALL_FOES.has(m.name) ? 'allfoes' : isSelfMove(m) ? 'self' : 'single';
  const setSpecial = (names) => { SPECIAL.clear(); names.forEach((n) => n && SPECIAL.add(n)); };
  const CLASSIC_SPECIAL = new Set(['FIRE', 'WATER', 'GRASS', 'ELECTRIC', 'PSYCHIC', 'ICE', 'DRAGON', 'TRI', 'MAGMA', 'FLOATING']);
  const catFor = (m, split) => !m.power && !fxOf(m).fixed && !fxOf(m).ohko ? 'status' : (split === false ? CLASSIC_SPECIAL.has(normType(m.type)) : SPECIAL.has(m.name)) ? 'special' : 'physical';
  const category = (m) => !m.power && !fxOf(m).fixed && !fxOf(m).ohko ? 'status'
    : (CUR && CUR.split === false ? CLASSIC_SPECIAL.has(m.type) : SPECIAL.has(m.name)) ? 'special' : 'physical';

  // short text for a move card: what the move does besides damage
  const ST_TXT = { brn: 'burn', frz: 'freeze', par: 'paralyze', psn: 'poison', tox: 'badly poison', slp: 'sleep', cnf: 'confuse', flinch: 'flinch' };
  const STAT_SHORT = { atk: 'Atk', def: 'Def', spd: 'Spe', spc: 'Spc', acc: 'Acc', eva: 'Eva' };
  const signed = (o) => Object.entries(o).map(([k, v]) => `${STAT_SHORT[k]} ${v > 0 ? '+' : ''}${v}`).join(', ');
  function describe(mv) {
    const f = fxOf(mv), out = [];
    if (f.prio > 0) out.push('Goes first'); if (f.prio < 0) out.push('Goes last');
    if (f.sec) { const [w, p] = f.sec; out.push(STAT_SHORT[w] ? `${p}% foe ${STAT_SHORT[w]} -1` : `${p}% ${ST_TXT[w]}`); }
    if (f.secType) out.push(`${f.secType[1]}% if user is ${f.secType[0][0] + f.secType[0].slice(1).toLowerCase()}`);
    if (f.atkOrDef) out.push(`${f.atkOrDef}% foe Atk or Def -1`);
    if (f.heatRush) out.push('30% burn; Fire users 40% Spc +1');
    if (f.selfHit) out.push(`User ${signed(f.selfHit)}`);
    if (f.status) out.push(`${ST_TXT[f.status][0].toUpperCase() + ST_TXT[f.status].slice(1)}s the foe`);
    if (f.foe) out.push(`Foe ${signed(f.foe)}`);
    if (f.self && Object.keys(f.self).length) out.push(`User ${signed(f.self)}`);
    if (f.healFrac) out.push(`Heals 1/${f.healFrac} HP`);
    if (f.heal) out.push('Heals 1/2 HP'); if (f.rest) out.push('Full heal, sleeps 2 turns');
    if (f.curl) out.push('Super effective hits land as normal');
    if (f.crit) out.push('High crit rate');
    if (f.hits) out.push(f.hits[0] === f.hits[1] ? `Hits ${f.hits[0]} times` : `Hits ${f.hits[0]}-${f.hits[1]} times`);
    if (f.fixed) out.push(f.fixed === 'level' ? 'Damage = user level' : f.fixed === 'half' ? 'Halves foe HP' : f.fixed === 'twothirds' ? 'Takes 2/3 of foe HP' : f.fixed === 'psywave' ? 'Random up to 1.5x level' : `Always ${f.fixed} HP`);
    if (f.ohko) out.push('One-hit KO (fails on faster foes)');
    if (f.drain) out.push('Drains 1/2 damage'); if (f.needSleep) out.push('Only on sleeping foes');
    if (f.recoil) out.push(`Recoil 1/${f.recoil} of damage`); if (f.missRecoil) out.push(`Miss: lose 1/${f.missRecoil} HP`);
    if (f.crash) out.push('Crash damage on miss'); if (f.recharge) out.push('Recharge next turn');
    if (f.charge) out.push(f.hide ? 'Turn 1 hides, hits turn 2' : 'Charges turn 1, hits turn 2');
    if (f.trap) out.push('Traps 2-5 turns'); if (f.rampage) out.push('2-3 turns, then confused');
    if (f.boom) out.push('User faints'); if (f.sure) out.push('Never misses');
    if (f.screen) out.push(f.screen === 'reflect' ? 'Halves physical damage, 5 turns' : 'Halves special damage, 5 turns');
    if (f.sub) out.push('Substitute (1/4 HP)'); if (f.seed) out.push('Drains 1/16 HP each turn'); if (f.haze) out.push('Resets all stat changes');
    if (f.mist) out.push('Blocks stat drops'); if (f.focus) out.push('Higher crit rate');
    if (f.siphon) out.push('Cures user\'s status'); if (f.firewall) out.push('Double power on burned foes');
    if (f.disable) out.push('Disables a foe move'); if (f.mimic) out.push('Copies a foe move'); if (f.transform) out.push('Becomes the foe');
    if (f.metronome) out.push('Random move'); if (f.mirror) out.push('Uses foe\'s last move'); if (f.conversion) out.push('Changes type');
    if (f.counter) out.push('Returns 2x physical damage'); if (f.bide) out.push('Stores 2 turns, returns 2x');
    if (f.splash) out.push('No effect');
    return out.join(' · ');
  }
  // ---------- rng (mulberry32) ----------
  function rngFrom(seed) {
    let a = seed >>> 0;
    const next = () => { a = (a + 0x6D2B79F5) >>> 0; let t = a; t = Math.imul(t ^ (t >>> 15), t | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61); return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
    return { next, int: (n) => Math.floor(next() * n), chance: (pct) => next() * 100 < pct, get state() { return a; } };
  }

  const STAGE = [25, 28, 33, 40, 50, 66, 100, 150, 200, 250, 300, 350, 400]; // x/100, index stage+6
  const ACC = [33, 37, 43, 50, 60, 75, 100, 133, 166, 200, 233, 266, 300];
  const STAT_NAME = { atk: 'Attack', def: 'Defense', spd: 'Speed', spc: 'Special', acc: 'accuracy', eva: 'evasiveness' };
  const STATUS_NAME = { slp: 'fell asleep', par: 'is paralyzed', psn: 'was poisoned', tox: 'was badly poisoned', brn: 'was burned', frz: 'was frozen solid' };

  // A battle mon (built by the UI from the save): {name, species, level, types:[T,T], stats:{hp,atk,def,spd,spc}, baseSpd, moves:[{name,type,power,acc,pp}]}
  function prepMon(src, side, idx) {
    const m = JSON.parse(JSON.stringify(src));
    m.side = side; m.idx = idx; m.types = m.types.map(normType);
    m.maxhp = m.stats.hp; m.hp = m.hp !== undefined ? Math.min(m.hp, m.maxhp) : m.maxhp; if (m.hp <= 0) m.hp = m.maxhp;
    m.status = ''; m.slp = 0; m.tox = 0;
    m.moves = m.moves.filter((x) => x && x.name).map((x) => ({ ...x, type: normType(x.type), maxpp: x.pp, pp: x.pp }));
    resetVolatile(m);
    return m;
  }
  function resetVolatile(m) {
    m.boost = { atk: 0, def: 0, spd: 0, spc: 0, acc: 0, eva: 0 };
    m.v = {}; // volatile: cnf, seed, sub, focus, mist, recharge, charge, hide, trap, trapBy, rampage, disable, transformed, lastMove, lastDmg...
    if (m.orig) { m.types = m.orig.types; m.stats = m.orig.stats; m.moves = m.orig.moves; delete m.orig; }
  }

  function create(opts) {
    // opts: {seed, doubles, sides:[{name, team:[mon...]}, ...]}
    const B = { seed: opts.seed >>> 0, doubles: !!opts.doubles, turn: 0, log: [], over: false, winner: -1, phase: 'choose', split: opts.split !== false, chart: opts.chart || null, shift: !!opts.shift, pure: opts.pure !== false };
    CUR = B;
    B.rng = rngFrom(B.seed);
    const n = B.doubles ? 2 : 1;
    B.sides = opts.sides.map((s, si) => ({ name: s.name, team: s.team.map((m, i) => prepMon(m, si, i)), active: [], screens: {} }));
    for (const s of B.sides) { for (let i = 0; i < n && i < s.team.length; i++) s.active.push(i); }
    B.log.push({ t: 'start' });
    B.sides.forEach((s, si) => s.active.forEach((i, slot) => { B.log.push({ t: 'switch', side: si, slot, idx: i }); say(B, `${s.name} sent out ${s.team[i].name}!`); }));
    return B;
  }
  const say = (B, text, cls) => B.log.push({ t: 'msg', text, cls });
  const monAt = (B, si, slot) => { const i = B.sides[si].active[slot]; return i === undefined || i < 0 ? null : B.sides[si].team[i]; };
  const alive = (m) => m && m.hp > 0;
  const label = (B, m) => `${B.sides[m.side].name}'s ${m.name}`;

  // What each side must choose now: {side: [{slot, kind:'move'|'replace', options}]}
  function requests(B) {
    if (B && B.sides) CUR = B.chart !== undefined ? B : CUR;
    const out = [[], []];
    B.sides.forEach((s, si) => {
      s.active.forEach((ti, slot) => {
        const m = ti >= 0 ? s.team[ti] : null;
        if (B.phase === 'shift') {
          if ((B.shiftFor || []).includes(si) && alive(m) && bench(B, si).length) out[si].push({ slot, kind: 'shift' });
        } else if (B.phase === 'replace') {
          if ((!m || m.hp <= 0) && bench(B, si).length) out[si].push({ slot, kind: 'replace' });
        } else if (alive(m)) {
          out[si].push({ slot, kind: forcedAction(m) ? 'forced' : 'move' });
        }
      });
      if (B.phase === 'replace') { // can't fill more slots than bench mons
        const b = bench(B, si).length; out[si] = out[si].slice(0, b);
      }
    });
    return out;
  }
  const forcedAction = (m) => m.v.recharge || m.v.charge || m.v.rampage || m.v.bide || (m.v.trapped > 0);
  function bench(B, si) { const s = B.sides[si]; return s.team.map((m, i) => i).filter((i) => s.team[i].hp > 0 && !s.active.includes(i)); }
  function usableMoves(m) {
    const ok = m.moves.map((x, i) => i).filter((i) => m.moves[i].pp > 0 && m.v.disable?.move !== i);
    return ok;
  }

  // choices: [[{slot, kind:'move', move:i, target:{side,slot}} | {slot, kind:'switch', to:i} | {slot, kind:'forced'}], [...]]
  function step(B, choices) {
    CUR = B;
    if (B.over) return;
    if (B.phase === 'replace') {
      const sent = [false, false];
      choices.forEach((cs, si) => (cs || []).forEach((c) => {
        if (c.kind !== 'switch') return; const s = B.sides[si];
        if (s.team[c.to]?.hp > 0 && !s.active.includes(c.to)) { s.active[c.slot] = c.to; resetVolatile(s.team[c.to]); B.log.push({ t: 'switch', side: si, slot: c.slot, idx: c.to }); say(B, `${s.name} sent out ${s.team[c.to].name}!`); sent[si] = true; }
      }));
      B.phase = 'choose';
      // Shift style: when only one side sent a Pokémon in, the other side may switch too
      if (B.shift) {
        const may = [0, 1].filter((si) => sent[1 - si] && !sent[si] && B.sides[si].active.some((i) => i >= 0 && alive(B.sides[si].team[i])) && bench(B, si).length);
        if (may.length) { B.shiftFor = may; B.phase = 'shift'; return; }
      }
      afterFaints(B); return;
    }
    if (B.phase === 'shift') {
      choices.forEach((cs, si) => (cs || []).forEach((c) => { if (c.kind === 'switch' && (B.shiftFor || []).includes(si)) doSwitch(B, si, c.slot, c.to); }));
      B.shiftFor = null; B.phase = 'choose'; afterFaints(B); return;
    }
    B.turn++; B.log.push({ t: 'turn', n: B.turn });
    const acts = [];
    choices.forEach((cs, si) => (cs || []).forEach((c) => {
      const m = monAt(B, si, c.slot); if (!alive(m)) return;
      acts.push({ si, slot: c.slot, c, m, tie: B.rng.next() });
    }));
    for (const a of acts) {
      if (a.c.kind === 'switch') a.pri = 10;
      else if (forcedAction(a.m)) a.pri = 0;
      else { const mv = a.m.moves[a.c.move]; a.pri = mv ? (fxOf(mv).prio || 0) : 0; }
      a.speed = speedOf(a.m);
    }
    acts.sort((x, y) => (y.pri - x.pri) || (y.speed - x.speed) || (x.tie - y.tie));
    for (const a of acts) {
      if (B.over) break;
      if (!alive(a.m) || monAt(B, a.si, a.slot) !== a.m) continue;
      if (a.c.kind === 'switch') doSwitch(B, a.si, a.slot, a.c.to);
      else act(B, a);
      checkEnd(B);
    }
    if (!B.over) endOfTurn(B);
    checkEnd(B);
    if (!B.over) afterFaints(B);
  }
  function afterFaints(B) {
    const req = requests({ ...B, phase: 'replace' });
    if (req[0].length || req[1].length) B.phase = 'replace';
    else {
      // tidy up empty slots (no bench left)
      B.sides.forEach((s) => { s.active = s.active.map((i) => (i >= 0 && s.team[i].hp > 0) ? i : -1); });
      B.phase = 'choose';
    }
  }
  function speedOf(m) { let s = Math.floor(m.stats.spd * STAGE[m.boost.spd + 6] / 100); if (m.status === 'par') s = Math.floor(s / 4); return Math.max(1, s); }
  function doSwitch(B, si, slot, to) {
    const s = B.sides[si], old = monAt(B, si, slot);
    if (!s.team[to] || s.team[to].hp <= 0 || s.active.includes(to)) return;
    if (old) { say(B, `${s.name} withdrew ${old.name}.`); if (old.status === 'tox') old.status = 'psn'; old.tox = 0; resetVolatile(old); }
    for (const o of B.sides[1 - si].active.map((i) => B.sides[1 - si].team[i]).filter(Boolean)) if (o.v.trapBy === old) { o.v.trapBy = null; o.v.trapTurns = 0; }
    s.active[slot] = to; resetVolatile(s.team[to]);
    B.log.push({ t: 'switch', side: si, slot, idx: to });
    say(B, `${s.name} sent out ${s.team[to].name}!`);
  }
  function foesOf(B, m) { return B.sides[1 - m.side].active.map((i) => i >= 0 ? B.sides[1 - m.side].team[i] : null).filter(alive); }
  function allyOf(B, m) { return B.sides[m.side].active.map((i) => i >= 0 ? B.sides[m.side].team[i] : null).filter((x) => alive(x) && x !== m); }

  function act(B, a) {
    const m = a.m;
    // ----- forced continuations -----
    let mvIdx = a.c.move, mv;
    if (m.v.recharge) { m.v.recharge = 0; say(B, `${label(B, m)} must recharge!`); return; }
    if (m.v.trapped > 0) { say(B, `${label(B, m)} can't move!`); return; }
    if (m.v.charge) { mvIdx = m.v.charge.move; a.c.target = m.v.charge.target; }
    else if (m.v.rampage) { mvIdx = m.v.rampage.move; }
    else if (m.v.bide) { mvIdx = m.v.bide.move; }
    mv = m.moves[mvIdx];
    if (!mv || (mv.pp <= 0 && !m.v.charge && !m.v.rampage && !m.v.bide)) {
      if (usableMoves(m).length && mv) { say(B, `${label(B, m)} has no PP left for ${mv.name}!`); return; }
      mv = { name: 'STRUGGLE', type: 'NORMAL', power: 50, acc: 100, pp: 1 };
    }
    // ----- status checks -----
    if (m.status === 'slp') {
      m.slpFor = (m.slpFor || 0) + 1;
      if (--m.slp <= 0) { m.status = ''; m.slpFor = 0; say(B, `${label(B, m)} woke up!`); } else say(B, `${label(B, m)} is fast asleep.`);
      m.v.charge = null; m.v.rampage = null; return; // Gen 1: waking takes the turn
    }
    if (m.status === 'frz') {
      if (B.rng.chance(10)) { m.status = ''; say(B, `${label(B, m)} thawed out!`); } // Gen 2 thaw chance (Gen 1 freeze never ends)
      else { say(B, `${label(B, m)} is frozen solid!`); return; }
    }
    if (m.v.flinch) { m.v.flinch = 0; say(B, `${label(B, m)} flinched!`); m.v.charge = null; return; }
    if (m.v.cnf > 0) {
      m.v.cnfFor = (m.v.cnfFor || 0) + 1;
      if (--m.v.cnf <= 0) { m.v.cnfFor = 0; say(B, `${label(B, m)} snapped out of confusion!`); }
      else {
        say(B, `${label(B, m)} is confused!`);
        if (B.rng.chance(50)) {
          const d = calcDamage(B, m, m, { name: 'CONFUSION HIT', type: '', power: 40 }, { noCrit: true, noStab: true, cat: 'physical' }).dmg;
          hurt(B, m, d); say(B, `It hurt itself in its confusion!`); m.v.charge = null; m.v.rampage = null; return;
        }
      }
    }
    if (m.status === 'par' && B.rng.chance(25)) { say(B, `${label(B, m)} is fully paralyzed!`); m.v.charge = null; m.v.rampage = null; return; }
    if (m.v.disable && m.v.disable.turns > 0 && --m.v.disable.turns <= 0) { say(B, `${label(B, m)}'s ${m.moves[m.v.disable.move]?.name} is no longer disabled.`); m.v.disable = null; }
    // ----- metronome / mirror move -----
    let used = mv;
    const f0 = fxOf(mv);
    if (!m.v.charge && !m.v.rampage && !m.v.bide && mv.name !== 'STRUGGLE') { if (mv.pp > 0) mv.pp--; }
    if (f0.metronome) {
      const pool = (B.movePool || []).filter((x) => x.name !== 'METRONOME' && x.name !== 'STRUGGLE');
      if (!pool.length) { say(B, 'But it failed!'); return; }
      used = { ...pool[B.rng.int(pool.length)] }; say(B, `${label(B, m)} used METRONOME!`);
    } else if (f0.mirror) {
      const t = pickTargets(B, m, mv, a.c.target)[0];
      const last = t && t.v.lastMove;
      say(B, `${label(B, m)} used MIRROR MOVE!`);
      if (!last || last.name === 'MIRROR MOVE') { say(B, 'But it failed!'); return; }
      used = { ...last };
    }
    const f = fxOf(used);
    // two-turn moves: first turn
    if (f.charge && !m.v.charge) {
      B.log.push({ t: 'use', side: m.side, idx: m.idx, type: used.type, move: used.name }); say(B, `${label(B, m)} used ${used.name}!`); say(B, `${label(B, m)} ${f.charge}!`);
      m.v.charge = { move: mvIdx, target: a.c.target }; if (f.hide) m.v.hide = 1; return;
    }
    if (m.v.charge) { m.v.charge = null; m.v.hide = 0; }
    if (f.bide) {
      if (!m.v.bide) { m.v.bide = { move: mvIdx, turns: 2, dmg: 0 }; say(B, `${label(B, m)} is storing energy!`); return; }
      if (--m.v.bide.turns > 0) { say(B, `${label(B, m)} is storing energy!`); return; }
      const dmg = m.v.bide.dmg * 2; m.v.bide = null; say(B, `${label(B, m)} unleashed energy!`);
      const t = foesOf(B, m)[0]; if (!t || !dmg) { say(B, 'But it failed!'); return; }
      hurt(B, t, dmg, m); return;
    }
    B.log.push({ t: 'use', side: m.side, idx: m.idx, type: used.type, move: used.name });
    say(B, `${label(B, m)} used ${used.name}!`);
    m.v.lastMove = used;
    for (const t of foesOf(B, m)) t.v.lastSeenMove = used;
    if (f.rampage && !m.v.rampage) m.v.rampage = { move: mvIdx, turns: 2 + B.rng.int(2) };
    // ----- targets -----
    const targets = pickTargets(B, m, used, a.c.target);
    const spread = targets.length > 1 ? 0.75 : 1;
    if (targetKind(used) === 'self' || f.self) { selfMove(B, m, used, f); finishRampage(B, m); return; }
    if (!targets.length) { say(B, 'But there was no target...'); return; }
    let hitAny = false;
    for (const t of targets) { if (!alive(m)) break; if (useOn(B, m, t, used, f, spread)) hitAny = true; }
    if (f.boom) { m.hp = 0; B.log.push({ t: 'hp', side: m.side, idx: m.idx, hp: 0 }); B.log.push({ t: 'faint', side: m.side, idx: m.idx }); say(B, `${label(B, m)} fainted!`, 'faint'); }
    finishRampage(B, m);
    if (f.recharge && hitAny && targets.some(alive)) m.v.recharge = 1; // Gen 1: no recharge after a KO
  }
  function finishRampage(B, m) {
    if (m.v.rampage && --m.v.rampage.turns <= 0) { m.v.rampage = null; if (alive(m)) { m.v.cnf = 2 + B.rng.int(4); m.v.cnfFor = 0; say(B, `${label(B, m)} became confused due to fatigue!`); } }
  }
  function pickTargets(B, m, mv, target) {
    const tk = targetKind(mv);
    if (tk === 'self') return [m];
    const foes = foesOf(B, m);
    if (tk === 'allfoes') return foes;
    if (tk === 'alladj') return [...foes, ...allyOf(B, m)];
    let t = target && target.side !== undefined ? monAt(B, target.side, target.slot) : null;
    if (!alive(t) || t === m) t = foes[0] || null;
    return t ? [t] : [];
  }
  function accuracyHits(B, m, t, mv, f) {
    if (f.sure) return true;
    if (t.v.hide) return false;
    let acc = Math.floor((mv.acc || 100) * 255 / 100);
    acc = Math.floor(acc * ACC[m.boost.acc + 6] / 100);
    acc = Math.floor(acc * 100 / ACC[t.boost.eva + 6]);
    acc = Math.min(255, Math.max(1, acc));
    return B.rng.int(256) < acc; // Gen 1: even 100% moves can miss (1/256)
  }
  function useOn(B, m, t, mv, f, spread) {
    const cat = category(mv);
    // status-only moves
    if (cat === 'status') {
      if (t !== m && !accuracyHits(B, m, t, mv, f)) { say(B, `${label(B, m)}'s attack missed!`); return false; }
      return statusMove(B, m, t, mv, f);
    }
    if (f.needSleep && t.status !== 'slp') { say(B, `${label(B, t)} isn't asleep, so it failed!`); return false; }
    const type = mv.type === 'TRI' ? ['FIRE', 'ICE', 'ELECTRIC'][B.rng.int(3)] : mv.type;
    const eff = effectiveness(type, t.types);
    if (eff === 0 && !f.fixed) { say(B, `It doesn't affect ${label(B, t)}...`); return false; }
    if (f.counter) {
      const d = m.v.lastPhysTaken || 0; m.v.lastPhysTaken = 0;
      if (!d) { say(B, 'But it failed!'); return false; }
      hurt(B, t, d * 2, m); return true;
    }
    if (!accuracyHits(B, m, t, mv, f)) {
      say(B, `${label(B, m)}'s attack missed!`);
      if (f.crash) { hurt(B, m, 1); say(B, `${label(B, m)} kept going and crashed!`); }
      if (f.missRecoil && alive(m)) { hurt(B, m, Math.max(1, Math.floor(m.maxhp / f.missRecoil))); say(B, `${label(B, m)} is hit with recoil!`); }
      m.v.rampage = m.v.rampage && m.v.rampage; return false;
    }
    if (f.ohko) {
      if (speedOf(t) > speedOf(m)) { say(B, 'But it failed!'); return false; }
      hurt(B, t, t.hp, m); say(B, `It's a one-hit KO!`); return true;
    }
    let hits = 1; if (f.hits) { const [lo, hi] = f.hits; hits = lo === hi ? lo : [2, 2, 2, 3, 3, 3, 4, 5][B.rng.int(8)]; }
    let total = 0, n = 0; B.defer = [];
    for (let h = 0; h < hits && alive(t); h++) {
      let dmg;
      if (f.fixed) dmg = f.fixed === 'level' ? m.level : f.fixed === 'half' ? Math.max(1, Math.floor(t.hp / 2)) : f.fixed === 'twothirds' ? Math.max(1, Math.floor(t.hp * 2 / 3)) : f.fixed === 'psywave' ? Math.max(1, B.rng.int(Math.floor(m.level * 1.5))) : f.fixed;
      else {
        const r = calcDamage(B, m, t, { ...mv, type, power: f.firewall && t.status === 'brn' ? mv.power * 2 : mv.power }, { cat, spread }); dmg = r.dmg;
        if (t.v.curl && eff > 1) dmg = Math.max(1, Math.floor(dmg / eff)); // Defense Curl: super effective hits land as normal
        if (r.crit) say(B, 'Critical hit!');
      }
      hurt(B, t, dmg, m, cat); total += dmg; n++;
    }
    if (hits > 1) say(B, `Hit ${n} time(s)!`);
    if (!f.fixed) { if (eff > 1 && !t.v.curl) say(B, `It's super effective!`); else if (eff < 1) say(B, `It's not very effective...`); }
    for (const x of B.defer) { B.log.push({ t: 'faint', side: x.side, idx: x.idx }); say(B, `${label(B, x)} fainted!`, 'faint'); } B.defer = null;
    if (f.drain && total) { const h = Math.max(1, Math.floor(total / 2)); heal(B, m, h); say(B, `${label(B, m)} drained ${label(B, t)}'s energy.`); }
    if (f.recoil && total && alive(m)) { hurt(B, m, Math.max(1, Math.floor(total / f.recoil))); say(B, `${label(B, m)} is hit with recoil!`); }
    if (type === 'FIRE' && t.status === 'frz' && alive(t)) { t.status = ''; say(B, `${label(B, t)} thawed out!`); }
    if (f.trap && alive(t)) { t.v.trapped = 1 + B.rng.int(4); t.v.trapBy = m; t.v.trapDmg = Math.max(1, Math.floor(t.maxhp / 16)); }
    if (f.sec && alive(t) && !t.v.sub) secondary(B, m, t, f.secType && m.types.includes(f.secType[0]) ? [f.sec[0], f.secType[1]] : f.sec);
    if (f.atkOrDef && alive(t) && !t.v.sub) secondary(B, m, t, [B.rng.int(2) ? 'def' : 'atk', f.atkOrDef]);
    if (f.heatRush) { if (alive(t) && !t.v.sub) secondary(B, m, t, ['brn', 30]); if (alive(m) && m.types.includes('FIRE') && B.rng.chance(40)) boost(B, m, 'spc', 1); }
    if (f.selfHit && alive(m)) for (const [k, v] of Object.entries(f.selfHit)) boost(B, m, k, v);
    if (f.siphon && alive(m) && (m.status || m.v.cnf)) { m.status = ''; m.v.cnf = 0; m.slp = 0; say(B, `${label(B, m)} shook off its status!`); }
    return true;
  }
  function calcDamage(B, m, t, mv, o = {}) {
    const cat = o.cat || category(mv);
    const phys = cat === 'physical';
    const bs = Math.max(1, m.baseSpd || 80);
    let critRate = Math.floor(bs / 2);
    if (fxOf(mv).crit) critRate = Math.min(255, critRate * 8);
    if (m.v.focus) critRate = Math.min(255, critRate * 4);
    const crit = !o.noCrit && B.rng.int(256) < critRate;
    let A = phys ? m.stats.atk : m.stats.spc, D = phys ? t.stats.def : t.stats.spc;
    if (!crit) {
      A = Math.floor(A * STAGE[m.boost[phys ? 'atk' : 'spc'] + 6] / 100);
      D = Math.floor(D * STAGE[t.boost[phys ? 'def' : 'spc'] + 6] / 100);
      if (phys && B.sides[t.side].screens.reflect) D *= 2;
      if (!phys && B.sides[t.side].screens.light) D *= 2;
      if (phys && m.status === 'brn') A = Math.floor(A / 2);
    }
    if (fxOf(mv).boom) D = Math.max(1, Math.floor(D / 2));
    if (A > 255 || D > 255) { A = Math.floor(A / 4); D = Math.floor(D / 4); }
    A = Math.max(1, A); D = Math.max(1, D);
    const L = crit ? m.level * 2 : m.level;
    let dmg = Math.floor(Math.floor(Math.floor(2 * L / 5 + 2) * mv.power * A / D) / 50);
    dmg = Math.min(997, dmg) + 2;
    if (!o.noStab && mv.type && m.types.includes(mv.type)) dmg = Math.floor(dmg * 3 / 2);
    const e = effectiveness(mv.type, t.types);
    if (e !== 1) dmg = Math.floor(dmg * e);
    if (o.spread && o.spread < 1) dmg = Math.floor(dmg * 3 / 4);
    if (dmg > 1) dmg = Math.floor(dmg * (217 + B.rng.int(39)) / 255);
    return { dmg: Math.max(e === 0 ? 0 : 1, dmg), crit };
  }
  function hurt(B, t, dmg, src, cat) {
    if (dmg <= 0) return;
    if (t.v.sub && src && src !== t) {
      t.v.sub -= dmg; say(B, `The substitute took damage for ${label(B, t)}!`);
      if (t.v.sub <= 0) { t.v.sub = 0; say(B, `${label(B, t)}'s substitute broke!`); }
      return;
    }
    const d = Math.min(t.hp, dmg); t.hp -= d;
    if (src && src !== t && cat === 'physical') t.v.lastPhysTaken = d;
    if (t.v.bide) t.v.bide.dmg += d;
    B.log.push({ t: 'hp', side: t.side, idx: t.idx, hp: t.hp, hit: !!(src && src !== t) });
    if (t.hp <= 0) { if (B.defer) B.defer.push(t); else { B.log.push({ t: 'faint', side: t.side, idx: t.idx }); say(B, `${label(B, t)} fainted!`, 'faint'); } t.v = {}; }
  }
  function heal(B, m, h) { const d = Math.min(m.maxhp - m.hp, h); m.hp += d; B.log.push({ t: 'hp', side: m.side, idx: m.idx, hp: m.hp }); return d; }
  function setStatus(B, t, st, quiet) {
    if (st === 'cnf') { if (t.v.cnf > 0) { if (!quiet) say(B, `${label(B, t)} is already confused!`); return false; } t.v.cnf = 2 + B.rng.int(4); t.v.cnfFor = 0; say(B, `${label(B, t)} became confused!`); return true; }
    if (st === 'flinch') { t.v.flinch = 1; return true; }
    if (t.status) { if (!quiet) say(B, `${label(B, t)} already has a status problem.`); return false; }
    if ((st === 'psn' || st === 'tox') && t.types.includes('POISON')) { if (!quiet) say(B, `It doesn't affect ${label(B, t)}...`); return false; }
    if (st === 'brn' && t.types.includes('FIRE')) return false;
    if (st === 'frz' && t.types.includes('ICE')) return false;
    if (t.v.sub && !quiet) { say(B, 'But it failed!'); return false; }
    t.status = st; if (st === 'tox') { t.tox = 0; }
    if (st === 'slp') { t.slp = 1 + B.rng.int(7); t.slpFor = 0; }
    say(B, `${label(B, t)} ${STATUS_NAME[st]}!`);
    return true;
  }
  function secondary(B, m, t, [what, pct]) {
    if (!B.rng.chance(pct)) return;
    if (['atk', 'def', 'spd', 'spc'].includes(what)) { if (!t.v.mist) boost(B, t, what, -1); return; }
    if (what === 'flinch') { if (speedOrder(B, m, t)) t.v.flinch = 1; return; }
    if ((what === 'brn' && t.types.includes('FIRE')) || (what === 'frz' && t.types.includes('ICE'))) return;
    setStatus(B, t, what, true);
  }
  const speedOrder = (B, m, t) => true; // flinch only matters if the target hasn't moved; resolved by turn order already
  function boost(B, t, st, n) {
    const old = t.boost[st], nv = Math.max(-6, Math.min(6, old + n));
    if (nv === old) { say(B, `${label(B, t)}'s ${STAT_NAME[st]} won't go any ${n > 0 ? 'higher' : 'lower'}!`); return false; }
    t.boost[st] = nv;
    say(B, `${label(B, t)}'s ${STAT_NAME[st]} ${n > 0 ? (n > 1 ? 'greatly rose' : 'rose') : (n < -1 ? 'greatly fell' : 'fell')}!`);
    return true;
  }
  function selfMove(B, m, mv, f) {
    if (f.self) {
      for (const [k, v] of Object.entries(f.self)) boost(B, m, k, v);
      if (f.curl) m.v.curl = 1;
      if (f.healFrac && m.hp < m.maxhp) { heal(B, m, Math.max(1, Math.floor(m.maxhp / f.healFrac))); say(B, `${label(B, m)} regained health!`); }
      return true;
    }
    if (f.heal) { if (m.hp >= m.maxhp) { say(B, 'But it failed!'); return false; } heal(B, m, Math.floor(m.maxhp / 2)); say(B, `${label(B, m)} regained health!`); return true; }
    if (f.rest) { if (m.hp >= m.maxhp) { say(B, 'But it failed!'); return false; } heal(B, m, m.maxhp); m.status = 'slp'; m.slp = 2; m.slpFor = 0; m.tox = 0; say(B, `${label(B, m)} started sleeping!`); return true; }
    if (f.screen) { const s = B.sides[m.side]; if (s.screens[f.screen]) { say(B, 'But it failed!'); return false; } s.screens[f.screen] = 5; say(B, `${label(B, m)} is protected by ${mv.name}!`); return true; }
    if (f.sub) { const c = Math.floor(m.maxhp / 4); if (m.v.sub || m.hp <= c) { say(B, 'But it failed!'); return false; } m.hp -= c; m.v.sub = c + 1; B.log.push({ t: 'hp', side: m.side, idx: m.idx, hp: m.hp }); say(B, `${label(B, m)} made a substitute!`); return true; }
    if (f.mist) { m.v.mist = 1; say(B, `${label(B, m)} is shrouded in mist!`); return true; }
    if (f.focus) { m.v.focus = 1; say(B, `${label(B, m)} is getting pumped!`); return true; }
    if (f.haze) {
      for (const s of B.sides) for (const i of s.active) { const x = s.team[i]; if (!x) continue; x.boost = { atk: 0, def: 0, spd: 0, spc: 0, acc: 0, eva: 0 }; x.v.cnf = 0; x.v.cnfFor = 0; x.v.seed = 0; x.v.focus = 0; x.v.mist = 0; x.v.disable = null; }
      for (const s of B.sides) s.screens = {};
      say(B, 'All stat changes were eliminated!'); return true;
    }
    if (f.conversion) { const t = foesOf(B, m)[0]; if (!t) return false; m.types = [...t.types]; say(B, `${label(B, m)} converted its type to ${t.types.join('/')}!`); return true; }
    if (f.splash) { say(B, 'But nothing happened!'); return true; }
    return true;
  }
  function statusMove(B, m, t, mv, f) {
    if (f.status) {
      if (mv.name === 'THUNDER WAVE' && t.types.includes('GROUND')) { say(B, `It doesn't affect ${label(B, t)}...`); return false; }
      return setStatus(B, t, f.status);
    }
    if (f.foe) { if (t.v.mist || t.v.sub) { say(B, 'But it failed!'); return false; } for (const [k, v] of Object.entries(f.foe)) boost(B, t, k, v); return true; }
    if (f.seed) { if (t.types.includes('GRASS') || t.v.seed) { say(B, 'But it failed!'); return false; } t.v.seed = { by: m.side, slot: B.sides[m.side].active.indexOf(m.idx) }; say(B, `${label(B, t)} was seeded!`); return true; }
    if (f.disable) { const ok = t.moves.map((x, i) => i).filter((i) => t.moves[i].pp > 0); if (!ok.length || t.v.disable) { say(B, 'But it failed!'); return false; } const i = ok[B.rng.int(ok.length)]; t.v.disable = { move: i, turns: 1 + B.rng.int(7) }; say(B, `${label(B, t)}'s ${t.moves[i].name} was disabled!`); return true; }
    if (f.mimic) { if (!t.moves.length) return false; const src = t.moves[B.rng.int(t.moves.length)]; const i = m.moves.findIndex((x) => x.name === 'MIMIC'); if (i < 0) return false; if (!m.orig) m.orig = { types: m.types, stats: m.stats, moves: m.moves.map((x) => ({ ...x })) }; m.moves[i] = { ...src, pp: m.moves[i].pp, maxpp: m.moves[i].maxpp }; say(B, `${label(B, m)} learned ${src.name}!`); return true; }
    if (f.transform) {
      if (!m.orig) m.orig = { types: m.types, stats: m.stats, moves: m.moves.map((x) => ({ ...x })) };
      m.types = [...t.types]; m.stats = { ...t.stats, hp: m.stats.hp }; m.moves = t.moves.map((x) => ({ ...x, pp: 5, maxpp: 5 })); m.boost = { ...t.boost };
      say(B, `${label(B, m)} transformed into ${label(B, t)}!`); return true;
    }
    say(B, 'But nothing happened!'); return false;
  }
  function endOfTurn(B) {
    for (const s of B.sides) {
      for (const k of Object.keys(s.screens)) { if (--s.screens[k] <= 0) { delete s.screens[k]; say(B, `${s.name}'s ${k === 'reflect' ? 'Reflect' : 'Light Screen'} wore off.`); } }
    }
    for (const s of B.sides) for (const i of s.active) {
      const m = s.team[i]; if (!alive(m)) continue;
      if (m.v.trapped > 0) { m.v.trapped--; if (m.v.trapBy && alive(m.v.trapBy)) { hurt(B, m, m.v.trapDmg); say(B, `${label(B, m)} is hurt by the trap!`); } else m.v.trapped = 0; }
      if (!alive(m)) continue;
      if (m.status === 'psn' || m.status === 'brn') { hurt(B, m, Math.max(1, Math.floor(m.maxhp / 16))); say(B, `${label(B, m)} is hurt by ${m.status === 'brn' ? 'its burn' : 'poison'}!`); }
      else if (m.status === 'tox') { m.tox++; hurt(B, m, Math.max(1, Math.floor(m.maxhp * m.tox / 16))); say(B, `${label(B, m)} is hurt by poison!`); }
      if (!alive(m)) continue;
      if (m.v.seed) {
        const seed = m.v.seed, d = Math.min(m.hp, Math.max(1, Math.floor(m.maxhp / 16)));
        say(B, `${label(B, m)}'s health is sapped by Leech Seed!`); hurt(B, m, d);
        const by = monAt(B, seed.by, seed.slot); if (alive(by)) heal(B, by, d);
      }
    }
  }
  function checkEnd(B) {
    let left = B.sides.map((s) => s.team.some((m) => m.hp > 0));
    if (left[0] && left[1] && B.turn >= 300) { // safety net against endless stalls
      const pct = B.sides.map((s) => s.team.reduce((a, m) => a + m.hp / m.maxhp, 0));
      say(B, 'The battle went 300 turns! The side with more HP left wins.');
      left = pct[0] === pct[1] ? [false, false] : [pct[0] > pct[1], pct[1] > pct[0]];
    }
    if (left[0] && left[1]) return;
    B.over = true; B.winner = left[0] ? 0 : left[1] ? 1 : -1;
    say(B, B.winner < 0 ? 'It\'s a draw!' : `${B.sides[B.winner].name} won the battle!`, 'win');
  }

  // ---------- computer player ----------
  function aiChoose(B, si, level = 'normal', rng) {
    CUR = B;
    rng = rng || rngFrom((B.seed ^ (B.turn * 7919) ^ (si * 104729)) >>> 0);
    const reqs = requests(B)[si], out = [], taken = new Set();
    for (const r of reqs) {
      if (r.kind === 'replace') {
        const opts = bench(B, si).filter((i) => !taken.has(i));
        let best = opts[0], bv = -1;
        for (const i of opts) { const v = matchup(B, B.sides[si].team[i], foesOf(B, { side: si })); if (v > bv) { bv = v; best = i; } }
        if (level === 'easy') best = opts[rng.int(opts.length)];
        taken.add(best); out.push({ slot: r.slot, kind: 'switch', to: best }); continue;
      }
      const m = monAt(B, si, r.slot);
      if (r.kind === 'forced') { out.push({ slot: r.slot, kind: 'forced' }); continue; }
      if (r.kind === 'shift') { out.push({ slot: r.slot, kind: 'stay' }); continue; }
      const foes = foesOf(B, m);
      let best = null, bv = -1e9;
      for (const i of usableMoves(m)) {
        const mv = m.moves[i];
        for (const t of (targetKind(mv) === 'single' ? foes : [foes[0] || m])) {
          let v = scoreMove(B, m, t, mv);
          if (level === 'easy') v = v * 0.4 + rng.next() * 60;
          else if (level === 'normal') v += rng.next() * 15;
          if (v > bv) { bv = v; best = { slot: r.slot, kind: 'move', move: i, target: t ? { side: t.side, slot: B.sides[t.side].active.indexOf(t.idx) } : null }; }
        }
      }
      if (level === 'hard' && foes.length && bv < 20 && !m.v.trapped) {
        const opts = bench(B, si).filter((i) => !taken.has(i));
        const here = matchup(B, m, foes);
        for (const i of opts) if (matchup(B, B.sides[si].team[i], foes) > here + 40) { best = { slot: r.slot, kind: 'switch', to: i }; taken.add(i); break; }
      }
      out.push(best || { slot: r.slot, kind: 'move', move: 0 });
    }
    return out;
  }
  function estDamagePct(B, m, t, mv) {
    if (!t) return 0;
    const f = fxOf(mv), cat = category(mv);
    if (cat === 'status') return 0;
    if (f.fixed) return 100 * (f.fixed === 'level' ? m.level : f.fixed === 'half' ? t.hp / 2 : f.fixed === 'twothirds' ? t.hp * 2 / 3 : f.fixed === 'psywave' ? m.level * 0.75 : f.fixed) / t.maxhp;
    if (f.ohko) return speedOf(t) > speedOf(m) ? 0 : (mv.acc || 30) * 1.0;
    if (f.needSleep && t.status !== 'slp') return 0;
    const phys = cat === 'physical';
    let A = phys ? m.stats.atk : m.stats.spc, D = phys ? t.stats.def : t.stats.spc;
    A = A * STAGE[m.boost[phys ? 'atk' : 'spc'] + 6] / 100; D = D * STAGE[t.boost[phys ? 'def' : 'spc'] + 6] / 100;
    if (phys && B.sides[t.side].screens.reflect) D *= 2; if (!phys && B.sides[t.side].screens.light) D *= 2;
    let d = ((2 * m.level / 5 + 2) * mv.power * A / Math.max(1, D)) / 50 + 2;
    const type = mv.type === 'TRI' ? 'NORMAL' : mv.type;
    if (m.types.includes(type)) d *= 1.5; d *= effectiveness(type, t.types) * 0.92;
    if (f.hits) d *= f.hits[0] === f.hits[1] ? f.hits[0] : 3;
    if (f.charge && !f.hide) d *= 0.55; if (f.recharge) d *= 0.8; if (f.boom) d *= 0.6;
    return 100 * d * (Math.min(100, mv.acc || 100) / 100) / t.maxhp;
  }
  function scoreMove(B, m, t, mv) {
    const f = fxOf(mv), cat = category(mv);
    if (cat !== 'status') { const p = estDamagePct(B, m, t, mv); return Math.min(p, t ? 100 * t.hp / t.maxhp + 5 : p) + (p >= 100 * (t?.hp || 1) / (t?.maxhp || 1) ? 40 : 0); }
    if (f.status && t) { if (t.status || (f.status === 'cnf' && t.v.cnf)) return -10; const base = { slp: 70, par: 45, tox: 40, psn: 25, cnf: 25 }[f.status] || 20; return base * (mv.acc || 100) / 100; }
    if (f.self) { const k = Object.keys(f.self)[0]; return m.boost[k] >= 2 ? -5 : (m.hp / m.maxhp > 0.6 ? 35 : 5); }
    if (f.heal || f.rest) return m.hp / m.maxhp < 0.45 ? 65 : -10;
    if (f.screen) return B.sides[m.side].screens[f.screen] ? -10 : 25;
    if (f.seed) return t && !t.v.seed && !t.types.includes('GRASS') ? 30 : -10;
    if (f.sub) return m.v.sub || m.hp / m.maxhp < 0.4 ? -10 : 20;
    if (f.foe && t) return 12;
    return 5;
  }
  function matchup(B, m, foes) {
    let v = 100 * m.hp / m.maxhp;
    for (const t of foes) {
      v += Math.max(0, ...m.moves.map((mv) => Math.min(100, estDamagePct(B, m, t, mv)))) * 0.5;
      v -= Math.max(0, ...t.moves.map((mv) => Math.min(100, estDamagePct(B, t, m, mv)))) * 0.5;
    }
    return v;
  }

  return { describe, setSpecial, catFor, create, step, requests, bench, usableMoves, aiChoose, monAt, effectiveness, category, targetKind, normType, fxOf, alive, estDamagePct, rngFrom };
})();
if (typeof module !== 'undefined') module.exports = KBattle;
