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
    this.rom = new Uint8Array(rom); this.where = null; this.md = null; this.tgt = 0; this.tgtKey = ''; this.lastWhere = 0;
    try { Gen3.readMaps(this.rom, D); } catch (e) { console.log('Gen 3 maps:', e); }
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
    this.mapPanels(d, st);
    return d;
  },
  // current map: wild encounters (Area tab) and the guide map with a walking path to a chosen target
  locate(partyLen) {
    const now = performance.now(), mem = (a, n) => this.mem(a, n);
    if (!this.D.maps) return null;
    if (!this.where && now - this.lastWhere > 2000) { this.lastWhere = now; this.where = Gen3.findSB1(mem, this.D, partyLen); }
    if (!this.where) return null;
    const pos = Gen3.position(mem, this.D, this.where);
    if (!pos || !this.D.maps.groups[pos.group] || pos.num >= this.D.maps.groups[pos.group].length) { this.where = null; return null; }
    if (!this.md || this.md.g !== pos.group || this.md.n !== pos.num) { this.md = Gen3.mapData(this.rom, this.D, pos.group, pos.num); this.tgt = 0; this.mapImg = null; }
    return pos;
  },
  // true only while the overworld runs: map header loaded, map grid set up and the player's object active
  // (pret symbols gMapHeader, gBackupMapLayout, gObjectEvents, gPlayerAvatar; US releases)
  FIELD: { E: [0x02037318, 0x03005DC0, 0x02037350, 0x02037590], FRLG: [0x02036DFC, 0x03005040, 0x02036E38, 0x02037078], RS: [0x0202E828, 0x03004870, 0x030048A0, 0x0202E858] },
  inField() {
    const F = this.FIELD[this.D.game]; if (!F) return true;
    const r32 = (a) => Gen3.u32(this.mem(a, 4), 0);
    const lay = r32(F[0]); if (lay < 0x08000000 || lay >= 0x0A000000) return false;
    const w = r32(F[1]), h = r32(F[1] + 4); if (w <= 15 || h <= 14 || w > 400 || h > 400) return false;
    const id = this.mem(F[3] + 5, 1)[0]; if (id >= 16) return false;
    return (this.mem(F[2] + id * 0x24, 1)[0] & 1) === 1;
  },
  targets(pos) {
    const md = this.md, out = [];
    md.warps.forEach((w, i) => out.push({ x: w.x, y: w.y, label: 'Door/stairs ' + (i + 1) + this.destName(w.group, w.num) }));
    for (const c of md.connections) {
      const dest = this.destName(c.group, c.num);
      const edge = (x, y) => out.push({ x, y, label: c.dir[0].toUpperCase() + c.dir.slice(1) + ' exit' + dest, edge: true });
      // nearest walkable tile on that edge
      const cand = [];
      if (c.dir === 'north' || c.dir === 'south') { const y = c.dir === 'north' ? 0 : md.h - 1; for (let x = 0; x < md.w; x++) if (!(md.blocks[y * md.w + x] & 0xC00)) cand.push([x, y]); }
      if (c.dir === 'west' || c.dir === 'east') { const x = c.dir === 'west' ? 0 : md.w - 1; for (let y = 0; y < md.h; y++) if (!(md.blocks[y * md.w + x] & 0xC00)) cand.push([x, y]); }
      if (cand.length) { cand.sort((a, b) => Math.abs(a[0] - pos.x) + Math.abs(a[1] - pos.y) - Math.abs(b[0] - pos.x) - Math.abs(b[1] - pos.y)); edge(cand[0][0], cand[0][1]); }
    }
    return out;
  },
  destName(g, n) { const m = this.D.maps.groups[g] && this.D.maps.groups[g][n] !== undefined ? Gen3.mapData(this.rom, this.D, g, n) : null; return m && m.name && m.name !== this.md.name ? ' → ' + m.name : ''; },
  cycleTarget(dir) { if (!this.md) return; const n = this.tlist ? this.tlist.length : 0; if (!n) return; this.tgt = dir === 0 ? 0 : (this.tgt + dir + n) % n; },
  mapPanels(d, st) {
    const C = this.C, A = d.panels.area, G = d.panels.guide;
    const pos = this.locate(st.party.length);
    if (!pos || !this.md) { A.lines.push({ s: [['Walk a step in the game and the area shows here.', C.dim]] }); return; }
    const md = this.md; d.map = { w: md.w, h: md.h, px: pos.x, py: pos.y };
    A.title = 'Area: ' + (md.name || `map ${md.g}.${md.n}`);
    const have = this.have || new Set(st.party.map((m) => m.species));
    if (!md.wild) A.lines.push({ s: [['No wild Pokémon here.', C.dim]] });
    else for (const [kind, label] of [['land', 'Grass / cave'], ['water', 'Surfing'], ['rock', 'Rock Smash'], ['fish', 'Fishing']]) {
      const e = md.wild[kind]; if (!e) continue;
      A.lines.push({ s: [[label, C.head], [kind === 'fish' ? '' : `  (encounter rate ${e.rate})`, C.dim]] });
      const groups = kind === 'fish' ? [['Old Rod', 0, 2], ['Good Rod', 2, 5], ['Super Rod', 5, 10]] : [['', 0, e.mons.length]];
      for (const [rod, a, b] of groups) {
        const agg = new Map();
        for (const m of e.mons.slice(a, b)) { const x = agg.get(m.species) || { pct: 0, min: 99, max: 0 }; x.pct += m.pct; x.min = Math.min(x.min, m.min); x.max = Math.max(x.max, m.max); agg.set(m.species, x); }
        if (rod) A.lines.push({ s: [[' ' + rod, C.acc]] });
        [...agg.entries()].sort((p, q) => q[1].pct - p[1].pct).forEach(([sp, x]) => {
          const S = this.sp(sp);
          A.lines.push({ s: [[have.has(sp) ? ' ✓ ' : '   ', C.good], [S.name.padEnd(11), this.TC[S.types[0]] || C.text], [` ${String(x.pct).padStart(3)}%  Lv${x.min === x.max ? x.min : x.min + '-' + x.max}  `, C.text], [this.types(S.types), C.dim]] });
        });
      }
    }
    A.lines.push({ s: [['✓ = in your party or PC boxes', C.dim]] });
    // guide map + path
    const tl = this.targets(pos); this.tlist = tl;
    if (tl.length) {
      if (this.tgt >= tl.length) this.tgt = 0;
      const t = tl[this.tgt], p = Gen3.path(md, pos.x, pos.y, t.x, t.y);
      this.curPath = p || []; this.curTarget = t;
      G.lines.unshift({ s: [['Map: ', C.dim], [md.name || '?', C.head], ['  Target: ', C.dim], [t.label, C.warn], [p ? `  (${p.length} steps)` : '  (no walking path: needs Surf, Cut, Strength or a ledge)', p ? C.dim : C.bad]] });
      d.overlay_ok = !d.battle && Assist.guide && this.inField();
      d.overlay = this.curPath.map(([x, y]) => [112 + (x - pos.x) * 16 + 8, 72 + (y - pos.y) * 16 + 8]);
      d.target = [112 + (t.x - pos.x) * 16 + 8, 72 + (t.y - pos.y) * 16 + 8];
    }
  },
  drawMap(cv) {
    const md = this.md; if (!cv || !md || !Assist.data || !Assist.data.map.w) return;
    const { px, py } = Assist.data.map;
    if (!this.mapImg) {
      const c = document.createElement('canvas'); c.width = md.w; c.height = md.h; const x = c.getContext('2d'), img = x.createImageData(md.w, md.h);
      for (let i = 0; i < md.w * md.h; i++) {
        const b = md.blocks[i], be = md.behavior(b & 0x3FF);
        let col = (b & 0xC00) ? [40, 44, 56] : [196, 188, 160];
        if (be === 2 || be === 3) col = [72, 168, 88]; else if (be >= 0x10 && be <= 0x17 && be !== 0x16) col = [72, 120, 216]; else if (be >= 0x38 && be <= 0x3F) col = [160, 120, 72];
        img.data.set([...col, 255], i * 4);
      }
      x.putImageData(img, 0, 0); this.mapImg = c;
    }
    const W = cv.clientWidth || 320, cell = Math.max(6, Math.min(16, Math.floor(W * 2 / Math.max(md.w, 1))));
    const H = Math.min(Math.round(W * 0.9), md.h * cell / 2 + 4);
    cv.width = W * 2; cv.height = H * 2; const x = cv.getContext('2d'); x.imageSmoothingEnabled = false;
    const sw = md.w * cell, sh = md.h * cell;
    let ox = cv.width / 2 - (px * cell + cell / 2), oy = cv.height / 2 - (py * cell + cell / 2);
    ox = sw <= cv.width ? (cv.width - sw) / 2 : Math.min(0, Math.max(cv.width - sw, ox)); oy = sh <= cv.height ? (cv.height - sh) / 2 : Math.min(0, Math.max(cv.height - sh, oy));
    x.fillStyle = '#0d0f15'; x.fillRect(0, 0, cv.width, cv.height); x.drawImage(this.mapImg, ox, oy, sw, sh);
    x.fillStyle = '#ffd84a'; for (const [a, b] of this.curPath || []) x.fillRect(ox + a * cell + cell / 4, oy + b * cell + cell / 4, cell / 2, cell / 2);
    for (const p of md.people) { x.fillStyle = p.trainer ? '#ff8a5c' : '#e6e8ef'; x.beginPath(); x.arc(ox + p.x * cell + cell / 2, oy + p.y * cell + cell / 2, cell / 3, 0, 7); x.fill(); }
    (this.tlist || []).forEach((t, i) => { x.fillStyle = i === this.tgt ? 'rgba(255,90,200,0.9)' : 'rgba(255,90,200,0.45)'; x.fillRect(ox + t.x * cell, oy + t.y * cell, cell, cell); });
    x.fillStyle = '#ff3050'; x.fillRect(ox + px * cell + 1, oy + py * cell + 1, cell - 2, cell - 2);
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
    this.have = have;
    const owned = [...byDex.values()].filter((sp) => have.has(sp.id)).length;
    X.lines.push({ s: [[`Party + PC boxes: ${owned}/386`, C.head], [S ? '' : '  (boxes appear after an in-game save)', C.dim]], bar: owned / 386, barc: C.acc });
    const missing = [...byDex.entries()].sort((a, b) => a[0] - b[0]).filter(([, sp]) => !have.has(sp.id)).slice(0, 60).map(([n, sp]) => `#${n} ${sp.name}`);
    if (missing.length) X.lines.push({ s: [['Missing (first 60): ', C.dim], [missing.join(', '), C.text]] });
  },
};

// Gen 3 quick cheats: written straight into the running game's RAM a few times a second. They find the
// save blocks by pointer (Emerald and FR/LG move them around), so they keep working after every door.
// Nothing is changed in the ROM or the battery save; the game saves the result only if you save in-game.
const G3C = {
  on: new Set(), t: 0,
  SB2: { E: { ptr: 0x03005D90 }, FRLG: { ptr: 0x0300500C }, RS: { fixed: 0x02024EA4 } },
  VARS: { E: 0x139C, FRLG: 0x1000, RS: 0x1340 }, // SaveBlock1 event variables (VAR_0x4000 is index 0)
  REPEL: { E: 0x21, FRLG: 0x20, RS: 0x21 },     // VAR_REPEL_STEP_COUNT
  ITEM: { RARE_CANDY: 68, PP_UP: 69, MASTER_BALL: 1, MAX_REVIVE: 25, MAX_ELIXIR: 37, NUGGET: 110 },
  list() {
    return [
      ['Money', 'Max money (999,999)', 'money'],
      ['Money', 'Max Game Corner coins (9,999)', 'coins'],
      ['Story', 'All 8 badges', 'badges'],
      ['Walking', 'Infinite Repel (weaker wild Pokémon stay away)', 'repel'],
      ['Party', 'Party always healed (outside battle)', 'heal'],
      ['Battle', 'Your Pokémon never faints (HP refilled)', 'godmode'],
      ['Battle', 'Infinite PP in battle', 'pp'],
      ['Battle', 'Enemy has 1 HP', 'foe1hp'],
      ['Items', '99 Rare Candy in the bag', 'item:RARE_CANDY:0'],
      ['Items', '99 PP Up in the bag', 'item:PP_UP:0'],
      ['Items', '99 Max Revive in the bag', 'item:MAX_REVIVE:0'],
      ['Items', '99 Max Elixir in the bag', 'item:MAX_ELIXIR:0'],
      ['Items', '99 Nugget in the bag', 'item:NUGGET:0'],
      ['Items', '99 Master Balls in the bag', 'item:MASTER_BALL:2'],
    ].map(([cat, name, smart]) => ({ cat, name, codes: [], smart }));
  },
  set(keys) { this.on = new Set(keys); this.nameKey = undefined; },
  mem(a, n) { return G3.mem(a, n); },
  r16(a) { return Gen3.u16(this.mem(a, 2), 0); },
  r32(a) { return Gen3.u32(this.mem(a, 4), 0); },
  w(a, w, v) { Core.m._k_poke(a, w, v | 0); },
  base(L) { const a = L.ptr ? this.r32(L.ptr) : L.fixed; return a >= 0x02000000 && a < 0x0203F000 ? a : 0; },
  tick() {
    if (!this.on.size || !G3.D || ++this.t % 6) return;
    const D = G3.D, L = Gen3.LAYOUT[D.game]; if (!L) return;
    const st = G3.live.read((a, n) => this.mem(a, n), performance.now());
    if (!st.ok) return;
    if (!G3.where) G3.where = Gen3.findSB1((a, n) => this.mem(a, n), D, st.party.length);
    const sb1 = G3.where ? (G3.where.ptr ? this.r32(G3.where.ptr) : G3.where.fixed) : 0;
    let sb2 = this.base(this.SB2[D.game] || this.SB2.E);
    if (sb2) { // check it: SaveBlock2 starts with the trainer's name and ID, the same as in the battery save
      if (this.nameKey === undefined) { const S = G3.readSave(); this.nameKey = S ? Array.from(S.sb2.subarray(0, 14)).join(',') : null; }
      if (this.nameKey && Array.from(this.mem(sb2, 14)).join(',') !== this.nameKey) sb2 = 0;
    }
    const key = sb2 && L.key >= 0 ? this.r32(sb2 + L.key) : 0;
    const inBattle = !!st.battle;
    for (const k of this.on) {
      if (k === 'money' && sb1 && (sb2 || L.key < 0)) this.w(sb1 + L.money, 4, (999999 ^ key) >>> 0);
      else if (k === 'coins' && sb1 && (sb2 || L.key < 0)) this.w(sb1 + L.coins, 2, (9999 ^ key) & 0xFFFF);
      else if (k === 'badges' && sb1) { const f = L.badge1; for (let i = 0; i < 8; i++) { const a = sb1 + L.flags + ((f + i) >> 3); this.w(a, 1, this.mem(a, 1)[0] | (1 << ((f + i) & 7))); } }
      else if (k === 'repel' && sb1 && !inBattle) { const a = sb1 + this.VARS[D.game] + this.REPEL[D.game] * 2; if (this.r16(a) < 50) this.w(a, 2, 250); }
      else if (k === 'heal' && !inBattle && G3.live.partyAt) {
        for (let i = 0; i < st.party.length; i++) { const o = G3.live.partyAt + i * 100; const max = this.r16(o + 88); if (max && this.r16(o + 86) !== max) this.w(o + 86, 2, max); if (this.r32(o + 80)) this.w(o + 80, 4, 0); }
      } else if (inBattle && G3.live.bmAt) {
        const me = G3.live.bmAt, foe = me + 0x58;
        if (k === 'godmode') { const max = this.r16(me + 0x2C); if (max && this.r16(me + 0x28) < max) this.w(me + 0x28, 2, max); }
        else if (k === 'foe1hp') { if (this.r16(foe + 0x28) > 1) this.w(foe + 0x28, 2, 1); }
        else if (k === 'pp') for (let j = 0; j < 4; j++) { const mv = D.moves[this.r16(me + 0x0C + j * 2)]; if (mv && mv.pp && this.mem(me + 0x24 + j, 1)[0] < mv.pp) this.w(me + 0x24 + j, 1, mv.pp); }
      }
      if (k.startsWith('item:') && sb1) {
        const [, name, pk] = k.split(':'), id = this.ITEM[name], P = L.pockets[+pk]; if (!P) continue;
        const ik = L.key >= 0 && sb2 ? key & 0xFFFF : 0;
        let slot = -1, empty = -1;
        for (let i = 0; i < P[2]; i++) { const a = sb1 + P[1] + i * 4, it = this.r16(a); if (it === id) { slot = i; break; } if (!it && empty < 0) empty = i; }
        if (slot < 0) slot = empty; if (slot < 0) continue;
        const a = sb1 + P[1] + slot * 4;
        if (this.r16(a) !== id) this.w(a, 2, id);
        if (((this.r16(a + 2) ^ ik) & 0xFFFF) !== 99) this.w(a + 2, 2, (99 ^ ik) & 0xFFFF);
      }
    }
  },
};
window.G3C = G3C;
