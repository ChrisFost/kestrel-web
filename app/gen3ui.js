// Gen 3 (GBA Pokémon) panels for the phone app: builds the same panel shapes the Gen 1 assist
// produces, from the running game's RAM and the battery save. Data tables come from the player's ROM.
/* global Gen3, Core, Player, DB */
const G3 = {
  D: null, live: null, save: null, saveKey: '', t0: 0,
  C: { text: 0xe6e8ef, dim: 0x9aa3b5, good: 0x6ee07a, bad: 0xff6b6b, warn: 0xffc94d, head: 0xffffff, acc: 0x6aa0ff, grey: 0xb8bcc8, orange: 0xff9a3a, phys: 0xffb27a, spec: 0x9ab8ff },
  TC: [0xa8a878, 0xc03028, 0xa890f0, 0xa040a0, 0xe0c068, 0xb8a038, 0xa8b820, 0x705898, 0xb8b8d0, 0x68a090, 0xf08030, 0x6890f0, 0x78c850, 0xf8d030, 0xf85888, 0x98d8d8, 0x7038f8, 0x705848],
  async start(game) {
    this.D = null; this.live = null; this.save = null; this.saveT = 0;
    if (!game || game.system !== 'gba' || typeof Gen3 === 'undefined') return false;
    const rom = await DB.get('roms', game.id); if (!rom) return false;
    const D = Gen3.readRom(new Uint8Array(rom));
    if (!D.ok) { console.log('Gen 3 panels off:', D.why); return false; }
    this.D = D; this.live = new Gen3.Live(D, D.game); this.t0 = performance.now();
    return true;
  },
  mem(a, n) { const p = Core.m._k_mem(a, n); return Core.m.HEAPU8.subarray(p, p + n); },
  sp(id) { return (this.D.species[id] || { name: '#' + id, types: [0, 0], base: [0, 0, 0, 0, 0, 0] }); },
  mv(id) { return this.D.moves[id]; },
  typeName(t) { return Gen3.TYPES[t] || '?'; },
  types(ts) { return [...new Set(ts)].map((t) => this.typeName(t)).join('/'); },
  // his rule: grey neutral, green super, red immune, yellow status, orange not very effective
  moveColor(mv, defTypes) {
    if (!mv) return this.C.dim;
    if (!mv.power) return this.C.warn;
    const e = Gen3.effectiveness(this.D, mv.type, defTypes);
    return e === 0 ? this.C.bad : e > 1 ? this.C.good : e < 1 ? this.C.orange : this.C.grey;
  },
  statusText(s1) { if (!s1) return ''; if (s1 & 7) return 'SLP'; if (s1 & 0x80) return 'TOX'; if (s1 & 8) return 'PSN'; if (s1 & 0x10) return 'BRN'; if (s1 & 0x20) return 'FRZ'; if (s1 & 0x40) return 'PAR'; return ''; },
  hpLine(name, lv, hp, max, extra = '') {
    const f = max ? hp / max : 0, c = f > 0.5 ? this.C.good : f > 0.2 ? this.C.warn : this.C.bad;
    return { s: [[name, this.C.head], [`  Lv${lv}  `, this.C.dim], [`${hp}/${max}`, this.C.text], [extra ? '  ' + extra : '', this.C.bad]], bar: f, barc: c };
  },
  // a 4-move list for the active battler vs the foe, with damage as % of foe HP
  moveLines(mine, foe, compact) {
    const out = [];
    mine.moves.forEach((id, i) => {
      if (!id) return; const mv = this.mv(id); if (!mv) return;
      const col = this.moveColor(mv, foe.types);
      const s = [[mv.name.padEnd(13), col]];
      if (!mv.power) s.push(['STATUS', this.C.warn]);
      else {
        const phys = Gen3.PHYSICAL_TYPES.has(mv.type);
        s.push([(phys ? 'PHYS ' : 'SPEC '), phys ? this.C.phys : this.C.spec]);
        const d = Gen3.damage(this.D, mine, foe, mv);
        if (d && foe.maxHP) {
          const lo = Math.round(d.min * 100 / foe.maxHP), hi = Math.round(d.max * 100 / foe.maxHP);
          const ko = d.min >= foe.hp ? ' KO' : d.max >= foe.hp ? ' KO?' : '';
          s.push([d.eff === 0 ? 'no effect' : `${lo}-${hi}%${ko}`, col]);
        }
      }
      if (!compact) s.push([`  ${this.typeName(mv.type)} ${mv.power || '-'}/${mv.acc || '-'}  PP ${mine.pp[i]}/${mv.pp}`, this.C.dim]);
      out.push({ s });
    });
    return out;
  },
  stagesText(st) { const n = ['Atk', 'Def', 'Spe', 'SpA', 'SpD', 'Acc', 'Eva']; return st.slice(1).map((v, i) => (v ? `${n[i]}${v > 0 ? '+' : ''}${v}` : '')).filter(Boolean).join(' '); },
  monLines(m) {
    const sp = this.sp(m.species), C = this.C, L = [];
    L.push(this.hpLine((m.nickname || sp.name) + (m.shiny ? ' ★' : '') + (m.gender ? ' ' + m.gender : ''), m.level, m.hp, m.stats[0], this.statusText(m.status)));
    L.push({ s: [[`${sp.name}  ${this.types(sp.types)}  ${Gen3.NATURES[m.nature]}  ${this.D.abilities[m.ability] || ''}`, C.dim], [m.item ? '  @' + (this.D.items[m.item] || '#' + m.item) : '', C.acc]] });
    L.push({ s: [[`Stats ${m.stats.slice(1).join('/')}  IV ${m.ivs.join('/')}  EV ${m.evs.reduce((a, b) => a + b, 0)}`, C.dim]] });
    L.push({ s: m.moves.filter(Boolean).map((id, i) => { const mv = this.mv(id); return [(i ? '  ' : '') + (mv ? mv.name : '#' + id), mv ? this.TC[mv.type] || C.text : C.text]; }) });
    return L;
  },
  savedSave() { // battery save as last written by the game (badges, dex, boxes); re-read every 3 s
    const now = performance.now(); if (this.saveT && now - this.saveT < 3000) return this.save;
    this.saveT = now; this.save = this.readSave(); return this.save;
  },
  readSave() {
    try { const b = Core.save(); if (!b || !b.length) return null; const S = Gen3.parseSave(b, this.D.game); return S.ok ? S : null; } catch (e) { return null; }
  },
  data() {
    const st = this.live.read((a, n) => this.mem(a, n), performance.now());
    const C = this.C, P = { party: { title: 'Party', accent: 0x6ee07a, lines: [] }, battle: { title: 'Battle', accent: 0xff8a5c, lines: [] }, card: { title: 'Moves', accent: 0xff8a5c, lines: [] }, guide: { title: 'Guide', accent: 0xffd84a, lines: [] }, dex: { title: 'Living dex', accent: 0x6aa0ff, lines: [] }, area: { title: 'Area', accent: 0xc79bff, lines: [] } };
    const d = { ok: true, gen3: true, battle: false, overlay_ok: false, overlay: [], target: [-1, -1], panels: P, map: { w: 0 } };
    if (!st.ok) { P.party.lines.push({ s: [['Waiting for your party… (start or continue a game)', C.dim]] }); P.card = P.party; this.guide(P.guide); return d; }
    for (const m of st.party) { P.party.lines.push(...this.monLines(m)); P.party.lines.push({ s: [['', C.dim]] }); }
    if (st.battle) {
      d.battle = true; const b = st.battle;
      const foeSp = this.sp(b.foe.species);
      P.battle.lines.push(this.hpLine(foeSp.name + (b.foeMon.shiny ? ' ★' : ''), b.foe.level, Math.round(b.foe.hp * 100 / Math.max(1, b.foe.maxHP)), 100, this.statusText(b.foe.status1)));
      P.battle.lines[0].s[2][0] = Math.round(b.foe.hp * 100 / Math.max(1, b.foe.maxHP)) + '% HP';
      P.battle.lines.push({ s: [[`Foe: ${this.types(b.foe.types)}  ${this.D.abilities[b.foe.ability] || ''}  ${Gen3.NATURES[b.foeMon.nature]}`, C.dim], [b.foe.item ? '  @' + (this.D.items[b.foe.item] || '') : '', C.acc]] });
      const fs = this.stagesText(b.foe.stages); if (fs) P.battle.lines.push({ s: [['Foe stages: ' + fs, C.warn]] });
      P.battle.lines.push({ s: [['Foe moves: ', C.dim], ...b.foe.moves.filter(Boolean).map((id, i) => { const mv = this.mv(id); return [(i ? ', ' : '') + (mv ? mv.name : '?'), this.moveColor(mv, b.mine.types)]; })] });
      // weaknesses of the foe
      const weak = [], resist = [], immune = [];
      for (let t = 0; t < 18; t++) { if (t === 9) continue; const e = Gen3.effectiveness(this.D, t, b.foe.types); if (e > 1) weak.push(this.typeName(t) + (e >= 4 ? ' x4' : '')); else if (e === 0) immune.push(this.typeName(t)); else if (e < 1) resist.push(this.typeName(t)); }
      P.battle.lines.push({ s: [['Weak: ', C.dim], [weak.join(' ') || '-', C.good]] });
      if (immune.length) P.battle.lines.push({ s: [['Immune: ', C.dim], [immune.join(' '), C.bad]] });
      P.battle.lines.push({ s: [['', C.dim]] });
      const mySp = this.sp(b.mine.species);
      P.battle.lines.push(this.hpLine(b.mine.nickname || mySp.name, b.mine.level, b.mine.hp, b.mine.maxHP, this.statusText(b.mine.status1)));
      const ms = this.stagesText(b.mine.stages); if (ms) P.battle.lines.push({ s: [['Your stages: ' + ms, C.acc]] });
      P.battle.lines.push(...this.moveLines(b.mine, b.foe, false));
      if (b.double) P.battle.lines.push({ s: [['Double battle: damage shown vs the left foe.', C.dim]] });
      P.card.lines = this.moveLines(b.mine, b.foe, true);
      P.card.lines.unshift({ s: [[`vs ${foeSp.name} Lv${b.foe.level}  ${this.types(b.foe.types)}  ${Math.round(b.foe.hp * 100 / Math.max(1, b.foe.maxHP))}%`, C.dim]] });
    } else {
      const lead = st.party.find((m) => m.hp > 0) || st.party[0];
      P.card.lines = [{ s: [[`${lead.nickname} Lv${lead.level}  ${lead.hp}/${lead.stats[0]} HP`, C.text], [`   party ${st.party.filter((m) => m.hp > 0).length}/${st.party.length} able`, C.dim]] }];
    }
    this.guide(P.guide, st.party); this.dex(P.dex, st.party);
    return d;
  },
  guide(G, party) {
    const C = this.C, S = this.savedSave(), gyms = Gen3.GYMS[this.D.game] || [];
    if (!S) { G.lines.push({ s: [['Save in the game once and the guide reads your badges from it.', C.dim]] }); return; }
    const T = Gen3.trainer(S), n = T.badges.filter(Boolean).length;
    G.lines.push({ s: [[`${T.name}  ID ${String(T.tid).padStart(5, '0')}  ₽${T.money}  ${T.hours}h${String(T.minutes).padStart(2, '0')}`, C.text]] });
    G.lines.push({ s: [['Badges (from your last in-game save): ', C.dim], [n + '/8', n === 8 ? C.good : C.head]] });
    gyms.forEach(([who, where, type, lv], i) => G.lines.push({ s: [[T.badges[i] ? '✓ ' : i === T.badges.indexOf(false) ? '▶ ' : '  ', T.badges[i] ? C.good : C.warn], [`${who} · ${where.replace(/ (City|Town|Island)$/, '')} · ${type}`, T.badges[i] ? C.dim : C.text], [T.badges[i] ? '' : ` · ace Lv${lv}`, C.dim]] }));
    const next = gyms[T.badges.indexOf(false)];
    if (next && party && party.length) {
      const t = Gen3.TYPES.indexOf(next[2]);
      // which of his Pokémon hit the next gym's type super-effectively
      const good = party.filter((m) => m.moves.some((id) => { const mv = this.mv(id); return mv && mv.power && Gen3.effectiveness(this.D, mv.type, [t]) > 1; })).map((m) => m.nickname);
      G.lines.push({ s: [['', C.dim]] });
      G.lines.push({ s: [[`Next: ${next[0]} (${next[2]}). `, C.head], [good.length ? 'Super-effective in your party: ' + good.join(', ') : 'No super-effective moves in your party yet.', good.length ? C.good : C.warn]] });
      const top = Math.max(...party.map((m) => m.level));
      if (top < next[3]) G.lines.push({ s: [[`Your best is Lv${top}; the leader's ace is about Lv${next[3]}.`, C.warn]] });
    } else if (n === 8) G.lines.push({ s: [['All 8 badges: on to Victory Road and the Pokémon League.', C.good]] });
  },
  dex(X, party) {
    const C = this.C, S = this.savedSave();
    const have = new Set((party || []).map((m) => m.species));
    if (S) for (let b = 0; b < 14; b++) for (let i = 0; i < 30; i++) { const m = Gen3.boxMon(S, b, i); if (m && !m.bad && !m.isEgg) have.add(m.species); }
    const byDex = new Map(); this.D.species.forEach((sp) => { if (sp.dex > 0 && sp.dex <= 386 && !byDex.has(sp.dex)) byDex.set(sp.dex, sp); });
    const owned = [...byDex.values()].filter((sp) => have.has(sp.id)).length;
    X.lines.push({ s: [[`Party + PC boxes: ${owned}/386`, C.head], [S ? '' : '  (boxes appear after an in-game save)', C.dim]], bar: owned / 386, barc: C.acc });
    const missing = [...byDex.entries()].sort((a, b) => a[0] - b[0]).filter(([, sp]) => !have.has(sp.id)).slice(0, 60).map(([n, sp]) => `#${n} ${sp.name}`);
    if (missing.length) X.lines.push({ s: [['Missing (first 60): ', C.dim], [missing.join(', '), C.text]] });
  },
};
