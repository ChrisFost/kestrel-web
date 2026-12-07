// Gen 3 battle simulator for Kestrel (singles). Rules follow the Gen 3 games: physical/special by
// move TYPE, natures, IVs/EVs, abilities and common held items; move data and the type chart come
// from the player's own ROM (Gen3.readRom). Deterministic with a seed, so it can run in lockstep.
(function (root) {
  'use strict';
  const G = root.Gen3 || (typeof require !== 'undefined' ? require('./gen3.js') : null);
  const A = { DRIZZLE: 2, SPEED_BOOST: 3, BATTLE_ARMOR: 4, STURDY: 5, LIMBER: 7, STATIC: 9, VOLT_ABSORB: 10, WATER_ABSORB: 11, COMPOUND_EYES: 14, INSOMNIA: 15, IMMUNITY: 17, FLASH_FIRE: 18, SHIELD_DUST: 19, OWN_TEMPO: 20, INTIMIDATE: 22, ROUGH_SKIN: 24, WONDER_GUARD: 25, LEVITATE: 26, EFFECT_SPORE: 27, CLEAR_BODY: 29, NATURAL_CURE: 30, SERENE_GRACE: 32, SWIFT_SWIM: 33, CHLOROPHYLL: 34, HUGE_POWER: 37, POISON_POINT: 38, INNER_FOCUS: 39, MAGMA_ARMOR: 40, WATER_VEIL: 41, SOUNDPROOF: 43, RAIN_DISH: 44, SAND_STREAM: 45, THICK_FAT: 47, EARLY_BIRD: 48, FLAME_BODY: 49, KEEN_EYE: 51, HYPER_CUTTER: 52, TRUANT: 54, HUSTLE: 55, SHED_SKIN: 61, GUTS: 62, MARVEL_SCALE: 63, OVERGROW: 65, BLAZE: 66, TORRENT: 67, SWARM: 68, ROCK_HEAD: 69, DROUGHT: 70, VITAL_SPIRIT: 72, WHITE_SMOKE: 73, PURE_POWER: 74, SHELL_ARMOR: 75, CLOUD_NINE: 13, AIR_LOCK: 77 };
  const T = { NORMAL: 0, FIGHTING: 1, FLYING: 2, POISON: 3, GROUND: 4, ROCK: 5, BUG: 6, GHOST: 7, STEEL: 8, FIRE: 10, WATER: 11, GRASS: 12, ELECTRIC: 13, PSYCHIC: 14, ICE: 15, DRAGON: 16, DARK: 17 };
  const STAT = ['HP', 'Attack', 'Defense', 'Speed', 'Sp. Atk', 'Sp. Def', 'accuracy', 'evasion'];
  // stat-change effects: effect id -> [stat index 1..7, stages, target self?]
  const STAGE = {};
  [[10, 1], [11, 2], [12, 3], [13, 4], [14, 5], [15, 6], [16, 7]].forEach(([e, s]) => { STAGE[e] = [s, 1, true]; STAGE[e + 40] = [s, 2, true]; });
  [[18, 1], [19, 2], [20, 3], [21, 4], [22, 5], [23, 6], [24, 7]].forEach(([e, s]) => { STAGE[e] = [s, -1, false]; STAGE[e + 40] = [s, -2, false]; });
  const STAGE_HIT = { 68: [1, -1], 69: [2, -1], 70: [3, -1], 71: [4, -1], 72: [5, -1], 73: [6, -1], 74: [7, -1] };
  const STATUS_HIT = { 2: 'psn', 4: 'brn', 5: 'frz', 6: 'par', 202: 'tox', 209: 'psn', 200: 'brn', 125: 'brn' };
  const TYPE_ITEMS = { 'Silk Scarf': 0, 'Black Belt': 1, 'Sharp Beak': 2, 'Poison Barb': 3, 'Soft Sand': 4, 'Hard Stone': 5, 'Silverpowder': 6, 'Spell Tag': 7, 'Metal Coat': 8, 'Charcoal': 10, 'Mystic Water': 11, 'Miracle Seed': 12, 'Magnet': 13, 'Twistedspoon': 14, 'Nevermeltice': 15, 'Dragon Fang': 16, 'Blackglasses': 17 };
  const stageMul = (s) => (s >= 0 ? (2 + s) / 2 : 2 / (2 - s));
  const accMul = (s) => (s >= 0 ? (3 + s) / 3 : 3 / (3 - s));

  function rng(seed) { let s = (Math.imul(seed >>> 0, 2654435761) ^ 0x9E3779B9) >>> 0 || 1; for (let k = 0; k < 8; k++) { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; } return () => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s / 4294967296; }; }

  // a battler from a decoded Gen 3 Pokémon (Gen3.derive'd) or a plain spec
  function makeMon(D, m) {
    const sp = D.species[m.species];
    const stats = m.calc || G.calcStats(sp, m, m.level);
    return {
      species: m.species, name: (m.nickname || sp.name), level: m.level, types: sp.types.slice(), stats, maxHP: stats[0],
      hp: m.hp !== undefined && m.hp > 0 ? Math.min(m.hp, stats[0]) : stats[0], ability: sp.abilities[m.abilityNum && sp.abilities[1] ? 1 : 0],
      item: m.item ? D.items[m.item] || '' : '', moves: m.moves.filter(Boolean).map((id) => ({ id, pp: D.moves[id] ? D.moves[id].pp : 0 })),
      orig: null, ivs: m.ivs, friendship: m.friendship === undefined ? 255 : m.friendship, nature: m.pid % 25, status: '', sleep: 0, tox: 0,
    };
  }
  function fresh(mon) { Object.assign(mon, { disable: null, encore: null, taunt: 0, torment: false, dbond: false, mudSport: false, waterSport: false, charged: false, ingrain: false, wish: 0, yawn: 0, endure: false, lastProtect: 0, semi: '', focusEnergy: false, st: [0, 0, 0, 0, 0, 0, 0, 0], conf: 0, flinch: false, protect: 0, sub: 0, seed: false, trap: 0, charge: null, lock: null, recharge: false, focus: false, ff: false, truant: false, lastMove: 0, turnsOut: 0, hitThisTurn: 0, curse: false }); }

  class Battle {
    constructor(D, teams, opts = {}) {
      this.D = D; this.r = rng(opts.seed || 12345); this.log = []; this.turn = 0; this.weather = ''; this.weatherT = 0; this.over = -1;
      this.side = teams.map((t, i) => ({ name: (opts.names || ['You', 'Foe'])[i], team: t.map((m) => makeMon(D, m)), act: 0, screens: { ref: 0, ls: 0 } }));
      this.side.forEach((s) => s.team.forEach(fresh));
      this.say(`${this.side[1].name} sent out ${this.mon(1).name}! ${this.side[0].name} sent out ${this.mon(0).name}!`, 'lt');
      this.entry(0); this.entry(1);
    }
    say(t, c) { this.log.push({ t, c: c || '' }); }
    mon(i) { return this.side[i].team[this.side[i].act]; }
    who(i) { return `${this.side[i].name === 'You' ? '' : this.side[i].name + '\'s '}${this.mon(i).name}`; }
    weatherOn() { const a = this.mon(0).ability, b = this.mon(1).ability; return [A.CLOUD_NINE, A.AIR_LOCK].includes(a) || [A.CLOUD_NINE, A.AIR_LOCK].includes(b) ? '' : this.weather; }
    entry(i) {
      const m = this.mon(i), f = this.mon(1 - i); m.turnsOut = 0;
      if (m.ability === A.INTIMIDATE && f.hp > 0) { if ([A.CLEAR_BODY, A.WHITE_SMOKE, A.HYPER_CUTTER].includes(f.ability)) this.say(`${this.who(1 - i)}'s ${this.D.abilities[f.ability]} kept its Attack up.`); else { f.st[1] = Math.max(-6, f.st[1] - 1); this.say(`${this.who(i)}'s Intimidate cut ${this.who(1 - i)}'s Attack!`); } }
      const wx = { [A.DRIZZLE]: 'rain', [A.DROUGHT]: 'sun', [A.SAND_STREAM]: 'sand' }[m.ability];
      if (wx) { this.weather = wx; this.weatherT = 0; this.say(`${this.who(i)}'s ${this.D.abilities[m.ability]}: ${{ rain: 'it started to rain!', sun: 'the sunlight got bright!', sand: 'a sandstorm brewed!' }[wx]}`); }
    }
    // legal choices for side i: {moves:[{i, ok}], switches:[team idx]}
    options(i) {
      const m = this.mon(i);
      const sw = this.side[i].team.map((x, k) => k).filter((k) => k !== this.side[i].act && this.side[i].team[k].hp > 0);
      if (m.hp <= 0) return { mustSwitch: true, moves: [], switches: sw };
      if (m.charge || m.lock || m.recharge) return { forced: true, moves: [], switches: [] };
      const moves = m.moves.map((x, k) => ({ i: k, ok: x.pp > 0 && !(m.disable && m.disable.id === x.id) && !(m.encore && m.encore.id !== x.id) && !(m.taunt && this.D.moves[x.id] && !this.D.moves[x.id].power) }));
      return { moves, switches: m.trap ? [] : sw, struggle: !moves.some((x) => x.ok) };
    }
    // choice: {move: k} | {switch: k}; returns when the turn (or forced replacements) is done
    play(c0, c1) {
      if (this.over >= 0) return;
      const ch = [c0, c1];
      // replacements after a faint
      if (this.mon(0).hp <= 0 || this.mon(1).hp <= 0) {
        for (const i of [0, 1]) if (this.mon(i).hp <= 0 && ch[i] && ch[i].switch !== undefined) this.doSwitch(i, ch[i].switch);
        return;
      }
      this.turn++; this.say(`Turn ${this.turn}`, 'lt');
      for (const i of [0, 1]) { const m = this.mon(i); m.flinch = false; m.protectNow = false; m.hitThisTurn = 0; m.focus = false; }
      // switches go first
      const order = [0, 1].map((i) => ({ i, c: ch[i] || {} }));
      for (const o of order) if (o.c.switch !== undefined && this.options(o.i).switches.includes(o.c.switch)) { this.doSwitch(o.i, o.c.switch); o.done = true; }
      const acts = order.filter((o) => !o.done).map((o) => {
        const m = this.mon(o.i); let k = o.c.move;
        if (m.charge) k = m.charge.k; else if (m.lock) k = m.lock.k;
        const mv = m.recharge ? null : (this.options(o.i).struggle && !m.charge && !m.lock) ? { id: 165, name: 'Struggle', power: 50, type: 0, acc: 0, effect: 48, pp: 1, priority: 0, flags: 1, struggle: true } : this.D.moves[(m.moves[k] || {}).id];
        if (mv && mv.effect === 170) m.focus = true; // Focus Punch
        return { ...o, k, mv };
      });
      const spe = (i) => { const m = this.mon(i); let s = Math.floor(m.stats[3] * stageMul(m.st[3])); if (m.status === 'par') s = Math.floor(s / 4); const w = this.weatherOn(); if ((m.ability === A.SWIFT_SWIM && w === 'rain') || (m.ability === A.CHLOROPHYLL && w === 'sun')) s *= 2; return s; };
      acts.sort((a, b) => ((b.mv ? b.mv.priority : 0) - (a.mv ? a.mv.priority : 0)) || (spe(b.i) - spe(a.i)) || (this.r() < 0.5 ? -1 : 1));
      for (const a of acts) { if (this.over >= 0) break; const m = this.mon(a.i); if (m.hp <= 0 || this.side[a.i].act !== this.side[a.i].team.indexOf(m)) continue; this.useMove(a.i, a.k, a.mv); this.checkEnd(); }
      if (this.over < 0) this.endTurn();
    }
    doSwitch(i, k) {
      const old = this.mon(i); if (old.orig) { Object.assign(old, old.orig); old.orig = null; }
      if (old.hp > 0) { this.say(`${this.who(i)}, come back!`); if (old.ability === A.NATURAL_CURE) old.status = ''; }
      this.side[i].act = k; fresh(this.mon(i)); if (this.mon(i).status === 'tox') this.mon(i).tox = 0;
      this.say(`${this.side[i].name === 'You' ? 'Go' : this.side[i].name + ' sent out'} ${this.mon(i).name}!`);
      this.entry(i);
    }
    checkEnd() {
      for (const i of [0, 1]) if (this.side[i].team.every((m) => m.hp <= 0)) { this.over = 1 - i; this.say(`${this.side[1 - i].name === 'You' ? 'You win!' : this.side[1 - i].name + ' wins!'}`, 'win'); return true; }
      return false;
    }
    hurt(i, n, why) { const m = this.mon(i); n = Math.max(1, Math.floor(n)); m.hp = Math.max(0, m.hp - n); if (why) this.say(why); if (m.hp <= 0) this.faint(i); return n; }
    heal(i, n) { const m = this.mon(i); const before = m.hp; m.hp = Math.min(m.maxHP, m.hp + Math.max(1, Math.floor(n))); return m.hp - before; }
    faint(i) {
      this.say(`${this.who(i)} fainted!`, 'faint');
      const o = this.mon(1 - i);
      if (this.mon(i).dbondBy === undefined && this.attacker === 1 - i && this.mon(i).dbond && o.hp > 0) { this.mon(i).dbondBy = 1; o.hp = 0; this.say(`${this.who(i)} took ${this.who(1 - i)} down with it!`); this.say(`${this.who(1 - i)} fainted!`, 'faint'); }
    }
    canStatus(i, s, fromFoe) {
      const m = this.mon(i);
      if (m.hp <= 0 || m.status) return false;
      if (fromFoe && m.sub) return false;
      if (fromFoe && this.side[i].screens.sg) return false;
      const ab = m.ability, ty = m.types;
      if (s === 'slp' && [A.INSOMNIA, A.VITAL_SPIRIT].includes(ab)) return false;
      if ((s === 'psn' || s === 'tox') && (ab === A.IMMUNITY || ty.includes(T.POISON) || ty.includes(T.STEEL))) return false;
      if (s === 'brn' && (ab === A.WATER_VEIL || ty.includes(T.FIRE))) return false;
      if (s === 'frz' && (ab === A.MAGMA_ARMOR || ty.includes(T.ICE) || this.weatherOn() === 'sun')) return false;
      if (s === 'par' && ab === A.LIMBER) return false;
      return true;
    }
    setStatus(i, s) {
      const m = this.mon(i); m.status = s; if (s === 'slp') m.sleep = 2 + Math.floor(this.r() * 4); if (s === 'tox') m.tox = 0;
      this.say(`${this.who(i)} ${{ slp: 'fell asleep!', psn: 'was poisoned!', tox: 'was badly poisoned!', brn: 'was burned!', frz: 'was frozen solid!', par: 'is paralyzed! It may be unable to move!' }[s]}`);
      if (m.item === 'Lum Berry' || (s === 'slp' && m.item === 'Chesto Berry') || (s === 'par' && m.item === 'Cheri Berry') || ((s === 'psn' || s === 'tox') && m.item === 'Pecha Berry') || (s === 'brn' && m.item === 'Rawst Berry') || (s === 'frz' && m.item === 'Aspear Berry')) { m.status = ''; this.say(`${this.who(i)}'s ${m.item} cured it!`); m.item = ''; }
    }
    stage(i, s, n, byFoe) {
      const m = this.mon(i);
      if (byFoe && n < 0 && ([A.CLEAR_BODY, A.WHITE_SMOKE].includes(m.ability) || (s === 1 && m.ability === A.HYPER_CUTTER) || (s === 6 && m.ability === A.KEEN_EYE))) { this.say(`${this.who(i)}'s ${this.D.abilities[m.ability]} prevents stat loss!`); return false; }
      if (byFoe && n < 0 && m.sub) return false;
      const v = Math.max(-6, Math.min(6, m.st[s] + n));
      if (v === m.st[s]) { this.say(`${this.who(i)}'s ${STAT[s]} won't go ${n > 0 ? 'higher' : 'lower'}!`); return false; }
      m.st[s] = v; this.say(`${this.who(i)}'s ${STAT[s]} ${n > 1 ? 'sharply rose' : n > 0 ? 'rose' : n < -1 ? 'harshly fell' : 'fell'}!`); return true;
    }
    effType(mv, i) { // Hidden Power and Weather Ball change type
      const m = this.mon(i);
      if (mv.effect === 135) { const v = m.ivs; const t = Math.floor(((v[0] & 1) + 2 * (v[1] & 1) + 4 * (v[2] & 1) + 8 * (v[3] & 1) + 16 * (v[4] & 1) + 32 * (v[5] & 1)) * 15 / 63); return [1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17][t]; }
      if (mv.effect === 203) return { rain: T.WATER, sun: T.FIRE, sand: T.ROCK, hail: T.ICE }[this.weatherOn()] ?? mv.type;
      return mv.type;
    }
    power(mv, i, j) {
      const m = this.mon(i), f = this.mon(j);
      switch (mv.effect) {
        case 135: { const v = m.ivs; return Math.floor((((v[0] >> 1) & 1) + 2 * ((v[1] >> 1) & 1) + 4 * ((v[2] >> 1) & 1) + 8 * ((v[3] >> 1) & 1) + 16 * ((v[4] >> 1) & 1) + 32 * ((v[5] >> 1) & 1)) * 40 / 63) + 30; }
        case 121: return Math.max(1, Math.floor(m.friendship * 10 / 25));
        case 123: return Math.max(1, Math.floor((255 - m.friendship) * 10 / 25));
        case 99: { const p = Math.floor(m.hp * 48 / m.maxHP); return p <= 1 ? 200 : p <= 4 ? 150 : p <= 9 ? 100 : p <= 16 ? 80 : p <= 32 ? 40 : 20; }
        case 190: return Math.max(1, Math.floor(150 * m.hp / m.maxHP));
        case 169: return m.status && m.status !== 'slp' ? 140 : 70;
        case 171: return f.status === 'par' ? 120 : 60;
        case 185: return m.hitThisTurn ? 120 : 60;
        case 203: return this.weatherOn() ? 100 : 50;
        case 196: return 60; // Low Kick: weight is not read from the ROM
        case 126: { const r = this.r(); return r < 0.05 ? 10 : r < 0.15 ? 30 : r < 0.35 ? 50 : r < 0.65 ? 70 : r < 0.85 ? 90 : r < 0.95 ? 110 : 150; }
        case 122: return 40;
      }
      return mv.power;
    }
    // full damage calc; returns {dmg, eff, crit}
    calc(i, j, mv, forceRoll) {
      const m = this.mon(i), f = this.mon(j), D = this.D;
      const type = this.effType(mv, i), phys = G.PHYSICAL_TYPES.has(type);
      let eff = G.effectiveness(D, type, f.types);
      if (type === T.GROUND && f.ability === A.LEVITATE) eff = 0;
      if (f.ability === A.WONDER_GUARD && eff <= 1 && !mv.struggle) eff = 0;
      if (mv.struggle) eff = 1;
      if (eff === 0) return { dmg: 0, eff, crit: false };
      let power = this.power(mv, i, j);
      const crit = !forceRoll && ![A.BATTLE_ARMOR, A.SHELL_ARMOR].includes(f.ability) && this.r() < ([43, 75, 200].includes(mv.effect) || mv.id === 2 || mv.id === 75 || mv.id === 152 || mv.id === 163 || mv.id === 177 || mv.id === 238 || mv.id === 348 ? 1 / 8 : 1 / 16) * (m.focusEnergy ? 4 : 1);
      let atk = phys ? m.stats[1] : m.stats[4], def = phys ? f.stats[2] : f.stats[5];
      const as = phys ? m.st[1] : m.st[4], ds = phys ? f.st[2] : f.st[5];
      if (phys && [A.HUGE_POWER, A.PURE_POWER].includes(m.ability)) atk *= 2;
      if (m.item === 'Choice Band' && phys) atk = Math.floor(atk * 1.5);
      if (m.item === 'Light Ball' && D.species[m.species].name === 'Pikachu' && !phys) atk *= 2;
      if (m.item === 'Thick Club' && /Cubone|Marowak/.test(D.species[m.species].name) && phys) atk *= 2;
      if (m.item === 'Deepseatooth' && D.species[m.species].name === 'Clamperl' && !phys) atk *= 2;
      if (f.item === 'Metal Powder' && D.species[f.species].name === 'Ditto' && phys) def *= 2;
      if (f.item === 'Deepseascale' && D.species[f.species].name === 'Clamperl' && !phys) def *= 2;
      if (m.item === 'Soul Dew' && /Latios|Latias/.test(D.species[m.species].name) && !phys) atk = Math.floor(atk * 1.5);
      if (f.item === 'Soul Dew' && /Latios|Latias/.test(D.species[f.species].name) && !phys) def = Math.floor(def * 1.5);
      if (phys && m.ability === A.HUSTLE) atk = Math.floor(atk * 1.5);
      if (phys && m.ability === A.GUTS && m.status) atk = Math.floor(atk * 1.5);
      if (phys && f.ability === A.MARVEL_SCALE && f.status) def = Math.floor(def * 1.5);
      if (f.ability === A.THICK_FAT && (type === T.FIRE || type === T.ICE)) atk = Math.floor(atk / 2);
      if (TYPE_ITEMS[m.item] === type) power = Math.floor(power * 1.1);
      if (m.hp * 3 <= m.maxHP && ((m.ability === A.OVERGROW && type === T.GRASS) || (m.ability === A.BLAZE && type === T.FIRE) || (m.ability === A.TORRENT && type === T.WATER) || (m.ability === A.SWARM && type === T.BUG))) power = Math.floor(power * 1.5);
      if (m.ff && type === T.FIRE) power = Math.floor(power * 1.5);
      if (m.charged && type === T.ELECTRIC) { power *= 2; }
      if ((type === T.ELECTRIC && (m.mudSport || f.mudSport)) || (type === T.FIRE && (m.waterSport || f.waterSport))) power = Math.floor(power / 2);
      if (mv.effect === 7) def = Math.max(1, Math.floor(def / 2)); // Explosion halves defense in Gen 3
      atk = Math.floor(atk * stageMul(crit ? Math.max(0, as) : as)); def = Math.floor(def * stageMul(crit ? Math.min(0, ds) : ds));
      let d = Math.floor(Math.floor(Math.floor(2 * m.level / 5 + 2) * power * atk / Math.max(1, def)) / 50);
      if (phys && m.status === 'brn' && m.ability !== A.GUTS) d = Math.floor(d / 2);
      const scr = this.side[j].screens; if (!crit && ((phys && scr.ref) || (!phys && scr.ls))) d = Math.floor(d / 2);
      const w = this.weatherOn();
      if (w === 'rain') { if (type === T.WATER) d = Math.floor(d * 1.5); else if (type === T.FIRE) d = Math.floor(d / 2); }
      if (w === 'sun') { if (type === T.FIRE) d = Math.floor(d * 1.5); else if (type === T.WATER) d = Math.floor(d / 2); }
      if (w && w !== 'sun' && mv.effect === 151) d = Math.floor(d / 2);
      d += 2;
      if (crit) d *= 2;
      if (mv.effect === 169 && false) d *= 1;
      if (m.types.includes(type)) d = Math.floor(d * 1.5);
      d = Math.floor(d * eff);
      if (!forceRoll) d = Math.floor(d * (85 + Math.floor(this.r() * 16)) / 100);
      return { dmg: Math.max(1, d), eff, crit, type, phys };
    }
    hits(i, j, mv) {
      const m = this.mon(i), f = this.mon(j);
      if ([17, 101].includes(mv.effect) || !mv.acc) return true; // always-hit moves
      if (f.semi && !((f.semi === 'fly' && [87, 239, 18, 327].includes(mv.id)) || (f.semi === 'dig' && [89, 90, 222].includes(mv.id)) || (f.semi === 'dive' && [57, 250].includes(mv.id)))) return false;
      if (mv.effect === 38) { if (f.level > m.level) return false; return this.r() * 100 < (m.level - f.level + 30); }
      let acc = mv.acc;
      if (mv.effect === 152 && this.weatherOn() === 'rain') return true;
      if (mv.effect === 152 && this.weatherOn() === 'sun') acc = 50;
      const st = Math.max(-6, Math.min(6, m.st[6] - f.st[7]));
      acc = acc * accMul(st);
      if (m.ability === A.COMPOUND_EYES) acc *= 1.3;
      if (m.ability === A.HUSTLE && G.PHYSICAL_TYPES.has(this.effType(mv, i))) acc *= 0.8;
      if (f.item === 'Brightpowder' || f.item === 'Lax Incense') acc *= 0.9;
      return this.r() * 100 < acc;
    }
    useMove(i, k, mv) {
      const m = this.mon(i), j = 1 - i, f = this.mon(j), D = this.D;
      if (m.recharge) { m.recharge = false; this.say(`${this.who(i)} must recharge!`); return; }
      if (m.ability === A.TRUANT) { m.truant = !m.truant; if (!m.truant) { this.say(`${this.who(i)} is loafing around!`); return; } }
      // status checks
      if (m.status === 'slp') {
        m.sleep -= m.ability === A.EARLY_BIRD ? 2 : 1;
        if (m.sleep <= 0) { m.status = ''; this.say(`${this.who(i)} woke up!`); }
        else if (!(mv && (mv.effect === 92 || mv.effect === 97))) { this.say(`${this.who(i)} is fast asleep.`); m.charge = null; return; }
      }
      if (m.status === 'frz') { if (this.r() < 0.2 || (mv && mv.effect === 125)) { m.status = ''; this.say(`${this.who(i)} thawed out!`); } else { this.say(`${this.who(i)} is frozen solid!`); return; } }
      if (m.flinch) { this.say(`${this.who(i)} flinched!`); m.charge = null; return; }
      if (m.conf > 0) {
        m.conf--; if (!m.conf) this.say(`${this.who(i)} snapped out of confusion!`);
        else { this.say(`${this.who(i)} is confused!`); if (this.r() < 0.5) { const own = this.calc(i, i, { power: 40, type: 0, effect: 0, struggle: true }, false); this.hurt(i, own.dmg, 'It hurt itself in its confusion!'); m.charge = null; m.lock = null; return; } }
      }
      if (m.status === 'par' && this.r() < 0.25) { this.say(`${this.who(i)} is paralyzed! It can't move!`); m.charge = null; m.lock = null; return; }
      if (!mv) return;
      if (mv.effect === 170 && m.hitThisTurn) { this.say(`${this.who(i)} lost its focus and couldn't move!`); return; }
      // two-turn moves
      const twoTurn = { 39: 'whipped up a whirlwind!', 75: 'is glowing!', 145: 'tucked in its head!', 151: 'took in sunlight!', 155: '' };
      if (twoTurn[mv.effect] !== undefined && !m.charge && !(mv.effect === 151 && this.weatherOn() === 'sun')) {
        if (!mv.struggle && m.moves[k]) m.moves[k].pp--;
        m.charge = { k }; if (mv.effect === 155) { m.semi = /Dig/.test(mv.name) ? 'dig' : /Dive/.test(mv.name) ? 'dive' : 'fly'; this.say(`${this.who(i)} ${m.semi === 'dig' ? 'dug a hole!' : m.semi === 'dive' ? 'hid underwater!' : 'flew up high!'}`); }
        else this.say(`${this.who(i)} ${twoTurn[mv.effect]}`);
        if (mv.effect === 145) this.stage(i, 2, 1);
        return;
      }
      const wasCharging = !!m.charge; m.charge = null; m.semi = '';
      if (!wasCharging && !m.lock && !mv.struggle && m.moves[k]) m.moves[k].pp = Math.max(0, m.moves[k].pp - (f.ability === 46 ? 2 : 1));
      this.say(`${this.who(i)} used ${mv.name}!`, 'use');
      m.lastMove = mv.id; m.dbond = false; this.attacker = i;
      if (mv.effect === 158 && m.turnsOut > 0) { this.say('But it failed!'); return; }
      if ((mv.effect === 8 && f.status !== 'slp') || (mv.effect === 92 && m.status !== 'slp')) { this.say('But it failed!'); return; }
      if (mv.effect === 97) {
        const others = m.moves.filter((x) => x.id !== mv.id && this.D.moves[x.id] && ![97, 39, 75, 145, 151, 155, 170].includes(this.D.moves[x.id].effect));
        if (m.status !== 'slp' || !others.length) { this.say('But it failed!'); return; }
        const pick = this.D.moves[others[Math.floor(this.r() * others.length)].id]; this.say(`${this.who(i)} used ${pick.name}!`, 'use');
        mv = { ...pick, fromSleepTalk: true };
      }
      // moves that target the user or the field
      if (this.selfMove(i, mv)) return;
      if (f.hp <= 0) { this.say('But there was no target...'); return; }
      if (f.protectNow && mv.flags !== undefined && (mv.flags & 2 || mv.power)) { this.say(`${this.who(j)} protected itself!`); return; }
      if (!this.hits(i, j, mv)) { this.say(`${this.who(i)}'s attack missed!`); if (mv.effect === 45) this.hurt(i, m.maxHP / 2 > 0 ? Math.floor(this.calc(i, j, mv, true).dmg / 2) : 1, `${this.who(i)} kept going and crashed!`); m.lock = null; return; }
      const type = this.effType(mv, i);
      // absorbing abilities
      if (!mv.struggle && (mv.power || mv.effect === 67 || mv.effect === 33)) {
        if (type === T.WATER && f.ability === A.WATER_ABSORB && mv.power) { this.heal(j, f.maxHP / 4); this.say(`${this.who(j)}'s Water Absorb restored HP!`); return; }
        if (type === T.ELECTRIC && f.ability === A.VOLT_ABSORB && (mv.power || mv.effect === 67)) { this.heal(j, f.maxHP / 4); this.say(`${this.who(j)}'s Volt Absorb restored HP!`); return; }
        if (type === T.FIRE && f.ability === A.FLASH_FIRE && mv.power && f.status !== 'frz') { f.ff = true; this.say(`${this.who(j)}'s Flash Fire raised its fire power!`); return; }
      }
      if (!mv.power && ![87, 88, 40, 41, 130, 89, 144, 189, 38, 99].includes(mv.effect)) { this.statusMove(i, j, mv, type); return; }
      // damage
      if (mv.effect === 38) { if (f.ability === A.STURDY) { this.say(`${this.who(j)} held on with Sturdy!`); return; } this.hurt(j, f.hp, 'It\'s a one-hit KO!'); return; }
      const fixed = { 87: m.level, 41: 40, 130: 20, 40: Math.max(1, Math.floor(f.hp / 2)), 88: Math.max(1, Math.floor(m.level * (5 + Math.floor(this.r() * 11)) / 10)), 189: Math.max(0, f.hp - m.hp) }[mv.effect];
      let total = 0, eff = 1;
      if (fixed !== undefined) {
        eff = G.effectiveness(D, type, f.types); if (eff === 0 && mv.effect !== 189) { this.say(`It doesn't affect ${this.who(j)}...`); return; }
        if (mv.effect === 189 && fixed <= 0) { this.say('But it failed!'); return; }
        total = this.dealt(i, j, fixed, mv);
      } else if (mv.effect === 89 || mv.effect === 144) {
        const lh = m.lastHit; if (!lh || lh.phys !== (mv.effect === 89)) { this.say('But it failed!'); return; }
        total = this.dealt(i, j, lh.n * 2, mv);
      } else {
        const n = mv.effect === 29 ? [2, 2, 2, 3, 3, 3, 4, 5][Math.floor(this.r() * 8)] : (mv.effect === 44 || mv.effect === 77) ? 2 : mv.effect === 104 ? 3 : 1;
        let hitCount = 0;
        for (let h = 0; h < n && f.hp > 0 && m.hp > 0; h++) {
          const c = this.calc(i, j, mv, false); eff = c.eff;
          if (c.eff === 0) { this.say(`It doesn't affect ${this.who(j)}...`); return; }
          let dmg = c.dmg; if (mv.effect === 104) dmg = Math.floor(dmg * (h + 1));
          if (c.crit) this.say('A critical hit!');
          if (mv.effect === 101 && dmg >= f.hp) dmg = f.hp - 1;
          total += this.dealt(i, j, dmg, mv, c.phys); hitCount++;
          if (mv.effect === 77 && f.hp > 0 && this.r() < 0.2 && this.canStatus(j, 'psn', true)) this.setStatus(j, 'psn');
        }
        if (n > 1) this.say(`Hit ${hitCount} time(s)!`);
        if (eff > 1) this.say('It\'s super effective!'); else if (eff < 1) this.say('It\'s not very effective...');
      }
      if (m.item === 'Shell Bell' && total > 0) this.heal(i, total / 8);
      this.afterHit(i, j, mv, total, type);
    }
    dealt(i, j, dmg, mv, phys) {
      const f = this.mon(j), m = this.mon(i);
      if (f.sub && !mv.sound) { const n = Math.min(f.sub, dmg); f.sub -= n; this.say(f.sub ? 'The substitute took the damage!' : `${this.who(j)}'s substitute faded!`); return 0; }
      if (dmg >= f.hp && (f.endure || (f.item === 'Focus Band' && this.r() < 0.1))) { dmg = f.hp - 1; this.say(`${this.who(j)} hung on!`); }
      const n = Math.min(f.hp, dmg); f.hp -= n; f.hitThisTurn = 1;
      f.lastHit = { n, phys: phys === undefined ? G.PHYSICAL_TYPES.has(mv.type) : phys };
      if (f.hp <= 0) this.faint(j);
      else {
        if (f.item === 'Sitrus Berry' && f.hp * 2 <= f.maxHP) { this.heal(j, 30); this.say(`${this.who(j)}'s Sitrus Berry restored HP!`); f.item = ''; }
        if (f.item === 'Oran Berry' && f.hp * 2 <= f.maxHP) { this.heal(j, 10); this.say(`${this.who(j)}'s Oran Berry restored HP!`); f.item = ''; }
        if (mv.flags & 1) { // contact abilities
          if (f.ability === A.ROUGH_SKIN) this.hurt(i, m.maxHP / 16, `${this.who(i)} was hurt by Rough Skin!`);
          const cs = f.ability === A.STATIC ? 'par' : f.ability === A.FLAME_BODY ? 'brn' : f.ability === A.POISON_POINT ? 'psn' : f.ability === A.EFFECT_SPORE ? ['psn', 'par', 'slp'][Math.floor(this.r() * 3)] : '';
          if (cs && this.r() < (f.ability === A.EFFECT_SPORE ? 0.1 : 1 / 3) && this.canStatus(i, cs)) { this.say(`${this.who(j)}'s ${this.D.abilities[f.ability]}!`); this.setStatus(i, cs); }
        }
      }
      return n;
    }
    afterHit(i, j, mv, total, type) {
      const m = this.mon(i), f = this.mon(j), e = mv.effect;
      const chance = Math.min(100, (mv.chance || 0) * (m.ability === A.SERENE_GRACE ? 2 : 1));
      const roll = () => f.hp > 0 && f.ability !== A.SHIELD_DUST && this.r() * 100 < chance;
      if (STATUS_HIT[e] && roll() && this.canStatus(j, STATUS_HIT[e], true)) this.setStatus(j, STATUS_HIT[e]);
      if (e === 36 && roll()) { const s = ['par', 'brn', 'frz'][Math.floor(this.r() * 3)]; if (this.canStatus(j, s, true)) this.setStatus(j, s); }
      if ((e === 31 || e === 150 || e === 146 || e === 75 || e === 158) && f.hp > 0 && f.ability !== A.INNER_FOCUS && (e === 158 || roll()) && !f.sub) f.flinch = true;
      if (e === 152 && roll() && this.canStatus(j, 'par', true)) this.setStatus(j, 'par');
      if (e === 76 && roll() && !f.conf && f.ability !== A.OWN_TEMPO) { f.conf = 2 + Math.floor(this.r() * 4); this.say(`${this.who(j)} became confused!`); }
      if (STAGE_HIT[e] && roll()) this.stage(j, STAGE_HIT[e][0], STAGE_HIT[e][1], true);
      if (e === 138 && this.r() * 100 < chance) this.stage(i, 2, 1); if (e === 139 && this.r() * 100 < chance) this.stage(i, 1, 1);
      if (e === 140 && this.r() * 100 < chance) [1, 2, 3, 4, 5].forEach((s) => this.stage(i, s, 1));
      if (e === 3 || e === 8) { if (total) { const n = this.heal(i, total / 2); if (n) this.say(`${this.who(j)} had its energy drained!`); } }
      if ((e === 48 || e === 198 || e === 7) && m.ability !== A.ROCK_HEAD || mv.struggle) {
        if (e === 7) { m.hp = 0; this.faint(i); }
        else if (total) this.hurt(i, mv.struggle ? m.maxHP / 4 : total / (e === 198 ? 3 : 4), `${this.who(i)} is hit with recoil!`);
      }
      if (e === 80) m.recharge = f.hp > 0;
      if (e === 204) this.stage(i, 4, -2); if (e === 182) { this.stage(i, 1, -1); this.stage(i, 2, -1); }
      if (e === 42 && f.hp > 0 && !f.trap) { f.trap = 2 + Math.floor(this.r() * 4); this.say(`${this.who(j)} was trapped!`); }
      if (e === 129) { m.trap = 0; m.seed = false; }
      if (e === 27) { if (!m.lock) m.lock = { k: m.moves.findIndex((x) => x.id === mv.id), n: 1 + Math.floor(this.r() * 2) }; else if (--m.lock.n <= 0) { m.lock = null; if (!m.conf && m.ability !== A.OWN_TEMPO) { m.conf = 2 + Math.floor(this.r() * 4); this.say(`${this.who(i)} became confused due to fatigue!`); } } }
      if (e === 188 && f.hp > 0 && f.item) { this.say(`${this.who(i)} knocked off ${this.who(j)}'s ${f.item}!`); f.item = ''; }
      if (e === 34) this.say('Coins scattered everywhere!');
    }
    selfMove(i, mv) {
      const m = this.mon(i), e = mv.effect, j = 1 - i, f = this.mon(j);
      if (STAGE[e] && STAGE[e][2]) { this.stage(i, STAGE[e][0], STAGE[e][1]); return true; }
      switch (e) {
        case 32: case 157: case 132: case 133: case 134: { let n = m.maxHP / 2; const w = this.weatherOn(); if (e >= 132 && e <= 134) n = w === 'sun' ? m.maxHP * 2 / 3 : w ? m.maxHP / 4 : m.maxHP / 2; const h = this.heal(i, n); this.say(h ? `${this.who(i)} regained health!` : 'But it failed!'); return true; }
        case 37: if (m.hp === m.maxHP || [A.INSOMNIA, A.VITAL_SPIRIT].includes(m.ability)) { this.say('But it failed!'); return true; } m.status = 'slp'; m.sleep = 3; m.hp = m.maxHP; this.say(`${this.who(i)} slept and became healthy!`); return true;
        case 111: case 116: { const ok = !m.lastProtect || this.r() < 1 / (1 << Math.min(m.lastProtect, 4)); if (ok) { if (e === 111) m.protectNow = true; else m.endure = true; m.lastProtect = (m.lastProtect || 0) + 1; this.say(`${this.who(i)} ${e === 111 ? 'protected itself!' : 'braced itself!'}`); } else { this.say('But it failed!'); m.lastProtect = 0; } return true; }
        case 35: case 65: { const s = this.side[i].screens, key = e === 65 ? 'ref' : 'ls'; if (s[key]) { this.say('But it failed!'); return true; } s[key] = 5; this.say(e === 65 ? 'Reflect raised Defense!' : 'Light Screen raised Sp. Def!'); return true; }
        case 25: [0, 1].forEach((x) => this.mon(x).st.fill(0)); this.say('All stat changes were eliminated!'); return true;
        case 46: this.say(`${this.who(i)} is shrouded in mist!`); return true;
        case 47: m.focusEnergy = true; this.say(`${this.who(i)} is getting pumped!`); return true;
        case 79: if (m.sub || m.hp * 4 <= m.maxHP) { this.say('But it failed!'); return true; } m.sub = Math.floor(m.maxHP / 4); m.hp -= m.sub; this.say(`${this.who(i)} made a substitute!`); return true;
        case 142: if (m.hp * 2 <= m.maxHP) { this.say('But it failed!'); return true; } m.hp -= Math.floor(m.maxHP / 2); m.st[1] = 6; this.say(`${this.who(i)} cut its own HP and maximized Attack!`); return true;
        case 109: if (m.types.includes(T.GHOST)) { this.hurt(i, m.maxHP / 2, `${this.who(i)} cut its own HP and laid a curse on ${this.who(j)}!`); f.curse = true; return true; } this.stage(i, 3, -1); this.stage(i, 1, 1); this.stage(i, 2, 1); return true;
        case 208: this.stage(i, 1, 1); this.stage(i, 2, 1); return true;
        case 211: this.stage(i, 4, 1); this.stage(i, 5, 1); return true;
        case 212: this.stage(i, 1, 1); this.stage(i, 3, 1); return true;
        case 206: this.stage(i, 2, 1); this.stage(i, 5, 1); return true;
        case 156: this.stage(i, 2, 1); return true;
        case 108: this.stage(i, 7, 1); return true;
        case 136: case 137: case 115: case 164: { const w = { 136: 'rain', 137: 'sun', 115: 'sand', 164: 'hail' }[e]; if (this.weather === w) { this.say('But it failed!'); return true; } this.weather = w; this.weatherT = 5; this.say({ rain: 'It started to rain!', sun: 'The sunlight got bright!', sand: 'A sandstorm brewed!', hail: 'It started to hail!' }[w]); return true; }
        case 102: case 193: if (e === 102) this.side[i].team.forEach((x) => { x.status = ''; }); else m.status = ''; this.say(e === 102 ? 'A bell chimed! The team was healed of status.' : `${this.who(i)}'s status returned to normal!`); return true;
        case 85: this.say('But nothing happened!'); return true;
        case 153: case 28: if (e === 28) { const sw = this.options(j).switches; if (sw.length && !f.semi) { this.doSwitch(j, sw[Math.floor(this.r() * sw.length)]); return true; } } this.say('But it failed!'); return true;
        case 179: m.wish = 2; this.say(`${this.who(i)} made a wish!`); return true;
        case 181: m.ingrain = true; m.trap = 99; this.say(`${this.who(i)} planted its roots!`); return true;
        case 174: m.charged = true; this.say(`${this.who(i)} began charging power!`); return true;
        case 98: m.dbond = true; this.say(`${this.who(i)} is trying to take its foe down with it!`); return true;
        case 124: { const s = this.side[i].screens; if (s.sg) { this.say('But it failed!'); return true; } s.sg = 5; this.say('Your team became cloaked in a mystical veil!'.replace('Your', this.side[i].name === 'You' ? 'Your' : this.side[i].name + '\'s')); return true; }
        case 201: m.mudSport = true; this.say('Electricity\'s power was weakened!'); return true;
        case 210: m.waterSport = true; this.say('Fire\'s power was weakened!'); return true;
        case 113: this.say(`${this.who(i)} identified ${this.who(j)}!`); f.st[7] = Math.min(f.st[7], 0); return true;
        case 127: { const sw = this.options(i).switches; if (!sw.length) { this.say('But it failed!'); return true; } const keep = m.st.slice(), sub = m.sub, k2 = this.bpChoice !== undefined ? this.bpChoice : sw[0]; this.doSwitch(i, sw.includes(k2) ? k2 : sw[0]); this.mon(i).st = keep; this.mon(i).sub = sub; this.say(`${this.who(i)} received the stat changes!`); return true; }
        case 57: if (f.hp <= 0 || f.semi) { this.say('But it failed!'); return true; } m.orig = { types: m.types, stats: m.stats, moves: m.moves, ability: m.ability }; m.types = f.types.slice(); m.stats = [m.stats[0], ...f.stats.slice(1)]; m.st = f.st.slice(); m.moves = f.moves.map((x) => ({ id: x.id, pp: 5 })); m.ability = f.ability; this.say(`${this.who(i)} transformed into ${this.D.species[f.species].name}!`); return true;
      }
      return false;
    }
    statusMove(i, j, mv, type) {
      const m = this.mon(i), f = this.mon(j), e = mv.effect;
      const status = { 1: 'slp', 66: 'psn', 33: 'tox', 67: 'par', 167: 'brn' }[e];
      if (status) {
        if (e === 67 && G.effectiveness(this.D, type, f.types) === 0) { this.say(`It doesn't affect ${this.who(j)}...`); return; }
        if (f.status) { this.say(`${this.who(j)} is already ${{ slp: 'asleep', psn: 'poisoned', tox: 'poisoned', brn: 'burned', par: 'paralyzed', frz: 'frozen' }[f.status]}!`); return; }
        if (!this.canStatus(j, status, true)) { this.say('But it failed!'); return; }
        this.setStatus(j, status); return;
      }
      if (STAGE[e]) { this.stage(j, STAGE[e][0], STAGE[e][1], true); return; }
      if (e === 49 || e === 118 || e === 166) {
        if (e === 118) this.stage(j, 1, 2, false); if (e === 166) this.stage(j, 4, 1, false);
        if (f.conf || f.ability === A.OWN_TEMPO || f.sub) { this.say('But it failed!'); return; }
        f.conf = 2 + Math.floor(this.r() * 4); this.say(`${this.who(j)} became confused!`); return;
      }
      if (e === 84) { if (f.types.includes(T.GRASS) || f.seed) { this.say('But it failed!'); return; } f.seed = true; this.say(`${this.who(j)} was seeded!`); return; }
      if (e === 205) { this.stage(j, 1, -1, true); this.stage(j, 2, -1, true); return; }
      if (e === 187) { if (f.status || f.yawn) { this.say('But it failed!'); return; } f.yawn = 2; this.say(`${this.who(i)} made ${this.who(j)} drowsy!`); return; }
      if (e === 91) { const avg = Math.floor((m.hp + f.hp) / 2); m.hp = Math.min(m.maxHP, avg); f.hp = Math.min(f.maxHP, avg); this.say('The battlers shared their pain!'); return; }
      if (e === 168) { m.hp = 0; this.stage(j, 1, -2, true); this.stage(j, 4, -2, true); this.faint(i); return; }
      if (e === 106) { f.trap = 99; this.say(`${this.who(j)} can't escape now!`); return; }
      if (e === 86) { const mid = f.lastMove; if (!mid || f.disable) { this.say('But it failed!'); return; } f.disable = { id: mid, n: 2 + Math.floor(this.r() * 4) }; this.say(`${this.who(j)}'s ${this.D.moves[mid].name} was disabled!`); return; }
      if (e === 90) { const mid = f.lastMove; if (!mid || f.encore || !f.moves.some((x) => x.id === mid)) { this.say('But it failed!'); return; } f.encore = { id: mid, n: 2 + Math.floor(this.r() * 5) }; this.say(`${this.who(j)} got an encore!`); return; }
      if (e === 175) { if (f.taunt) { this.say('But it failed!'); return; } f.taunt = 2; this.say(`${this.who(j)} fell for the taunt!`); return; }
      if (e === 100) { const x = f.moves.find((y) => y.id === f.lastMove); if (!x || !x.pp) { this.say('But it failed!'); return; } const n = Math.min(x.pp, 2 + Math.floor(this.r() * 4)); x.pp -= n; this.say(`It reduced the PP of ${this.who(j)}'s ${this.D.moves[x.id].name} by ${n}!`); return; }
      if (e === 165) { f.torment = true; this.say(`${this.who(j)} was subjected to torment!`); return; }
      this.say(`${mv.name} has no effect in this simulator yet.`);
    }
    endTurn() {
      const w = this.weatherOn();
      if (this.weather && this.weatherT > 0 && --this.weatherT === 0) { this.say({ rain: 'The rain stopped.', sun: 'The sunlight faded.', sand: 'The sandstorm subsided.', hail: 'The hail stopped.' }[this.weather]); this.weather = ''; }
      for (const i of [0, 1]) {
        const m = this.mon(i); if (m.hp <= 0) continue; m.turnsOut++;
        if (m.wish && --m.wish === 0) { this.heal(i, m.maxHP / 2); this.say(`${this.who(i)}'s wish came true!`); }
        if (w === 'sand' && !m.types.some((t) => [T.ROCK, T.GROUND, T.STEEL].includes(t))) this.hurt(i, m.maxHP / 16, `${this.who(i)} is buffeted by the sandstorm!`);
        if (w === 'hail' && !m.types.includes(T.ICE)) this.hurt(i, m.maxHP / 16, `${this.who(i)} is pelted by hail!`);
        if (m.hp <= 0) continue;
        if (w === 'rain' && m.ability === A.RAIN_DISH) this.heal(i, m.maxHP / 16);
        if (m.ingrain) this.heal(i, m.maxHP / 16);
        if (m.item === 'Leftovers' && m.hp < m.maxHP) { this.heal(i, m.maxHP / 16); this.say(`${this.who(i)} restored a little HP using its Leftovers!`); }
        if (m.seed) { const n = this.hurt(i, m.maxHP / 8, `${this.who(i)}'s health is sapped by Leech Seed!`); const o = this.mon(1 - i); if (o.hp > 0) this.heal(1 - i, n); }
        if (m.hp <= 0) continue;
        if (m.status === 'psn') this.hurt(i, m.maxHP / 8, `${this.who(i)} is hurt by poison!`);
        if (m.status === 'tox') { m.tox++; this.hurt(i, m.maxHP * m.tox / 16, `${this.who(i)} is hurt by poison!`); }
        if (m.status === 'brn') this.hurt(i, m.maxHP / 8, `${this.who(i)} is hurt by its burn!`);
        if (m.hp > 0 && m.curse) this.hurt(i, m.maxHP / 4, `${this.who(i)} is afflicted by the curse!`);
        if (m.hp > 0 && m.trap && m.trap < 99) { m.trap--; this.hurt(i, m.maxHP / 16, `${this.who(i)} is hurt by the trap!`); }
        if (m.hp > 0 && m.yawn && --m.yawn === 0 && this.canStatus(i, 'slp')) this.setStatus(i, 'slp');
        if (m.hp > 0 && m.ability === A.SHED_SKIN && m.status && this.r() < 1 / 3) { m.status = ''; this.say(`${this.who(i)}'s Shed Skin cured it!`); }
        if (m.hp > 0 && m.ability === A.SPEED_BOOST && m.turnsOut > 1) this.stage(i, 3, 1);
        if (m.disable && --m.disable.n <= 0) { m.disable = null; this.say(`${this.who(i)} is no longer disabled!`); }
        if (m.encore && --m.encore.n <= 0) { m.encore = null; this.say(`${this.who(i)}'s encore ended!`); }
        if (m.taunt && --m.taunt <= 0) m.taunt = 0;
        if (m.endure) m.endure = false; if (!m.protectNow && !m.endure) m.lastProtect = m.lastProtect && m.protectNow ? m.lastProtect : 0;
      }
      for (const s of this.side) { if (s.screens.ref && --s.screens.ref === 0) this.say('Reflect wore off.'); if (s.screens.ls && --s.screens.ls === 0) this.say('Light Screen wore off.'); if (s.screens.sg && --s.screens.sg === 0) this.say('Safeguard wore off.'); }
      this.checkEnd();
    }
    // simple AI: best expected damage, KO first; sometimes sets up or statuses when safe; switches out of bad matchups rarely
    ai(i) {
      const o = this.options(i), m = this.mon(i), f = this.mon(1 - i), D = this.D;
      if (o.forced) return {};
      if (o.mustSwitch) { let best = o.switches[0], bs = -1e9; for (const k of o.switches) { const c = this.side[i].team[k]; let s = 0; for (const mv of c.moves) { const d = D.moves[mv.id]; if (d && d.power) s = Math.max(s, G.effectiveness(D, d.type, f.types) * (c.types.includes(d.type) ? 1.5 : 1) * d.power); } if (s > bs) { bs = s; best = k; } } return { switch: best }; }
      if (o.struggle) return { move: 0 };
      let best = -1, score = -1e9;
      for (const x of o.moves) {
        if (!x.ok) continue; const mv = D.moves[m.moves[x.i].id]; if (!mv) continue;
        let s;
        if (mv.power || [87, 41, 130, 40, 88].includes(mv.effect)) {
          const c = this.calc(i, 1 - i, mv, true); s = c.dmg * (mv.acc ? mv.acc / 100 : 1);
          if (c.dmg >= f.hp) s += 1000 + (mv.priority > 0 ? 200 : 0);
          if (mv.effect === 7) s = m.hp * 4 < m.maxHP ? s : -50;
          if (mv.effect === 80) s *= 0.7;
        } else {
          s = 0;
          const st = { 1: 'slp', 66: 'psn', 33: 'tox', 67: 'par', 167: 'brn' }[mv.effect];
          if (st && !f.status && this.canStatus(1 - i, st, true)) s = f.hp * 0.35 + (st === 'slp' ? 40 : 15);
          else if (STAGE[mv.effect] && STAGE[mv.effect][2] && m.st[STAGE[mv.effect][0]] < 2 && m.hp * 2 > m.maxHP && this.turn < 4) s = 30 + this.r() * 20;
          else if ([32, 157, 132, 133, 134].includes(mv.effect) && m.hp * 2 < m.maxHP) s = 60;
          else if ([208, 211, 212, 142].includes(mv.effect) && m.hp * 2 > m.maxHP && this.turn < 4) s = 45;
          else if ([35, 65, 84].includes(mv.effect) && this.turn < 3) s = 20;
          else s = 1 + this.r() * 5;
        }
        s *= 0.9 + this.r() * 0.2;
        if (s > score) { score = s; best = x.i; }
      }
      return { move: Math.max(0, best) };
    }
  }

  // random team for the computer: species near the player's strength, level-up moves at that level
  function randomTeam(D, n, level, seed, opts = {}) {
    const r = rng(seed); const team = [];
    const pool = D.species.filter((sp) => sp.id && sp.dex > 0 && sp.dex <= 386 && sp.base[0] && (opts.legends || sp.catchRate > 3) && D.learn[sp.id] && D.learn[sp.id].length);
    const bst = (sp) => sp.base.reduce((a, b) => a + b, 0);
    const cap = level < 20 ? 360 : level < 35 ? 450 : level < 50 ? 520 : 999;
    const ok = pool.filter((sp) => bst(sp) <= cap);
    while (team.length < n && ok.length) {
      const sp = ok[Math.floor(r() * ok.length)]; if (team.some((m) => m.species === sp.id)) continue;
      const learn = [...new Set(D.learn[sp.id].filter(([lv]) => lv <= level).map(([, mv]) => mv))];
      // prefer damaging moves matching the better attacking stat, keep up to 1 status move
      const phy = sp.base[1] >= sp.base[4];
      const scored = learn.map((id) => { const mv = D.moves[id]; let s = mv.power ? mv.power * (sp.types.includes(mv.type) ? 1.5 : 1) * (G.PHYSICAL_TYPES.has(mv.type) === phy ? 1.2 : 0.8) : 35; return [id, s + r() * 25]; }).sort((a, b) => b[1] - a[1]);
      const moves = []; let statusN = 0;
      for (const [id] of scored) { if (moves.length >= 4) break; const mv = D.moves[id]; if (!mv.power && statusN >= 1) continue; if (!mv.power) statusN++; moves.push(id); }
      const pid = (r() * 2 ** 32) >>> 0;
      const m = { pid, otid: 1, nickname: sp.name.toUpperCase(), species: sp.id, level, moves, ivs: [0, 0, 0, 0, 0, 0].map(() => Math.floor(r() * 32)), evs: [0, 0, 0, 0, 0, 0], abilityNum: r() < 0.5 ? 1 : 0, friendship: 255, item: 0 };
      team.push(m);
    }
    return team;
  }

  const Gen3Battle = { Battle, randomTeam, makeMon, rng };
  if (typeof module !== 'undefined' && module.exports) module.exports = Gen3Battle; else root.Gen3Battle = Gen3Battle;
})(typeof window !== 'undefined' ? window : globalThis);
