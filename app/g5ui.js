// Pokémon Black 2 / White 2 (DS) helpers for the phone app: info panels from the game's RAM.
// The party lives in RAM as encrypted PK5 party records (the same format as the save); we find it by
// scanning main RAM for records whose checksum is right, remember where it was and re-check there.
// A wild or trainer Pokémon in battle shows up the same way, as a party record that isn't yours.
'use strict';
const G5UI = {
  D: null, panels: true, partyAt: 0, lastScan: 0, foes: [], foeAt: [],
  C: { text: 0xe8eaf2, dim: 0x9aa1b8, good: 0x6ee07a, bad: 0xff6b6b, warn: 0xffcc66, acc: 0x7fb2ff },
  async start() {
    if (!this.D) { try { this.D = await (await fetch('editor/gen5data.json')).json(); Gen5.setData(this.D); } catch (e) { this.D = null; } }
    this.partyAt = 0; this.lastScan = 0; this.foes = []; this.foeAt = []; this.panels = !!this.D;
  },
  stop() { this.partyAt = 0; },
  ram() { const p = Core.m._k_nds_ram(); return p ? Core.m.HEAPU8.subarray(p, p + (4 << 20)) : null; },
  // decrypted party record at RAM offset o, or null when it isn't one
  rec(ram, o) {
    if (o < 0 || o + 0xDC > ram.length) return null;
    const pid = Gen5.u32(ram, o); if (!pid || ram[o + 4] || ram[o + 5]) return null;
    const d = Gen5.decrypt(ram.subarray(o, o + 0xDC)), sp = Gen5.u16(d, 8);
    if (!sp || sp > 649) return null;
    let s = 0; for (let i = 8; i < 0x88; i += 2) s += Gen5.u16(d, i);
    if ((s & 0xFFFF) !== Gen5.u16(d, 6) || d[0x8C] < 1 || d[0x8C] > 100) return null;
    // a real party record has the stats the game computed: recompute and compare (box records don't)
    const iv = Gen5.u32(d, 0x38), ivs = [0, 1, 2, 3, 4, 5].map((i) => (iv >>> (5 * i)) & 31), evs = Array.from(d.subarray(0x18, 0x1E));
    const st = Gen5.calcStats(sp, d[0x40] >> 3, d[0x8C], ivs, evs, d[0x41]);
    for (let i = 1; i < 6; i++) if (st[i] !== Gen5.u16(d, 0x90 + 2 * i)) return null;
    return d;
  },
  mon(d) {
    const g = (o) => Gen5.u16(d, o), nick = []; for (let i = 0; i < 11; i++) { const c = g(0x48 + 2 * i); if (c === 0xFFFF) break; nick.push(c); }
    const sp = g(8), pid = Gen5.u32(d, 0), f = this.form(sp, d[0x40] >> 3);
    return { pid, species: sp, level: d[0x8C], hp: g(0x8E), stats: [0, 1, 2, 3, 4, 5].map((i) => g(0x90 + 2 * i)), status: d[0x88],
      moves: [0, 1, 2, 3].map((i) => g(0x28 + 2 * i)), pp: [0, 1, 2, 3].map((i) => d[0x30 + i]), item: g(0x0A), ability: d[0x15], nature: d[0x41],
      nickname: Gen5.s5(nick), types: f ? f.types : [1, 1], egg: !!((Gen5.u32(d, 0x38) >>> 30) & 1) };
  },
  form(sp, f) { const s = this.D.species[sp]; return s ? (s.forms[f] || s.forms[0]) : null; },
  // party: 6 slots 0xDC apart, count at -4
  readParty(ram) {
    const ok = (at) => { const n = Gen5.u32(ram, at - 4); if (n < 1 || n > 6) return null; const out = []; for (let i = 0; i < n; i++) { const d = this.rec(ram, at + i * 0xDC); if (!d) return null; out.push(this.mon(d)); } return out; };
    if (this.partyAt) { const p = ok(this.partyAt); if (p) return p; this.partyAt = 0; }
    const now = performance.now(); if (now - this.lastScan < 1500) return null; this.lastScan = now;
    for (let o = 8; o + 0xDC <= ram.length; o += 4) {
      if (!ram[o] && !ram[o + 1] && !ram[o + 2] && !ram[o + 3]) continue;
      if (ram[o + 4] || ram[o + 5]) continue;
      const n = Gen5.u32(ram, o - 4); if (n < 1 || n > 6) continue;
      const p = ok(o); if (p) { this.partyAt = o; return p; }
    }
    return null;
  },
  // other party records in RAM (the Pokémon you are fighting); a full scan at most every 2 s
  readFoes(ram, mine) {
    const now = performance.now(), pids = new Set(mine.map((m) => m.pid));
    if (now - (this.lastFoe || 0) > 2000) {
      this.lastFoe = now; this.foeAt = [];
      for (let o = 0; o + 0xDC <= ram.length; o += 4) {
        if (o >= this.partyAt - 4 && o < this.partyAt + 6 * 0xDC) continue;
        if (ram[o + 4] || ram[o + 5] || (!ram[o] && !ram[o + 1])) continue;
        const d = this.rec(ram, o); if (!d) continue;
        if (pids.has(Gen5.u32(d, 0))) continue;
        const st = Gen5.u16(d, 0x90); if (!st || Gen5.u16(d, 0x8E) > st) continue;
        this.foeAt.push(o); if (this.foeAt.length > 12) break;
      }
    }
    const out = [];
    for (const o of this.foeAt) { const d = this.rec(ram, o); if (d && !pids.has(Gen5.u32(d, 0))) out.push(this.mon(d)); }
    return out;
  },
  eff(atk, types) { let e = 1; const ts = types[0] === types[1] ? [types[0]] : types; for (const t of ts) e *= (this.D.chart[atk - 1] || [])[t - 1] / 2; return isNaN(e) ? 1 : e; },
  tname(t) { return this.D.types[t] || '?'; },
  status(s) { if (!s) return ''; if (s & 7) return 'SLP'; if (s & 8) return 'PSN'; if (s & 16) return 'BRN'; if (s & 32) return 'FRZ'; if (s & 64) return 'PAR'; if (s & 128) return 'TOX'; return ''; },
  hpLine(name, lv, hp, max, st) {
    const C = this.C, f = max ? hp / max : 0;
    return { s: [[name + ' ', C.text], ['Lv' + lv + ' ', C.dim], [hp + '/' + max, f > 0.5 ? C.good : f > 0.2 ? C.warn : C.bad], [st ? '  ' + st : '', C.bad]], bar: f, barc: f > 0.5 ? C.good : f > 0.2 ? C.warn : C.bad };
  },
  moveLines(m, foe) {
    const C = this.C;
    return m.moves.filter(Boolean).map((id, i) => {
      const mv = this.D.moves[id] || { name: '?', type: 1, power: 0, cls: 0 };
      let note = mv.power ? ' ' + mv.power : '', col = C.text;
      if (foe && mv.cls !== 0 && mv.power) {
        const e = this.eff(mv.type, foe.types); const stab = m.types.includes(mv.type) ? 1.5 : 1;
        note += ' x' + e + (stab > 1 ? ' STAB' : ''); col = e > 1 ? C.good : e === 0 ? C.bad : e < 1 ? C.warn : C.text;
      }
      return { s: [[mv.name, col], [' ' + this.tname(mv.type) + note + '  PP ' + m.pp[i], C.dim]] };
    });
  },
  data() {
    const C = this.C, P = { party: { title: 'Party', accent: 0x6ee07a, lines: [] }, battle: { title: 'Battle', accent: 0xff8a5c, lines: [] }, card: { title: 'Moves', accent: 0xff8a5c, lines: [] },
      guide: { title: 'Guide', accent: 0xffd84a, lines: [] }, dex: { title: 'Pokédex', accent: 0x6aa0ff, lines: [] }, area: { title: 'Area', accent: 0xc79bff, lines: [] } };
    const d = { ok: true, gen3: true, battle: false, overlay_ok: false, overlay: [], target: [-1, -1], panels: P, map: { w: 0 } };
    const ram = this.ram(); const party = ram && this.readParty(ram);
    if (!party) { P.party.lines.push({ s: [['Waiting for your party… (continue your game)', C.dim]] }); P.card = P.party; P.guide.lines.push({ s: [['The White 2 guide map is coming in a later update.', C.dim]] }); return d; }
    for (const m of party) {
      if (m.egg) { P.party.lines.push({ s: [['Egg', C.dim]] }); continue; }
      const s = this.D.species[m.species];
      P.party.lines.push(this.hpLine(m.nickname || (s ? s.name : '?'), m.level, m.hp, m.stats[0], this.status(m.status)));
      P.party.lines.push({ s: [[m.types.filter((t, i) => i === 0 || t !== m.types[0]).map((t) => this.tname(t)).join('/') + '  ' + (this.D.abilities[m.ability] || '') + (m.item ? '  @' + (this.D.items[m.item] || '') : ''), C.dim]] });
      P.party.lines.push(...this.moveLines(m, null)); P.party.lines.push({ s: [['', C.dim]] });
    }
    const foes = this.readFoes(ram, party);
    const lead = party.find((m) => m.hp > 0 && !m.egg) || party[0];
    if (foes.length) {
      P.battle.lines.push({ s: [['Opponents the game has in memory (the last or current battle):', C.dim]] });
      for (const f of foes.slice(0, 6)) {
        const s = this.D.species[f.species];
        P.battle.lines.push(this.hpLine((s ? s.name : '?'), f.level, f.hp, f.stats[0], this.status(f.status)));
        const weak = [], immune = [];
        for (let t = 1; t <= 17; t++) { const e = this.eff(t, f.types); if (e > 1) weak.push(this.tname(t) + (e >= 4 ? ' x4' : '')); else if (e === 0) immune.push(this.tname(t)); }
        P.battle.lines.push({ s: [[f.types.filter((t, i) => i === 0 || t !== f.types[0]).map((t) => this.tname(t)).join('/') + '  ' + (this.D.abilities[f.ability] || ''), C.dim]] });
        P.battle.lines.push({ s: [['Weak: ', C.dim], [weak.join(' ') || '-', C.good], [immune.length ? '  Immune: ' + immune.join(' ') : '', C.bad]] });
        P.battle.lines.push({ s: [['', C.dim]] });
      }
      P.battle.lines.push(this.hpLine(lead.nickname, lead.level, lead.hp, lead.stats[0], this.status(lead.status)));
      P.battle.lines.push(...this.moveLines(lead, foes[0]));
      const f0 = foes[0], s0 = this.D.species[f0.species];
      P.card.lines = [{ s: [[`${lead.nickname} Lv${lead.level}  ${lead.hp}/${lead.stats[0]} HP`, C.text], [`   vs ${s0 ? s0.name : '?'} Lv${f0.level}?`, C.dim]] }];
    } else {
      P.card.lines = [{ s: [[`${lead.nickname} Lv${lead.level}  ${lead.hp}/${lead.stats[0]} HP`, C.text], [`   party ${party.filter((m) => m.hp > 0).length}/${party.length} able`, C.dim]] }];
    }
    P.guide.lines.push({ s: [['The White 2 guide map is coming in a later update.', C.dim]] });
    P.area.lines.push({ s: [['Wild Pokémon for this area are coming in a later update.', C.dim]] });
    P.dex.lines.push({ s: [['Open the editor (menu > Pokémon editor > Pokédex) for seen / caught.', C.dim]] });
    return d;
  },
};
window.G5UI = G5UI;
