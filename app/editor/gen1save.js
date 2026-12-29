// Gen 1 save model (port of tools/gen1edit/gen1save.py): parse a 32 KB save image to an object
// and write it back with checksums. Species/move data (D) comes from the player's own ROM.
'use strict';
const Gen1Save = (() => {
  const OFF = GEN1_LAYOUT.offsets, CHARMAP = GEN1_LAYOUT.charmap;
  const ENC = {};
  for (const code of Object.keys(CHARMAP).map(Number).sort((a, b) => a - b)) {
    const s = CHARMAP[code]; if (s.length === 1 && code >= 0x7F && !(s in ENC)) ENC[s] = code;
  }
  const GROWTH = [[1, 1, 0, 0, 0], [3, 4, 10, 0, 30], [3, 4, 20, 0, 70], [6, 5, -15, 100, 140], [4, 5, 0, 0, 0], [5, 4, 0, 0, 0]];
  const NAME = 11, BOX_MON = 33, PARTY_MON = 44, K5 = ['hp', 'atk', 'def', 'spd', 'spc'];
  const decode = (b) => { let o = ''; for (const c of b) { if (c === 0x50) break; const s = CHARMAP[c] || '?'; o += s.length === 1 ? s : '?'; } return o; };
  const encode = (s, n = NAME) => {
    const out = []; for (const ch of [...String(s)].slice(0, n - 1)) out.push(ENC[ch] ?? ENC[ch.toUpperCase()] ?? 0x7F);
    out.push(0x50); while (out.length < n) out.push(0x50); return out;
  };
  const bcdRead = (b) => b.reduce((v, x) => v * 100 + (x >> 4) * 10 + (x & 15), 0);
  const bcdWrite = (v, n) => { v = Math.max(0, Math.min(v, 10 ** (2 * n) - 1)); const o = new Array(n); for (let i = n - 1; i >= 0; i--) { const d = v % 100; v = Math.floor(v / 100); o[i] = (Math.floor(d / 10) << 4) | (d % 10); } return o; };
  const expFor = (g, n) => { const [a, b, c, d, e] = GROWTH[g]; return Math.max(0, Math.floor(a * n ** 3 / b) + c * n * n + d * n - e); };
  function calcStats(D, sp, lv, dv, se, baseOverride) {
    const base = baseOverride || D.species[sp].stats;
    const hpdv = ((dv.atk & 1) << 3) | ((dv.def & 1) << 2) | ((dv.spd & 1) << 1) | (dv.spc & 1);
    const dvs = [hpdv, dv.atk, dv.def, dv.spd, dv.spc];
    return K5.map((k, i) => Math.min(999, Math.floor(((base[i] + dvs[i]) * 2 + Math.floor(Math.min(255, Math.ceil(Math.sqrt(se[k]))) / 4)) * lv / 100) + (i === 0 ? lv + 10 : 5)));
  }
  // Legendary pack (LEGEND_PACK from gen1layout.js): a legend = look-alike species + its tag in the catch-rate byte.
  const Pack = { D: null, list: [], byKey: {}, byId: {} };
  const norm = (x) => String(x).toUpperCase().replace(/[^A-Z0-9]/g, '');
  function initPack(D) {
    if (Pack.D === D || typeof LEGEND_PACK === 'undefined' || !D || !D.species) return Pack;
    Pack.D = D; Pack.list = []; Pack.byKey = {}; Pack.byId = {};
    if (Object.values(D.species).some((s) => s.dex > 151)) return Pack; // Merlin Blue: the legendaries are real species there
    const spByName = {}, mvByName = {};
    Object.keys(D.species).map(Number).sort((a, b) => a - b).forEach((id) => { const k = norm(D.species[id].name); if (!(k in spByName)) spByName[k] = id; });
    Object.keys(D.moves).forEach((id) => { mvByName[norm(D.moves[id].name)] = +id; });
    for (const L0 of LEGEND_PACK.legends) {
      const sp = spByName[norm(L0.looks_like)]; if (!sp) continue;
      const L = Object.assign({}, L0, { sp, moveIds: L0.moves.map((x) => mvByName[norm(x.move)] || 0).filter((x) => x) });
      Pack.list.push(L); Pack.byKey[sp + ':' + L.tag] = L; Pack.byId[L.id] = L;
    }
    return Pack;
  }
  const legendOf = (m) => (m && m.catch !== undefined) ? Pack.byKey[(+m.species) + ':' + (+m.catch)] || null : null;
  // Hand-set final stats. Merlin Blue keeps them for good: a tag in the catch-rate byte says that the five stat exp
  // words ARE the stats. Other games only take them until they work the stats out again (level-up, PC box, next Apply).
  const cl999 = (v) => Math.max(1, Math.min(999, Math.round(+v) || 1));
  const setStats = (D, m) => (D && D.stat_tag && +m.catch === D.stat_tag) ? K5.map((k) => cl999(m.statexp[k])) : (m.once ? m.once.map(cl999) : null);
  const maxPP = (D, mv, ups) => (!mv || !D.moves[mv]) ? 0 : Math.min(61, D.moves[mv].pp + Math.floor(D.moves[mv].pp / 5) * ups);

  class Save {
    constructor(bytes, D) {
      const b = new Uint8Array(0x8000).fill(0xFF); b.set(bytes.subarray(0, 0x8000)); this.b = b; this.D = D; initPack(D);
    }
    checksumOk() { let s = 0; for (let i = OFF.game_data; i < OFF.game_data_end; i++) s += this.b[i]; return ((~s) & 0xFF) === this.b[OFF.checksum]; }
    fixChecksums() {
      const b = this.b; const sum = (a, z) => { let s = 0; for (let i = a; i < z; i++) s += b[i]; return (~s) & 0xFF; };
      b[OFF.checksum] = sum(OFF.game_data, OFF.game_data_end);
      [['bank2_all', 'bank2_each'], ['bank3_all', 'bank3_each']].forEach(([all, each], bank) => {
        b[OFF[all]] = sum(OFF.boxes[bank * 6], OFF[all]);
        for (let i = 0; i < 6; i++) { const o = OFF.boxes[bank * 6 + i]; b[OFF[each] + i] = sum(o, o + OFF.box_size); }
      });
    }
    readMon(o, party) {
      const b = this.b, w = (i) => (b[o + i] << 8) | b[o + i + 1];
      const m = { species: b[o], hp: w(1), box_level: b[o + 3], status: b[o + 4], types: [b[o + 5], b[o + 6]], catch: b[o + 7],
        moves: [...b.subarray(o + 8, o + 12)], ot_id: w(12), exp: (b[o + 14] << 16) | (b[o + 15] << 8) | b[o + 16],
        statexp: Object.fromEntries(K5.map((k, i) => [k, w(17 + 2 * i)])),
        dvs: { atk: b[o + 27] >> 4, def: b[o + 27] & 15, spd: b[o + 28] >> 4, spc: b[o + 28] & 15 },
        pp: [...b.subarray(o + 29, o + 33)].map((x) => x & 0x3F), ppups: [...b.subarray(o + 29, o + 33)].map((x) => x >> 6) };
      m.level = party ? b[o + 33] : b[o + 3];
      if (party) m.stats = [w(34), w(36), w(38), w(40), w(42)];
      const L = legendOf(m); if (L) m.legend = L.id;
      return m;
    }
    writeMon(o, m, party, fullHeal) {
      const b = this.b, D = this.D, sp = +m.species, info = D.species[sp], L = legendOf(m);
      const level = Math.max(1, Math.min(100, +m.level));
      const dvs = Object.fromEntries(['atk', 'def', 'spd', 'spc'].map((k) => [k, Math.max(0, Math.min(15, +m.dvs[k]))]));
      const se = Object.fromEntries(K5.map((k) => [k, Math.max(0, Math.min(65535, +m.statexp[k]))]));
      let exp = +(m.exp || 0);
      if (info) { const lo = expFor(info.growth, level), hi = level < 100 ? expFor(info.growth, level + 1) - 1 : lo; if (exp < lo || exp > hi) exp = lo; }
      exp = Math.max(0, Math.min(0xFFFFFF, exp));
      const stats = setStats(D, m) || (info ? calcStats(D, sp, level, dvs, se, L ? L.gen1_base : null) : (m.stats || [1, 1, 1, 1, 1]));
      let hp = m.hp === undefined ? stats[0] : +m.hp; if (fullHeal || hp > stats[0]) hp = stats[0];
      const moves = [...m.moves, 0, 0, 0, 0].slice(0, 4).map((x) => (+x) & 0xFF);
      const ppups = [...(m.ppups || []), 0, 0, 0, 0].slice(0, 4).map((x) => Math.max(0, Math.min(3, +x)));
      const pp = [...(m.pp || []), 0, 0, 0, 0].slice(0, 4).map(Number);
      for (let i = 0; i < 4; i++) { const mx = maxPP(D, moves[i], ppups[i]); if (fullHeal || pp[i] > mx) pp[i] = mx; if (!moves[i]) { pp[i] = 0; ppups[i] = 0; } }
      const types = L ? L.gen1_type_ids : info ? info.types : (m.types || [0, 0]);
      const put16 = (i, v) => { b[o + i] = (v >> 8) & 0xFF; b[o + i + 1] = v & 0xFF; };
      b[o] = sp; put16(1, hp); b[o + 3] = level; b[o + 4] = fullHeal ? 0 : (+m.status || 0) & 0xFF;
      b[o + 5] = types[0]; b[o + 6] = types[1]; b[o + 7] = (m.catch !== undefined ? +m.catch : (info ? info.catch : 0)) & 0xFF;
      b.set(moves, o + 8); put16(12, (+m.ot_id || 0) & 0xFFFF);
      b[o + 14] = exp >> 16; b[o + 15] = (exp >> 8) & 0xFF; b[o + 16] = exp & 0xFF;
      K5.forEach((k, i) => put16(17 + 2 * i, se[k]));
      b[o + 27] = (dvs.atk << 4) | dvs.def; b[o + 28] = (dvs.spd << 4) | dvs.spc;
      for (let i = 0; i < 4; i++) b[o + 29 + i] = (ppups[i] << 6) | (pp[i] & 0x3F);
      if (party) { b[o + 33] = level; stats.forEach((v, i) => put16(34 + 2 * i, v)); }
    }
    rel(party, k) { return OFF[(party ? 'rel_wParty' : 'rel_wBox') + k]; }
    readList(base, party) {
      const cap = party ? 6 : 20, n = this.b[base]; if (n > cap) return [];
      const size = party ? PARTY_MON : BOX_MON, out = [];
      for (let i = 0; i < n; i++) {
        const m = this.readMon(base + this.rel(party, 'Mons') + i * size, party);
        m.ot = decode(this.b.subarray(base + this.rel(party, 'MonOT') + i * NAME).subarray(0, NAME));
        m.nick = decode(this.b.subarray(base + this.rel(party, 'MonNicks') + i * NAME).subarray(0, NAME));
        out.push(m);
      }
      return out;
    }
    writeList(base, mons, party, fullHeal) {
      const cap = party ? 6 : 20, size = party ? PARTY_MON : BOX_MON, b = this.b; mons = mons.slice(0, cap);
      b[base] = mons.length;
      for (let i = 0; i < cap + 1; i++) b[base + 1 + i] = i < mons.length ? +mons[i].species : 0xFF;
      mons.forEach((m, i) => {
        this.writeMon(base + this.rel(party, 'Mons') + i * size, m, party, fullHeal);
        b.set(encode(m.ot || 'RED'), base + this.rel(party, 'MonOT') + i * NAME);
        b.set(encode(m.nick || (this.D.species[+m.species] || {}).name || '?'), base + this.rel(party, 'MonNicks') + i * NAME);
      });
    }
    readItems(o, cap) { const n = this.b[o]; if (n > cap) return []; const out = []; for (let i = 0; i < n; i++) out.push([this.b[o + 1 + 2 * i], this.b[o + 2 + 2 * i]]); return out; }
    writeItems(o, items, cap) {
      items = items.filter(([a]) => +a).map(([a, q]) => [(+a) & 0xFF, Math.max(1, Math.min(99, +q))]).slice(0, cap);
      this.b[o] = items.length; items.forEach(([a, q], i) => { this.b[o + 1 + 2 * i] = a; this.b[o + 2 + 2 * i] = q; });
      this.b[o + 1 + 2 * items.length] = 0xFF;
    }
    boxesInit() { return !!(this.b[OFF.cur_box_num] & 0x80); }
    toObject() {
      const b = this.b, cur = b[OFF.cur_box_num] & 0x7F, boxes = [];
      for (let i = 0; i < 12; i++) boxes.push(i === cur ? this.readList(OFF.cur_box, false) : this.boxesInit() ? this.readList(OFF.boxes[i], false) : []);
      const dex = (o) => { const r = []; for (let n = 1; n <= 151; n++) if ((b[o + ((n - 1) >> 3)] >> ((n - 1) & 7)) & 1) r.push(n); return r; };
      return { checksum_ok: this.checksumOk(), player_name: decode(b.subarray(OFF.player_name, OFF.player_name + NAME)), rival_name: decode(b.subarray(OFF.rival_name, OFF.rival_name + NAME)),
        player_id: (b[OFF.player_id] << 8) | b[OFF.player_id + 1], money: bcdRead([...b.subarray(OFF.money, OFF.money + 3)]), coins: bcdRead([...b.subarray(OFF.coins, OFF.coins + 2)]),
        badges: [...Array(8).keys()].map((i) => !!((b[OFF.badges] >> i) & 1)), dex_owned: dex(OFF.dex_owned), dex_seen: dex(OFF.dex_seen),
        bag: this.readItems(OFF.bag_count, OFF.bag_capacity), pc_items: this.readItems(OFF.box_items_count, OFF.pc_capacity),
        party: this.readList(OFF.party, true), current_box: cur, boxes };
    }
    fromObject(d, fullHeal) {
      const b = this.b;
      b.set(encode(d.player_name), OFF.player_name); b.set(encode(d.rival_name), OFF.rival_name);
      const pid = (+d.player_id) & 0xFFFF; b[OFF.player_id] = pid >> 8; b[OFF.player_id + 1] = pid & 0xFF;
      b.set(bcdWrite(+d.money, 3), OFF.money); b.set(bcdWrite(+d.coins, 2), OFF.coins);
      b[OFF.badges] = d.badges.reduce((v, on, i) => v | (on ? 1 << i : 0), 0);
      for (const [k, o] of [['dex_owned', OFF.dex_owned], ['dex_seen', OFF.dex_seen]]) {
        const arr = new Uint8Array(19); for (const n of d[k]) if (n >= 1 && n <= 151) arr[(n - 1) >> 3] |= 1 << ((n - 1) & 7); b.set(arr, o);
      }
      this.writeItems(OFF.bag_count, d.bag, OFF.bag_capacity); this.writeItems(OFF.box_items_count, d.pc_items, OFF.pc_capacity);
      this.writeList(OFF.party, d.party, true, fullHeal);
      const cur = b[OFF.cur_box_num] & 0x7F;
      const othersUsed = d.boxes.some((bx, i) => i !== cur && bx.length);
      if (!this.boxesInit() && othersUsed) { for (let i = 0; i < 12; i++) this.writeList(OFF.boxes[i], [], false); b[OFF.cur_box_num] |= 0x80; }
      for (let i = 0; i < 12; i++) {
        if (i === cur) { this.writeList(OFF.cur_box, d.boxes[i], false); if (this.boxesInit()) this.writeList(OFF.boxes[i], d.boxes[i], false); }
        else if (this.boxesInit()) this.writeList(OFF.boxes[i], d.boxes[i], false);
      }
      this.fixChecksums();
    }
  }
  return { Save, calcStats, expFor, maxPP, OFF, initPack, legendOf, Pack, setStats };
})();
