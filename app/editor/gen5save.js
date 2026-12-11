// Gen 5 (Black 2 / White 2) DS save: parse to plain objects and write back with block checksums.
// Our own code (a JavaScript port of Kestrel's pkedit gen5save.py / pk5.py / pkcommon.py, written from public
// format notes). Block positions are checked against the CRC16-CCITT footers in the save itself, so a layout
// mismatch is found before anything is written.
(function (root) {
  'use strict';
  let DATA = null; // gen5data.json, set by Gen5.setData
  const ORDERS = ['ABCD', 'ABDC', 'ACBD', 'ACDB', 'ADBC', 'ADCB', 'BACD', 'BADC', 'BCAD', 'BCDA', 'BDAC', 'BDCA',
    'CABD', 'CADB', 'CBAD', 'CBDA', 'CDAB', 'CDBA', 'DABC', 'DACB', 'DBAC', 'DBCA', 'DCAB', 'DCBA'];
  const u16 = (b, o) => b[o] | (b[o + 1] << 8);
  const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
  const w16 = (b, o, v) => { b[o] = v & 255; b[o + 1] = (v >>> 8) & 255; };
  const w32 = (b, o, v) => { b[o] = v & 255; b[o + 1] = (v >>> 8) & 255; b[o + 2] = (v >>> 16) & 255; b[o + 3] = (v >>> 24) & 255; };
  const CRC_T = new Uint16Array(256);
  for (let i = 0; i < 256; i++) { let c = i << 8; for (let k = 0; k < 8; k++) c = (c & 0x8000) ? ((c << 1) ^ 0x1021) : (c << 1); CRC_T[i] = c & 0xFFFF; }
  function crc16(b, s, n, init = 0xFFFF) { let c = init; for (let i = s; i < s + n; i++) c = ((c << 8) & 0xFFFF) ^ CRC_T[((c >> 8) ^ b[i]) & 0xFF]; return c; }
  function lcrng(b, start, end, seed) {
    let s = seed >>> 0;
    for (let o = start; o < end; o += 2) { s = (Math.imul(s, 0x41C64E6D) + 0x6073) >>> 0; w16(b, o, u16(b, o) ^ (s >>> 16)); }
  }
  function wordSum(b, s, e) { let t = 0; for (let o = s; o < e; o += 2) t += u16(b, o); return t & 0xFFFF; }
  function unshuffle(b, start, size, sv) {
    const order = ORDERS[sv], blocks = [0, 1, 2, 3].map((i) => b.slice(start + i * size, start + (i + 1) * size)), out = [];
    for (let slot = 0; slot < 4; slot++) out[order.charCodeAt(slot) - 65] = blocks[slot];
    for (let i = 0; i < 4; i++) b.set(out[i], start + i * size);
  }
  function shuffle(b, start, size, sv) {
    const order = ORDERS[sv], blocks = [0, 1, 2, 3].map((i) => b.slice(start + i * size, start + (i + 1) * size));
    for (let slot = 0; slot < 4; slot++) b.set(blocks[order.charCodeAt(slot) - 65], start + slot * size);
  }
  function genderThreshold(r) { if (r < 0) return 255; if (r === 0) return 0; if (r === 8) return 254; return r * 32 - 1; }
  const expTable = (g) => DATA.growth[String(g)];
  function levelForExp(g, exp) { const t = expTable(g); let lv = 1; while (lv < 100 && t[lv] <= exp) lv++; return lv; }
  function speciesForm(sp, form = 0) { const s = DATA.species[String(sp)]; if (!s) return [null, null]; return [s, s.forms[form] || s.forms[0]]; }
  function calcStats(sp, form, level, ivs, evs, nature) {
    const [s, f] = speciesForm(sp, form); if (!s) return [0, 0, 0, 0, 0, 0];
    const nat = DATA.natures[nature % 25], out = [];
    for (let i = 0; i < 6; i++) {
      let v = Math.floor((2 * f.base[i] + ivs[i] + Math.floor(evs[i] / 4)) * level / 100);
      if (i === 0) v = sp === 292 ? 1 : v + level + 10;
      else { v += 5; if (nat.up !== nat.down) { if (i === nat.up) v = Math.floor(v * 110 / 100); else if (i === nat.down) v = Math.floor(v * 90 / 100); } }
      out.push(v);
    }
    return out;
  }
  function getStr(b, o, n, term) { const out = []; for (let i = 0; i < n; i++) { const c = u16(b, o + 2 * i); if (c === term) break; out.push(c); } return out; }
  function putStr(b, o, n, codes, term, pad) { codes = codes.slice(0, n - 1); for (let i = 0; i < n; i++) w16(b, o + 2 * i, i < codes.length ? codes[i] : i === codes.length ? term : pad); }
  const G5U = { 0x246D: 0x2642, 0x246E: 0x2640 }, UG5 = { 0x2642: 0x246D, 0x2640: 0x246E };
  const s5 = (codes) => codes.map((c) => String.fromCharCode(G5U[c] || c)).join('');
  const e5 = (s) => [...String(s)].map((ch) => UG5[ch.charCodeAt(0)] || ch.charCodeAt(0));
  const randU32 = () => (root.crypto && root.crypto.getRandomValues) ? root.crypto.getRandomValues(new Uint32Array(1))[0] : (Math.random() * 2 ** 32) >>> 0;

  // ---------------------------------------------------------------- PK5 record
  const BOX = 0x88, PARTY = 0xDC, TERM = 0xFFFF;
  function decrypt(raw) {
    const b = Uint8Array.from(raw), pid = u32(b, 0), chk = u16(b, 6);
    lcrng(b, 8, BOX, chk); unshuffle(b, 8, 32, ((pid & 0x3E000) >>> 13) % 24);
    if (b.length > BOX) lcrng(b, BOX, PARTY, pid);
    return b;
  }
  function encrypt(dec) {
    const b = Uint8Array.from(dec), pid = u32(b, 0);
    w16(b, 6, wordSum(b, 8, BOX)); shuffle(b, 8, 32, ((pid & 0x3E000) >>> 13) % 24); lcrng(b, 8, BOX, u16(b, 6));
    if (b.length > BOX) lcrng(b, BOX, PARTY, pid);
    return b;
  }
  const isEmpty = (d) => u16(d, 8) === 0 && u32(d, 0) === 0;
  const valid = (d) => u16(d, 6) === wordSum(d, 8, BOX);
  function ppMax(mv, ups) { if (!mv) return 0; const m = DATA.moves[String(mv)]; const base = m ? m.pp : 0; return base + Math.floor(base * ups / 5); }
  function makePid(pid, tid, sid, shiny, female, genderless, s, abil) {
    const shinyOf = (p) => ((tid ^ sid ^ (p >>> 16) ^ (p & 0xFFFF)) >>> 0) < 8;
    const ok = (p) => {
      if (((p >>> 16) & 1) !== abil) return false;
      if (shinyOf(p) !== shiny) return false;
      if (s && !genderless) { const thr = genderThreshold(s.gender); if (thr !== 0 && thr !== 254 && (((p & 0xFF) < thr) !== female)) return false; }
      return true;
    };
    if (ok(pid)) return pid >>> 0;
    let lo = pid & 0xFFFF;
    if (s && !genderless) {
      const thr = genderThreshold(s.gender);
      if (thr !== 0 && thr !== 254 && (((lo & 0xFF) < thr) !== female)) { let g = lo & 0xFF; g = female ? g % thr : thr + (g % (256 - thr)); lo = (lo & 0xFF00) | g; }
    }
    let hi, p;
    if (shiny) { hi = (tid ^ sid ^ lo) & 0xFFF8; if ((hi & 1) !== abil) hi ^= 1; p = ((hi << 16) | lo) >>> 0; }
    else {
      hi = pid >>> 16; if ((hi & 1) !== abil) hi ^= 1; p = ((hi << 16) | lo) >>> 0;
      while (shinyOf(p)) { hi = (hi + 0x102) & 0xFFFF; if ((hi & 1) !== abil) hi ^= 1; p = ((hi << 16) | lo) >>> 0; }
    }
    return p >>> 0;
  }
  class PK5 {
    constructor(raw) { this.raw = Uint8Array.from(raw); this.d = decrypt(raw); }
    get party() { return this.d.length > BOX; }
    toDict() {
      const d = this.d;
      if (isEmpty(d) && !this.raw.some((x) => x)) return null;
      const sp = u16(d, 8); if (sp === 0) return null;
      const iv = u32(d, 0x38), fb = d[0x40], pid = u32(d, 0), tid = u16(d, 0x0C), sid = u16(d, 0x0E);
      const [s] = speciesForm(sp, fb >> 3), growth = s ? s.growth : 1, exp = u32(d, 0x10);
      const out = {
        pid, valid: valid(d), species: sp, form: fb >> 3, item: u16(d, 0x0A), tid, sid, exp,
        level: this.party ? d[0x8C] : levelForExp(growth, exp), friendship: d[0x14], ability: d[0x15], hidden: !!(d[0x42] & 1), nature: d[0x41],
        evs: Array.from(d.subarray(0x18, 0x1E)), ivs: [0, 1, 2, 3, 4, 5].map((i) => (iv >>> (5 * i)) & 31),
        egg: !!((iv >>> 30) & 1), nicknamed: !!(iv >>> 31),
        moves: [0, 1, 2, 3].map((i) => u16(d, 0x28 + 2 * i)), pp: Array.from(d.subarray(0x30, 0x34)), ppups: Array.from(d.subarray(0x34, 0x38)),
        fateful: !!(fb & 1), female: !!(fb & 2), genderless: !!(fb & 4),
        nickname: s5(getStr(d, 0x48, 11, TERM)), ot: s5(getStr(d, 0x68, 8, TERM)),
        ball: d[0x83], met_level: d[0x84] & 0x7F, ot_female: !!(d[0x84] & 0x80),
        shiny: ((tid ^ sid ^ (pid >>> 16) ^ (pid & 0xFFFF)) >>> 0) < 8, pokerus: d[0x82],
      };
      if (this.party) { out.stats = [0, 1, 2, 3, 4, 5].map((i) => u16(d, 0x90 + 2 * i)); out.hp = u16(d, 0x8E); out.status = d[0x88]; }
      return out;
    }
    apply(m, recalc = true) {
      const d = this.d, old = this.toDict() || {};
      const sp = +m.species; w16(d, 8, sp); w16(d, 0x0A, +(m.item || 0));
      w16(d, 0x0C, +(m.tid ?? old.tid ?? 0)); w16(d, 0x0E, +(m.sid ?? old.sid ?? 0));
      const form = +(m.form || 0), [s, f] = speciesForm(sp, form), growth = s ? s.growth : 1;
      const level = Math.max(1, Math.min(100, +(m.level || 1)));
      let exp = +(m.exp || 0); if (levelForExp(growth, exp) !== level) exp = expTable(growth)[level - 1];
      w32(d, 0x10, exp);
      d[0x14] = +(m.friendship ?? 70) & 0xFF; d[0x41] = +(m.nature || 0) % 25;
      for (let i = 0; i < 6; i++) d[0x18 + i] = Math.max(0, Math.min(255, +m.evs[i]));
      const ivs = m.ivs.map((v) => Math.max(0, Math.min(31, +v)));
      let iv = 0; ivs.forEach((v, i) => { iv |= v << (5 * i); }); if (m.egg) iv |= 1 << 30;
      let nick = m.nickname || ''; const defname = s ? s.name : '';
      let nicknamed = (nick === old.nickname && sp === old.species) ? !!m.nicknamed : nick !== defname;
      if (sp !== old.species && nick === old.nickname && !old.nicknamed) { nick = defname; nicknamed = false; }
      if (nicknamed) iv |= 0x80000000;
      w32(d, 0x38, iv >>> 0);
      for (let i = 0; i < 4; i++) {
        const mv = +m.moves[i]; w16(d, 0x28 + 2 * i, mv);
        d[0x34 + i] = Math.max(0, Math.min(3, +m.ppups[i]));
        const maxpp = ppMax(mv, d[0x34 + i]);
        const pp = (mv === (old.moves || [])[i] && d[0x34 + i] === (old.ppups || [])[i]) ? +m.pp[i] : maxpp;
        d[0x30 + i] = Math.max(0, Math.min(maxpp, pp));
      }
      if (nick !== old.nickname) putStr(d, 0x48, 11, e5(nick), TERM, TERM);
      const ot = m.ot ?? old.ot ?? ''; if (ot !== old.ot) putStr(d, 0x68, 8, e5(ot), TERM, TERM);
      d[0x83] = +(m.ball ?? 4) & 0xFF;
      d[0x84] = (+(m.met_level ?? 1) & 0x7F) | (m.ot_female ? 0x80 : 0);
      let abilIx = +(m.ability_ix ?? -1);
      let pid = u32(d, 0); let fb = (d[0x40] & 1) | (form << 3);
      let female = !!(m.female ?? old.female), genderless = false;
      if (s) { const thr = genderThreshold(s.gender); genderless = thr === 255; if (thr === 0) female = false; if (thr === 254) female = true; }
      const tid = u16(d, 0x0C), sid = u16(d, 0x0E);
      if (abilIx < 0) abilIx = (d[0x42] & 1) ? 2 : (pid >>> 16) & 1;
      pid = makePid(pid, tid, sid, !!m.shiny, female, genderless, s, abilIx & 1);
      w32(d, 0, pid);
      fb |= (female && !genderless ? 2 : 0) | (genderless ? 4 : 0); d[0x40] = fb;
      d[0x42] = (d[0x42] & ~1) | (abilIx === 2 ? 1 : 0);
      if (f) d[0x15] = f.abilities[abilIx === 2 ? 2 : abilIx] || f.abilities[0];
      if ('ability' in m && +(m.ability_ix ?? -1) < 0) d[0x15] = +m.ability & 0xFF;
      if (this.party) {
        d[0x8C] = level;
        const st = calcStats(sp, form, level, ivs, Array.from(d.subarray(0x18, 0x1E)), d[0x41]);
        if (recalc) {
          for (let i = 0; i < 6; i++) w16(d, 0x90 + 2 * i, st[i]);
          let hp = +(m.hp ?? st[0]);
          if (m.full_heal || hp > st[0] || old.species !== sp) { hp = st[0]; d[0x88] = 0; }
          w16(d, 0x8E, hp);
        }
      }
      return this;
    }
    bytes() { return encrypt(this.d); }
  }

  // ---------------------------------------------------------------- save file
  const L5 = { boxnames: [0x0, 0x3E0], box0: 0x400, boxlen: 0xFF0, nbox: 24, bag: [0x18400, 0x9EC], party: [0x18E00, 0x534],
    trainer: [0x19400, 0xB0], table: 0x25F00, nblocks: 74, table_crc: 0x25FA2, index: { 0x18400: 25, 0x18E00: 26, 0x19400: 27, 0x21100: 52, 0x21400: 54 }, dex: [0x21400, 0x4DC], misc: [0x21100, 0xF0] };
  const POCKETS = [['Items', 0x000, 310], ['Key Items', 0x4D8, 83], ['TMs & HMs', 0x624, 109], ['Medicine', 0x7D8, 48], ['Berries', 0x898, 64]];
  const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
  class Gen5Save {
    constructor(raw) {
      if (raw.length < 0x26000) throw new Error('Not a Gen 5 save (too small)');
      this.b = Uint8Array.from(raw); this.L = L5; this.kind = null;
      if (this.blockOk(L5.party) && this.blockOk([L5.box0, L5.boxlen])) this.kind = 'B2W2';
      if (!this.kind) throw new Error('Not a Black 2/White 2 save (party/box checksums do not match). Save in the game at least once. Black/White saves are not supported yet.');
    }
    blockOk([s, n]) { return crc16(this.b, s, n) === u16(this.b, s + n + 2); }
    index(start) { const L = this.L; if (start === L.boxnames[0]) return 0; if (start >= L.box0 && start < L.box0 + L.nbox * 0x1000) return 1 + Math.floor((start - L.box0) / 0x1000); return L.index[start]; }
    fixBlock([s, n]) {
      const c = crc16(this.b, s, n); if (u16(this.b, s + n + 2) === c) return;
      w16(this.b, s + n + 2, c); w16(this.b, this.L.table + 2 * this.index(s), c);
      w16(this.b, this.L.table_crc, crc16(this.b, this.L.table, this.L.nblocks * 2));
    }
    checks() {
      const L = this.L;
      const out = [['party', this.blockOk(L.party)], ['trainer', this.blockOk(L.trainer)], ['bag', this.blockOk(L.bag)], ['box names', this.blockOk(L.boxnames)],
        ['dex', this.blockOk(L.dex)], ['misc', this.blockOk(L.misc)], ['table', crc16(this.b, L.table, L.nblocks * 2) === u16(this.b, L.table_crc)]];
      for (let i = 0; i < L.nbox; i++) out.push(['box ' + (i + 1), this.blockOk([L.box0 + i * 0x1000, L.boxlen])]);
      return out;
    }
    trainer() {
      const s = this.L.trainer[0], b = this.b, m = this.L.misc[0];
      return { name: s5(getStr(b, s + 4, 8, 0xFFFF)), tid: u16(b, s + 0x14), sid: u16(b, s + 0x16), female: !!b[s + 0x21],
        hours: u16(b, s + 0x24), minutes: b[s + 0x26], seconds: b[s + 0x27], money: u32(b, m), badges: b[m + 4] };
    }
    party() {
      const s = this.L.party[0], n = u32(this.b, s + 4), out = [];
      for (let i = 0; i < 6; i++) out.push(i < n ? new PK5(this.b.subarray(s + 8 + i * PARTY, s + 8 + (i + 1) * PARTY)).toDict() : null);
      return out;
    }
    box(i) { const s = this.L.box0 + i * 0x1000, out = []; for (let j = 0; j < 30; j++) out.push(new PK5(this.b.subarray(s + j * BOX, s + (j + 1) * BOX)).toDict()); return out; }
    boxNames() { const s = this.L.boxnames[0], out = []; for (let i = 0; i < this.L.nbox; i++) out.push(s5(getStr(this.b, s + 4 + i * 0x28, 20, 0xFFFF))); return out; }
    bag() {
      const s = this.L.bag[0];
      return POCKETS.map(([name, off, n]) => { const items = []; for (let i = 0; i < n; i++) { const id = u16(this.b, s + off + 4 * i), c = u16(this.b, s + off + 4 * i + 2); if (id) items.push({ id, count: c }); } return { name, slots: n, items }; });
    }
    dex() {
      const s = this.L.dex[0], n = 649, nb = 0x54, caught = [], seen = new Array(n).fill(0);
      for (let i = 0; i < n; i++) caught.push((this.b[s + 8 + (i >> 3)] >> (i & 7)) & 1);
      for (let g = 0; g < 4; g++) { const base = s + 8 + nb * (1 + g); for (let i = 0; i < n; i++) if ((this.b[base + (i >> 3)] >> (i & 7)) & 1) seen[i] = 1; }
      return { caught, seen };
    }
    toDict() {
      const boxes = []; for (let i = 0; i < this.L.nbox; i++) boxes.push(this.box(i));
      return { gen: 5, game: this.kind, trainer: this.trainer(), party: this.party(), boxes, box_names: this.boxNames(), bag: this.bag(), dex: this.dex(), checks: this.checks(), write_ok: true };
    }
    template() {
      const t = this.trainer(), s = this.L.party[0];
      for (const m of this.party()) {
        if (m && m.tid === t.tid && m.sid === t.sid) {
          for (let i = 0; i < 6; i++) { const p = new PK5(this.b.subarray(s + 8 + i * PARTY, s + 8 + (i + 1) * PARTY)); if (p.toDict() && u32(p.d, 0) === m.pid) return p.d; }
        }
      }
      return null;
    }
    monBytes(cur, m, fullHeal = false) {
      if (m == null) return new Uint8Array(cur.length);
      let p = new PK5(cur);
      if (p.toDict() === null) {
        const base = new Uint8Array(cur.length), tmpl = this.template();
        if (tmpl) for (const [a, b] of [[0x17, 0x18], [0x5F, 0x60], [0x78, 0x86]]) base.set(tmpl.subarray(a, b), a);
        else { base[0x17] = 2; base[0x5F] = 21; }
        w32(base, 0, m.pid ? +m.pid : randU32());
        p = new PK5(encrypt(base));
        putStr(p.d, 0x68, 8, e5((m.ot || '').slice(0, 7)), 0xFFFF, 0xFFFF);
        putStr(p.d, 0x48, 11, e5((m.nickname || '').slice(0, 10)), 0xFFFF, 0xFFFF);
      }
      m = Object.assign({}, m, { full_heal: fullHeal });
      const before = p.toDict();
      if (before && !fullHeal && Object.keys(before).every((k) => ['valid', 'stats', 'hp', 'status'].includes(k) || same(before[k], m[k]))) return Uint8Array.from(cur);
      p.apply(m); return p.bytes();
    }
    fromDict(d, fullHeal = false) {
      const L = this.L, b = this.b;
      if (d.trainer) {
        const t = d.trainer, s = L.trainer[0], cur = this.trainer();
        if (t.name !== cur.name) putStr(b, s + 4, 8, e5(t.name), 0xFFFF, 0xFFFF);
        this.fixBlock(L.trainer);
        if ('money' in t) { w32(b, L.misc[0], Math.max(0, Math.min(9999999, +t.money))); b[L.misc[0] + 4] = +(t.badges ?? cur.badges) & 0xFF; this.fixBlock(L.misc); }
      }
      if (d.party) {
        const s = L.party[0], mons = d.party.filter(Boolean), had = u32(b, s + 4);
        for (let i = 0; i < 6; i++) {
          const o = s + 8 + i * PARTY, cur = b.slice(o, o + PARTY);
          const nb = i < mons.length ? this.monBytes(cur, mons[i], fullHeal) : (i >= had ? cur : new Uint8Array(PARTY));
          b.set(nb, o);
        }
        w32(b, s + 4, mons.length); this.fixBlock(L.party);
      }
      if (d.boxes) {
        d.boxes.slice(0, L.nbox).forEach((box, bi) => {
          const s = L.box0 + bi * 0x1000;
          for (let j = 0; j < 30; j++) {
            const o = s + j * BOX, cur = b.slice(o, o + BOX), m = j < box.length ? box[j] : null;
            if (m == null && new PK5(cur).toDict() === null) continue;
            b.set(this.monBytes(cur, m), o);
          }
          this.fixBlock([s, L.boxlen]);
        });
      }
      if (d.bag) {
        const s = L.bag[0];
        POCKETS.forEach(([name, off, n], pi) => {
          const pocket = d.bag[pi]; if (!pocket) return;
          const cur = []; for (let i = 0; i < n; i++) { const id = u16(b, s + off + 4 * i); if (id) cur.push([id, u16(b, s + off + 4 * i + 2)]); }
          const want = pocket.items.filter((x) => +x.id).map((x) => [+x.id, +x.count]).slice(0, n);
          if (same(cur, want)) return;
          for (let i = 0; i < n; i++) { const [id, c] = i < want.length ? want[i] : [0, 0]; w16(b, s + off + 4 * i, id); w16(b, s + off + 4 * i + 2, c); }
        });
        this.fixBlock(L.bag);
      }
      if (d.dex) {
        const s = L.dex[0], cur = this.dex(), nb = 0x54;
        d.dex.caught.forEach((c, i) => {
          const se = d.dex.seen[i]; if (c === cur.caught[i] && se === cur.seen[i]) return;
          const o = s + 8 + (i >> 3), bit = 1 << (i & 7);
          b[o] = c ? (b[o] | bit) : (b[o] & ~bit);
          if (se && !cur.seen[i]) b[s + 8 + nb + (i >> 3)] |= bit;
          else if (!se) for (let g = 0; g < 4; g++) b[s + 8 + nb * (1 + g) + (i >> 3)] &= ~bit;
        });
        this.fixBlock(L.dex);
      }
      return this;
    }
    toBytes() { return Uint8Array.from(this.b); }
  }

  // write an edited dict into raw save bytes; refuses when a checksum that was good comes out bad
  function writeSave(raw, dict, fullHeal) {
    const s = new Gen5Save(raw); s.fromDict(dict, fullHeal);
    const out = s.toBytes(), check = new Gen5Save(out), before = Object.fromEntries(new Gen5Save(raw).checks());
    const bad = check.checks().filter(([n, ok]) => !ok && before[n] !== false).map(([n]) => n);
    if (bad.length) throw new Error('refusing to write: checksum check failed for ' + bad.join(', '));
    return { bytes: out, unchanged: out.every((x, i) => x === raw[i]), save: check.toDict() };
  }

  root.Gen5 = { setData(d) { DATA = d; }, Gen5Save, PK5, writeSave, decrypt, encrypt, calcStats, speciesForm, crc16, s5, e5, u16, u32, BOX, PARTY };
  if (typeof module !== 'undefined') module.exports = root.Gen5;
})(typeof window !== 'undefined' ? window : globalThis);
