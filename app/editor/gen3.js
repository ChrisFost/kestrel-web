// Gen 3 Pokémon (Ruby/Sapphire/Emerald/FireRed/LeafGreen) helpers for Kestrel.
// Everything game-specific (names, base stats, moves, type chart, learnsets, items) is READ FROM THE
// PLAYER'S OWN ROM at runtime by signature search. Only plain facts (nature names, type names,
// save-layout offsets, gym list for the guide) live here. Works in the browser and in Node (tests).
(function (root) {
  'use strict';
  const TYPES = ['Normal', 'Fighting', 'Flying', 'Poison', 'Ground', 'Rock', 'Bug', 'Ghost', 'Steel', '???', 'Fire', 'Water', 'Grass', 'Electric', 'Psychic', 'Ice', 'Dragon', 'Dark'];
  const PHYSICAL_TYPES = new Set([0, 1, 2, 3, 4, 5, 6, 7, 8]); // Gen 3: split by type
  const NATURES = ['Hardy', 'Lonely', 'Brave', 'Adamant', 'Naughty', 'Bold', 'Docile', 'Relaxed', 'Impish', 'Lax', 'Timid', 'Hasty', 'Serious', 'Jolly', 'Naive', 'Modest', 'Mild', 'Quiet', 'Bashful', 'Rash', 'Calm', 'Gentle', 'Sassy', 'Careful', 'Quirky'];
  const STAT_NAMES = ['HP', 'Atk', 'Def', 'Spe', 'SpA', 'SpD'];
  // nature n raises stat (1 + floor(n/5)) and lowers (1 + n%5), in Atk/Def/Spe/SpA/SpD order
  const natureMod = (n, i) => { if (i === 0) return 1; const up = Math.floor(n / 5) + 1, dn = (n % 5) + 1; return up === dn ? 1 : i === up ? 1.1 : i === dn ? 0.9 : 1; };

  // ---------------------------------------------------------------- text
  const DEC = new Array(256).fill('');
  DEC[0] = ' ';
  for (let i = 0; i < 10; i++) DEC[0xA1 + i] = String(i);
  for (let i = 0; i < 26; i++) { DEC[0xBB + i] = String.fromCharCode(65 + i); DEC[0xD5 + i] = String.fromCharCode(97 + i); }
  Object.assign(DEC, { 0xAB: '!', 0xAC: '?', 0xAD: '.', 0xAE: '-', 0xB0: '…', 0xB1: '“', 0xB2: '”', 0xB3: '‘', 0xB4: '\'', 0xB5: '♂', 0xB6: '♀', 0xB8: ',', 0xBA: '/', 0x1B: 'é', 0x5C: '(', 0x5D: ')', 0xF0: ':', 0x53: 'PK', 0x54: 'MN' });
  const ENC = {}; DEC.forEach((c, i) => { if (c && c.length === 1 && ENC[c] === undefined) ENC[c] = i; });
  function decode(b, off, n) { let s = ''; for (let i = 0; i < n; i++) { const c = b[off + i]; if (c === 0xFF) break; s += DEC[c] || '?'; } return s.trimEnd(); }
  function encode(str, n) { const out = new Uint8Array(n).fill(0xFF); let j = 0; for (const ch of str) { if (j >= n) break; const v = ENC[ch]; if (v !== undefined) out[j++] = v; } return out; }
  const titleCase = (s) => s.replace(/[A-Z][A-Z'.]+/g, (w) => w[0] + w.slice(1).toLowerCase());

  const u16 = (b, o) => b[o] | (b[o + 1] << 8);
  const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
  const w16 = (b, o, v) => { b[o] = v & 255; b[o + 1] = (v >> 8) & 255; };
  const w32 = (b, o, v) => { b[o] = v & 255; b[o + 1] = (v >>> 8) & 255; b[o + 2] = (v >>> 16) & 255; b[o + 3] = (v >>> 24) & 255; };

  function find(rom, pat, from = 0, step = 1) {
    const n = pat.length, end = rom.length - n;
    outer: for (let i = from; i <= end; i += step) {
      if (rom[i] !== pat[0]) continue;
      for (let j = 1; j < n; j++) if (rom[i + j] !== pat[j]) continue outer;
      return i;
    }
    return -1;
  }
  const encName = (s) => { const e = encode(s, s.length + 1); return e; };

  // ---------------------------------------------------------------- ROM discovery
  function readRom(rom) {
    const code = String.fromCharCode(...rom.subarray(0xAC, 0xB0));
    const title = String.fromCharCode(...rom.subarray(0xA0, 0xAC)).replace(/\0+$/, '');
    const game = /^BPE/.test(code) ? 'E' : /^BP[RG]/.test(code) ? 'FRLG' : /^AX[VP]/.test(code) ? 'RS' : '';
    const out = { ok: false, code, title, game, why: '' };
    // species names: "BULBASAUR" 11 bytes after species 0, then "IVYSAUR" at +11
    const bulb = encName('BULBASAUR'), ivy = encName('IVYSAUR');
    let p = -1, from = 0;
    while ((p = find(rom, bulb, from)) >= 0) { if (find(rom.subarray(p + 11, p + 11 + 8), ivy) === 0) break; from = p + 1; }
    if (p < 0) { out.why = 'no Pokémon name table (is this a Gen 3 Pokémon game?)'; return out; }
    const namesAt = p - 11;
    // move names: POUND then KARATE CHOP at +13
    const pound = encName('POUND'), kc = encName('KARATE CHOP'); from = 0;
    while ((p = find(rom, pound, from)) >= 0) { if (find(rom.subarray(p + 13, p + 13 + 12), kc) === 0) break; from = p + 1; }
    if (p < 0) { out.why = 'no move name table'; return out; }
    const moveNamesAt = p - 13;
    // base stats: Bulbasaur 45/49/49/45/65/65 Grass/Poison, species 0 before it
    p = find(rom, [45, 49, 49, 45, 65, 65, 12, 3, 45], 0, 4);
    if (p < 0) p = find(rom, [45, 49, 49, 45, 65, 65, 12, 3, 45]);
    if (p < 0) { out.why = 'no base stat table'; return out; }
    const baseAt = p - 28;
    // moves: Pound (power 40 normal 100% 35pp) then Karate Chop (50 fighting 100% 25pp)
    p = -1; from = 0;
    for (;;) {
      p = find(rom, [0, 40, 0, 100, 35], from); if (p < 0) break;
      if (rom[p + 13] === 50 && rom[p + 14] === 1 && rom[p + 15] === 100 && rom[p + 16] === 25) break;
      from = p + 1;
    }
    if (p < 0) { out.why = 'no move data table'; return out; }
    const movesAt = p - 12;
    // type chart
    const chartAt = find(rom, [0, 5, 5, 0, 8, 5, 10, 10, 5, 10, 11, 5]);
    // count species/moves by walking name tables until a run of garbage
    const nameOk = (o, n) => { const c = rom[o]; if (c === 0xFF) return false; let s = 0; for (let i = 0; i < n; i++) { const v = rom[o + i]; if (v === 0xFF) return i > 0; if (!DEC[v]) return false; s++; } return true; };
    let nSpecies = 1; while (nSpecies < 412 && (nameOk(namesAt + nSpecies * 11, 11) || rom[namesAt + nSpecies * 11] === 0xAC)) nSpecies++;
    let nMoves = 1; while (nMoves < 400 && nameOk(moveNamesAt + nMoves * 13, 13)) nMoves++;
    const species = [];
    for (let i = 0; i < nSpecies; i++) {
      const b = baseAt + i * 28;
      species.push({
        id: i, name: titleCase(decode(rom, namesAt + i * 11, 11)),
        base: [rom[b], rom[b + 1], rom[b + 2], rom[b + 3], rom[b + 4], rom[b + 5]],
        types: [rom[b + 6], rom[b + 7]], catchRate: rom[b + 8], expYield: rom[b + 9],
        gender: rom[b + 16], growth: rom[b + 19], abilities: [rom[b + 22], rom[b + 23]],
      });
    }
    const moves = [];
    for (let i = 0; i < nMoves; i++) {
      const b = movesAt + i * 12;
      moves.push({ id: i, name: titleCase(decode(rom, moveNamesAt + i * 13, 13)), effect: rom[b], power: rom[b + 1], type: rom[b + 2], acc: rom[b + 3], pp: rom[b + 4], chance: rom[b + 5], target: rom[b + 6], priority: (rom[b + 7] << 24) >> 24, flags: rom[b + 8] });
    }
    // type chart triples (atk, def, x10) until FF; FE = foresight marker
    const chart = [];
    if (chartAt >= 0) for (let o = chartAt; o < chartAt + 600 && rom[o] !== 0xFF; o += 3) { if (rom[o] === 0xFE) continue; chart.push([rom[o], rom[o + 1], rom[o + 2]]); }
    // abilities: "STENCH" then "DRIZZLE" at +13
    const abilities = [];
    const st = encName('STENCH'); from = 0;
    while ((p = find(rom, st, from)) >= 0) { if (find(rom.subarray(p + 13, p + 13 + 8), encName('DRIZZLE')) === 0) break; from = p + 1; }
    if (p >= 0) for (let i = 0, a = p - 13; i < 78 && (i === 0 || nameOk(a + i * 13, 13)); i++) abilities.push(i ? titleCase(decode(rom, a + i * 13, 13)) : '-');
    // items: 44-byte structs, MASTER BALL is item 1 (Emerald/FRLG/RS share the layout)
    const items = [];
    const mb = encName('MASTER BALL'); p = find(rom, mb);
    while (p >= 0 && !(find(rom.subarray(p + 44, p + 44 + 11), encName('ULTRA BALL')) === 0)) p = find(rom, mb, p + 1);
    // count by the item id stored at +14; unused slots ("????????") store 0 there, so they don't end the table
    if (p >= 0) for (let i = 0, a = p - 44; i < 400; i++) {
      const id = u16(rom, a + i * 44 + 14);
      if (i && id !== i && !(id === 0 && nameOk(a + i * 44, 14))) break;
      items.push(i ? titleCase(decode(rom, a + i * 44, 14)) : '(none)');
    }
    while (items.length > 1 && /^\?+$/.test(items[items.length - 1])) items.pop();
    // learnsets: pointer table whose entries 0 and 1 both point at Bulbasaur's list (Tackle 1, Growl 4, Leech Seed 7)
    const learn = [];
    const ls = find(rom, [0x21, 0x02, 0x2D, 0x08, 0x49, 0x0E]);
    if (ls >= 0) {
      const ptr = [ls & 255, (ls >> 8) & 255, (ls >> 16) & 255, 0x08];
      const pat = [...ptr, ...ptr];
      const t = find(rom, pat, 0, 4);
      if (t >= 0) for (let i = 0; i < nSpecies; i++) {
        const a = u32(rom, t + i * 4) - 0x08000000; const list = [];
        if (a > 0 && a < rom.length) for (let o = a; o < a + 200; o += 2) { const v = u16(rom, o); if (v === 0xFFFF) break; list.push([v >> 9, v & 0x1FF]); }
        learn.push(list);
      }
    }
    // species -> national dex number: u16 list 1,2,3.. where Treecko (species 277) is #252
    const natDex = [0]; { const pat = []; for (let i = 1; i <= 10; i++) pat.push(i, 0); let f = 0, q;
      while ((q = find(rom, pat, f, 2)) >= 0) { if (u16(rom, q + 276 * 2) === 252) { for (let i = 1; i < nSpecies; i++) natDex.push(u16(rom, q + (i - 1) * 2)); break; } f = q + 2; } }
    if (natDex.length < 2) for (let i = 1; i < nSpecies; i++) natDex.push(i <= 251 ? i : 0);
    species.forEach((sp, i) => { sp.dex = natDex[i] || 0; });
    Object.assign(out, { ok: true, species, moves, chart, abilities, items, learn, at: { namesAt, moveNamesAt, baseAt, movesAt, chartAt } });
    return out;
  }

  function effectiveness(D, atkType, defTypes) {
    let m = 1;
    for (const dt of new Set(defTypes)) for (const [a, d, x] of D.chart) if (a === atkType && d === dt) m *= x / 10;
    return m;
  }

  // ---------------------------------------------------------------- experience
  function expFor(rate, n) {
    if (n <= 1) return 0;
    const c = n * n * n;
    switch (rate) {
      case 0: return c;
      case 1: return n <= 50 ? Math.floor((100 - n) * c / 50) : n <= 68 ? Math.floor((150 - n) * c / 100) : n <= 98 ? Math.floor(Math.floor((1911 - 10 * n) / 3) * c / 500) : Math.floor((160 - n) * c / 100);
      case 2: return n <= 15 ? Math.floor((Math.floor((n + 1) / 3) + 24) * c / 50) : n <= 36 ? Math.floor((n + 14) * c / 50) : Math.floor((Math.floor(n / 2) + 32) * c / 50);
      case 3: return Math.floor(6 * c / 5) - 15 * n * n + 100 * n - 140;
      case 4: return Math.floor(4 * c / 5);
      case 5: return Math.floor(5 * c / 4);
    }
    return c;
  }
  function levelFor(rate, exp) { let l = 1; while (l < 100 && expFor(rate, l + 1) <= exp) l++; return l; }

  // ---------------------------------------------------------------- Pokémon struct (80-byte box / 100-byte party)
  const ORDERS = ['GAEM', 'GAME', 'GEAM', 'GEMA', 'GMAE', 'GMEA', 'AGEM', 'AGME', 'AEGM', 'AEMG', 'AMGE', 'AMEG', 'EGAM', 'EGMA', 'EAGM', 'EAMG', 'EMGA', 'EMAG', 'MGAE', 'MGEA', 'MAGE', 'MAEG', 'MEGA', 'MEAG'];
  function subOffsets(pid) { const o = ORDERS[pid % 24]; return { G: o.indexOf('G') * 12, A: o.indexOf('A') * 12, E: o.indexOf('E') * 12, M: o.indexOf('M') * 12 }; }
  function crypt(raw, pid, otid) { const k = (pid ^ otid) >>> 0, out = new Uint8Array(48); for (let i = 0; i < 48; i += 4) w32(out, i, (u32(raw, i) ^ k) >>> 0); return out; }
  function sum16(d) { let s = 0; for (let i = 0; i < 48; i += 2) s = (s + u16(d, i)) & 0xFFFF; return s; }

  // returns null for an empty slot; .bad = true when the checksum fails
  function decodeMon(buf, off, party) {
    const pid = u32(buf, off), otid = u32(buf, off + 4);
    if (!pid && !otid && !u16(buf, off + 0x1C)) return null;
    const d = crypt(buf.subarray(off + 32, off + 80), pid, otid);
    const so = subOffsets(pid);
    const m = {
      pid, otid, tid: otid & 0xFFFF, sid: otid >>> 16,
      nickname: decode(buf, off + 8, 10), language: buf[off + 18], flags: buf[off + 19],
      otName: decode(buf, off + 20, 7), markings: buf[off + 27], checksum: u16(buf, off + 28),
      bad: sum16(d) !== u16(buf, off + 28),
      species: u16(d, so.G), item: u16(d, so.G + 2), exp: u32(d, so.G + 4), ppBonuses: d[so.G + 8], friendship: d[so.G + 9],
      moves: [u16(d, so.A), u16(d, so.A + 2), u16(d, so.A + 4), u16(d, so.A + 6)], pp: [d[so.A + 8], d[so.A + 9], d[so.A + 10], d[so.A + 11]],
      evs: [d[so.E], d[so.E + 1], d[so.E + 2], d[so.E + 3], d[so.E + 4], d[so.E + 5]], contest: Array.from(d.subarray(so.E + 6, so.E + 12)),
      pokerus: d[so.M], metLocation: d[so.M + 1], origins: u16(d, so.M + 2), ribbons: u32(d, so.M + 8),
      nature: pid % 25, shiny: (((otid >>> 16) ^ (otid & 0xFFFF) ^ (pid >>> 16) ^ (pid & 0xFFFF)) < 8),
    };
    const iv = u32(d, so.M + 4);
    m.ivs = [iv & 31, (iv >> 5) & 31, (iv >> 10) & 31, (iv >> 15) & 31, (iv >> 20) & 31, (iv >> 25) & 31];
    m.isEgg = !!((iv >>> 30) & 1); m.abilityNum = (iv >>> 31) & 1;
    m.ball = (m.origins >> 11) & 15; m.metLevel = m.origins & 127; m.metGame = (m.origins >> 7) & 15; m.otGender = m.origins >> 15;
    if (party) {
      m.status = u32(buf, off + 0x50); m.level = buf[off + 0x54]; m.hp = u16(buf, off + 0x56);
      m.stats = [u16(buf, off + 0x58), u16(buf, off + 0x5A), u16(buf, off + 0x5C), u16(buf, off + 0x5E), u16(buf, off + 0x60), u16(buf, off + 0x62)];
    }
    return m;
  }
  // a stat array in HP/Atk/Def/Spe/SpA/SpD order (the game's order)
  function calcStats(sp, m, level) {
    const b = sp.base, out = [];
    for (let i = 0; i < 6; i++) {
      const core = Math.floor((2 * b[i] + m.ivs[i] + Math.floor(m.evs[i] / 4)) * level / 100);
      out.push(i === 0 ? (b[0] === 1 ? 1 : core + level + 10) : Math.floor((core + 5) * natureMod(m.pid % 25, i)));
    }
    return out;
  }
  // write m back into buf at off (80 or 100 bytes). Recomputes checksum, re-encrypts.
  function encodeMon(buf, off, m, party) {
    w32(buf, off, m.pid); w32(buf, off + 4, m.otid);
    buf.set(encode(m.nickname, 10), off + 8);
    buf[off + 18] = m.language || 2; buf[off + 19] = m.isEgg ? (m.flags | 6) : ((m.flags & ~5) | 2);
    buf.set(encode(m.otName, 7), off + 20); buf[off + 27] = m.markings || 0;
    const d = new Uint8Array(48), so = subOffsets(m.pid);
    w16(d, so.G, m.species); w16(d, so.G + 2, m.item); w32(d, so.G + 4, m.exp); d[so.G + 8] = m.ppBonuses; d[so.G + 9] = m.friendship;
    for (let i = 0; i < 4; i++) { w16(d, so.A + i * 2, m.moves[i] || 0); d[so.A + 8 + i] = m.pp[i] || 0; }
    for (let i = 0; i < 6; i++) d[so.E + i] = m.evs[i];
    for (let i = 0; i < 6; i++) d[so.E + 6 + i] = (m.contest || [])[i] || 0;
    d[so.M] = m.pokerus || 0; d[so.M + 1] = m.metLocation || 0; w16(d, so.M + 2, m.origins || 0);
    let iv = 0; for (let i = 0; i < 6; i++) iv |= (m.ivs[i] & 31) << (5 * i);
    iv = (iv | (m.isEgg ? 1 << 30 : 0) | (m.abilityNum ? 1 << 31 : 0)) >>> 0;
    w32(d, so.M + 4, iv); w32(d, so.M + 8, m.ribbons || 0);
    w16(buf, off + 28, sum16(d)); w16(buf, off + 30, 0);
    buf.set(crypt(d, m.pid, m.otid), off + 32);
    if (party) {
      w32(buf, off + 0x50, m.status || 0); buf[off + 0x54] = m.level; buf[off + 0x55] = 0xFF;
      w16(buf, off + 0x56, m.hp); m.stats.forEach((v, i) => w16(buf, off + 0x58 + i * 2, v));
    }
  }
  // fill level/stats/hp for a mon from its exp (box mons have no stored level)
  function derive(D, m) {
    const sp = D.species[m.species]; if (!sp) return m;
    if (!m.level) m.level = levelFor(sp.growth, m.exp);
    m.calc = calcStats(sp, m, m.level);
    if (!m.stats) { m.stats = m.calc; m.hp = m.calc[0]; }
    m.ability = sp.abilities[m.abilityNum && sp.abilities[1] ? 1 : 0];
    m.gender = sp.gender === 255 ? '' : sp.gender === 254 ? '♀' : sp.gender === 0 ? '♂' : ((m.pid & 255) < sp.gender ? '♀' : '♂');
    return m;
  }
  // set exp to the minimum for a level, keep nature/IVs, recompute stats and heal
  function setLevel(D, m, level) {
    const sp = D.species[m.species]; m.level = level; m.exp = expFor(sp.growth, level);
    m.stats = calcStats(sp, m, level); m.hp = m.stats[0]; return m;
  }
  // new PID with the wanted nature (keeps gender byte/shininess roughly unchanged)
  function setNature(m, nature) {
    let pid = m.pid;
    pid = (pid - (pid % 25) + nature) >>> 0; if (pid % 25 !== nature) pid = (pid + 25) >>> 0;
    m.pid = pid; m.nature = nature; return m;
  }

  // ---------------------------------------------------------------- save file
  const SEC = 4096, DATA = 3968, SIG = 0x08012025;
  const SIZES = [0xF2C, 0xF24, 0x890, 0xF80, 0xF08, 0xD98, 0xC40, 0x7D0, 0xCC4, 0x450, 0xBB0];
  function secSum(b, off, n) { let s = 0; for (let i = 0; i < n; i += 4) s = (s + u32(b, off + i)) >>> 0; return ((s >>> 16) + (s & 0xFFFF)) & 0xFFFF; }
  const LAYOUT = {
    E: { partyCount: 0x234, party: 0x238, money: 0x490, coins: 0x494, key: 0xAC, flags: 0x1270, badge1: 0x867, seen1: 0x988, seen2: 0x3B24,
      pockets: [['Items', 0x560, 30], ['Key items', 0x5D8, 30], ['Poké Balls', 0x650, 16], ['TMs & HMs', 0x690, 64], ['Berries', 0x790, 46]], pc: [0x498, 50] },
    RS: { partyCount: 0x234, party: 0x238, money: 0x490, coins: 0x494, key: -1, flags: 0x1220, badge1: 0x807, seen1: 0x938, seen2: 0x3A8C,
      pockets: [['Items', 0x560, 20], ['Key items', 0x5B0, 20], ['Poké Balls', 0x600, 16], ['TMs & HMs', 0x640, 64], ['Berries', 0x740, 46]], pc: [0x498, 50] },
    FRLG: { partyCount: 0x34, party: 0x38, money: 0x290, coins: 0x294, key: 0xF20, flags: 0xEE0, badge1: 0x820, seen1: 0x5F8, seen2: 0x3A18,
      pockets: [['Items', 0x310, 42], ['Key items', 0x3B8, 30], ['Poké Balls', 0x430, 13], ['TMs & HMs', 0x464, 58], ['Berries', 0x54C, 43]], pc: [0x298, 30] },
  };
  const prefSize = (g, id) => id === 13 ? 0x7D0 : id === 0 ? ({ E: 0xF2C, FRLG: 0xF24, RS: 0x890 }[g] || 0xF2C) : id === 4 ? ({ E: 0xF08, FRLG: 0xD98, RS: 0xC40 }[g] || 0xF08) : 0xF80;
  function parseSave(sav, game) {
    if (!sav || sav.length < 0x1C000) return { ok: false, why: 'no Gen 3 save yet (save in the game first)' };
    const slots = [0, 1].map((s) => {
      const base = s * 14 * SEC, sec = {}; let idx = -1, good = 0;
      for (let i = 0; i < 14; i++) {
        const o = base + i * SEC;
        if (u32(sav, o + 0xFF8) !== SIG) continue;
        const id = u16(sav, o + 0xFF4), ck = u16(sav, o + 0xFF6);
        let size = 0; for (const n of [prefSize(game, id), ...SIZES]) if (secSum(sav, o, n) === ck) { size = n; break; }
        if (!size) continue;
        sec[id] = { off: o, size }; idx = u32(sav, o + 0xFFC); good++;
      }
      return { base, sec, idx, good };
    });
    const valid = slots.filter((s) => s.good === 14);
    if (!valid.length) return { ok: false, why: 'save checksum check failed (no complete save slot)' };
    const slot = valid.length === 2 ? (valid[0].idx >= valid[1].idx ? valid[0] : valid[1]) : valid[0];
    const join = (ids) => { const out = new Uint8Array(ids.length * DATA); ids.forEach((id, k) => out.set(sav.subarray(slot.sec[id].off, slot.sec[id].off + DATA), k * DATA)); return out; };
    const S = { ok: true, game, slot, sav, sb2: join([0]), sb1: join([1, 2, 3, 4]), pc: join([5, 6, 7, 8, 9, 10, 11, 12, 13]) };
    if (!game) S.game = u32(S.sb2, 0xAC) === 1 ? 'FRLG' : u32(S.sb2, 0xAC) === 0 ? 'RS' : 'E';
    return S;
  }
  function writeSave(S) {
    const sav = new Uint8Array(S.sav);
    const put = (ids, buf) => ids.forEach((id, k) => {
      const { off, size } = S.slot.sec[id];
      sav.set(buf.subarray(k * DATA, (k + 1) * DATA), off);
      w16(sav, off + 0xFF6, secSum(sav, off, size));
    });
    put([0], S.sb2); put([1, 2, 3, 4], S.sb1); put([5, 6, 7, 8, 9, 10, 11, 12, 13], S.pc);
    return sav;
  }
  function trainer(S) {
    const L = LAYOUT[S.game], b = S.sb2, key = L.key >= 0 ? u32(b, L.key) : 0;
    return {
      name: decode(b, 0, 7), gender: b[8], tid: u16(b, 0x0A), sid: u16(b, 0x0C), hours: u16(b, 0x0E), minutes: b[0x10], seconds: b[0x11],
      money: (u32(S.sb1, L.money) ^ key) >>> 0, coins: (u16(S.sb1, L.coins) ^ (key & 0xFFFF)) & 0xFFFF, key,
      badges: Array.from({ length: 8 }, (_, i) => flag(S, L.badge1 + i)),
    };
  }
  function setMoney(S, money) { const L = LAYOUT[S.game], key = L.key >= 0 ? u32(S.sb2, L.key) : 0; w32(S.sb1, L.money, (Math.min(999999, money) ^ key) >>> 0); }
  function setCoins(S, coins) { const L = LAYOUT[S.game], key = L.key >= 0 ? u32(S.sb2, L.key) : 0; w16(S.sb1, L.coins, (Math.min(9999, coins) ^ key) & 0xFFFF); }
  function flag(S, f) { const L = LAYOUT[S.game]; return !!(S.sb1[L.flags + (f >> 3)] & (1 << (f & 7))); }
  function setFlag(S, f, on) { const L = LAYOUT[S.game], o = L.flags + (f >> 3); S.sb1[o] = on ? S.sb1[o] | (1 << (f & 7)) : S.sb1[o] & ~(1 << (f & 7)); }
  function party(S) { const L = LAYOUT[S.game], n = Math.min(6, S.sb1[L.partyCount]); const out = []; for (let i = 0; i < n; i++) out.push(decodeMon(S.sb1, L.party + i * 100, true)); return out; }
  function setPartyMon(S, i, m) { const L = LAYOUT[S.game]; encodeMon(S.sb1, L.party + i * 100, m, true); if (i >= S.sb1[L.partyCount]) S.sb1[L.partyCount] = i + 1; }
  // Pokédex by national number (1..386): owned + seen in SaveBlock2, two more copies of "seen" in SaveBlock1
  // (the game only counts a Pokémon as seen when all three agree)
  function dexGet(S, n) { const i = n - 1, b = 1 << (i & 7), o = i >> 3; return { owned: !!(S.sb2[0x28 + o] & b), seen: !!(S.sb2[0x5C + o] & b) }; }
  function dexSet(S, n, seen, owned) {
    const L = LAYOUT[S.game], i = n - 1, b = 1 << (i & 7), o = i >> 3;
    if (owned) seen = true;
    const put = (arr, at, on) => { arr[at + o] = on ? arr[at + o] | b : arr[at + o] & ~b; };
    put(S.sb2, 0x28, owned); put(S.sb2, 0x5C, seen); put(S.sb1, L.seen1, seen); put(S.sb1, L.seen2, seen);
  }
  function boxMon(S, box, slot) { return decodeMon(S.pc, 4 + (box * 30 + slot) * 80, false); }
  function setBoxMon(S, box, slot, m) { const o = 4 + (box * 30 + slot) * 80; if (!m) S.pc.fill(0, o, o + 80); else encodeMon(S.pc, o, m, false); }
  function boxName(S, box) { return decode(S.pc, 0x8344 + box * 9, 9); }
  function pocket(S, p) {
    const L = LAYOUT[S.game], [name, off, n] = p < 0 ? ['PC items', L.pc[0], L.pc[1]] : L.pockets[p];
    const key = p < 0 || L.key < 0 ? 0 : u32(S.sb2, L.key) & 0xFFFF; const items = [];
    for (let i = 0; i < n; i++) items.push({ id: u16(S.sb1, off + i * 4), qty: (u16(S.sb1, off + i * 4 + 2) ^ key) & 0xFFFF });
    return { name, off, n, key, items };
  }
  function setPocket(S, p, items) {
    const P = pocket(S, p);
    for (let i = 0; i < P.n; i++) { const it = items[i] || { id: 0, qty: 0 }; w16(S.sb1, P.off + i * 4, it.id); w16(S.sb1, P.off + i * 4 + 2, (it.id ? it.qty : 0) ^ P.key); }
  }

  // ---------------------------------------------------------------- live RAM (party, enemy party, active battlers)
  // mem(addr, len) -> Uint8Array. Party addresses are tried first, then a scan for checksum-valid structs.
  const KNOWN = { E: [0x020244EC, 0x02024744], FRLG: [0x02024284, 0x0202402C], RS: [0x03004360, 0x030045C0] };
  function validMonAt(b, o, D) { const m = decodeMon(b, o, true); return m && !m.bad && m.species > 0 && m.species < D.species.length && m.level >= 1 && m.level <= 100 ? m : null; }
  function readParty(b, D) { const out = []; for (let i = 0; i < 6; i++) { const m = validMonAt(b, i * 100, D); if (!m) break; out.push(derive(D, m)); } return out; }
  function scanParties(mem, D) {
    const runs = [];
    for (const [base, len] of [[0x02000000, 0x40000], [0x03000000, 0x8000]]) {
      const b = mem(base, len);
      for (let o = 0; o + 100 <= len; o += 4) {
        if (!validMonAt(b, o, D)) continue;
        let n = 1; while (n < 6 && o + (n + 1) * 100 <= len && validMonAt(b, o + n * 100, D)) n++;
        runs.push({ addr: base + o, n }); o += n * 100 - 4;
      }
    }
    return runs;
  }
  // BattlePokemon (0x58 bytes): find gBattleMons by the player's lead personality at +0x48
  function findBattleMons(mem, lead) {
    const b = mem(0x02000000, 0x40000);
    for (let o = 0x48; o + 0x58 * 2 <= b.length; o += 4) if (u32(b, o) === lead.pid && u16(b, o - 0x48) === lead.species) return 0x02000000 + o - 0x48;
    return 0;
  }
  function battleMon(b, o) {
    const iv = u32(b, o + 0x14);
    return {
      species: u16(b, o), stats: [u16(b, o + 0x2C), u16(b, o + 2), u16(b, o + 4), u16(b, o + 6), u16(b, o + 8), u16(b, o + 0x0A)],
      moves: [u16(b, o + 0x0C), u16(b, o + 0x0E), u16(b, o + 0x10), u16(b, o + 0x12)],
      ivs: [iv & 31, (iv >> 5) & 31, (iv >> 10) & 31, (iv >> 15) & 31, (iv >> 20) & 31, (iv >> 25) & 31],
      stages: Array.from(b.subarray(o + 0x18, o + 0x20), (v) => ((v << 24) >> 24) - 6),
      ability: b[o + 0x20], types: [b[o + 0x21], b[o + 0x22]], pp: Array.from(b.subarray(o + 0x24, o + 0x28)),
      hp: u16(b, o + 0x28), level: b[o + 0x2A], maxHP: u16(b, o + 0x2C), item: u16(b, o + 0x2E),
      nickname: decode(b, o + 0x30, 10), pid: u32(b, o + 0x48), status1: u32(b, o + 0x4C), status2: u32(b, o + 0x50),
    };
  }
  class Live {
    constructor(D, game) { this.D = D; this.game = game; this.partyAt = 0; this.enemyAt = 0; this.bmAt = 0; this.lastScan = -1e9; }
    read(mem, now = 0) {
      const D = this.D; let party = this.partyAt ? readParty(mem(this.partyAt, 600), D) : [];
      if (!party.length) {
        const k = KNOWN[this.game];
        if (k) { party = readParty(mem(k[0], 600), D); if (party.length) { this.partyAt = k[0]; this.enemyAt = k[1]; } }
      }
      if (!party.length && now - this.lastScan > 2000) {
        this.lastScan = now; const runs = scanParties(mem, D);
        if (runs.length) { this.partyAt = runs[0].addr; party = readParty(mem(this.partyAt, 600), D); this.enemyAt = runs[1] ? runs[1].addr : 0; }
      }
      if (!party.length) return { ok: false };
      const enemy = this.enemyAt ? readParty(mem(this.enemyAt, 600), D) : [];
      let battle = null;
      if (enemy.length) {
        if (this.bmAt) { const pid = u32(mem(this.bmAt + 0x48, 4), 0); if (!party.some((m) => m.pid === pid)) this.bmAt = 0; }
        if (!this.bmAt && now - (this.lastBm || -1e9) > 1000) {
          this.lastBm = now; for (const m of party) { if (m.hp > 0) { this.bmAt = findBattleMons(mem, m); if (this.bmAt) break; } }
        }
        if (this.bmAt) {
          const b = mem(this.bmAt, 0x58 * 4);
          const mine = battleMon(b, 0), foe = battleMon(b, 0x58);
          const foeMon = enemy.find((m) => m.pid === foe.pid);
          if (foeMon && foe.hp > 0 && mine.hp > 0 && party.some((m) => m.pid === mine.pid)) {
            battle = { mine, foe, foeMon, double: false };
            const ally = battleMon(b, 0x58 * 2), foe2 = battleMon(b, 0x58 * 3);
            if (party.some((m) => m.pid === ally.pid && m.pid !== mine.pid) && enemy.some((m) => m.pid === foe2.pid && m.pid !== foe.pid)) Object.assign(battle, { double: true, ally, foe2 });
          }
        }
      }
      return { ok: true, party, enemy, battle };
    }
  }


  // ---------------------------------------------------------------- maps, wild encounters, map names (from the ROM)
  const isPtr = (rom, v) => v >= 0x08000000 && v < 0x08000000 + rom.length;
  function layoutOk(rom, a) {
    if (!isPtr(rom, a)) return false; const o = a - 0x08000000;
    const w = u32(rom, o), h = u32(rom, o + 4);
    return w > 0 && w <= 400 && h > 0 && h <= 400 && isPtr(rom, u32(rom, o + 12)) && isPtr(rom, u32(rom, o + 16));
  }
  function headerOk(rom, a) {
    if (!isPtr(rom, a)) return false; const o = a - 0x08000000;
    const ev = u32(rom, o + 4), cn = u32(rom, o + 12);
    return layoutOk(rom, u32(rom, o)) && (ev === 0 || isPtr(rom, ev)) && (cn === 0 || isPtr(rom, cn));
  }
  function readMaps(rom, D) {
    if (D.maps !== undefined) return D.maps;
    D.maps = null;
    // gMapGroups: pointer table -> per-group pointer arrays -> MapHeaders
    let gm = -1;
    for (let o = 0; o + 80 < rom.length && gm < 0; o += 4) {
      const g0 = u32(rom, o); if (!isPtr(rom, g0)) continue;
      let k = 0; for (; k < 20; k++) { const g = u32(rom, o + k * 4); if (!isPtr(rom, g) || !headerOk(rom, u32(rom, g - 0x08000000))) break; }
      if (k === 20) gm = o;
    }
    if (gm < 0) return null;
    const groupPtrs = []; for (let k = 0; k < 64; k++) { const g = u32(rom, gm + k * 4); if (!isPtr(rom, g) || !headerOk(rom, u32(rom, g - 0x08000000))) break; groupPtrs.push(g - 0x08000000); }
    const sorted = [...groupPtrs].sort((a, b) => a - b);
    const groups = groupPtrs.map((g) => {
      const next = sorted.find((x) => x > g) || g + 4 * 300; const maps = [];
      for (let a = g; a < next && maps.length < 300; a += 4) { const h = u32(rom, a); if (!headerOk(rom, h)) break; maps.push(h - 0x08000000); }
      return maps;
    });
    // gWildMonHeaders: {group, num, pad2, land, water, rockSmash, fishing} until group 0xFF
    const infoOk = (p) => { if (p === 0) return true; if (!isPtr(rom, p)) return false; const o = p - 0x08000000; const r = rom[o], m = u32(rom, o + 4); if (r > 100 || !isPtr(rom, m)) return false; const mo = m - 0x08000000; const sp = u16(rom, mo + 2); return rom[mo] >= 1 && rom[mo] <= rom[mo + 1] && rom[mo + 1] <= 100 && sp > 0 && sp < D.species.length; };
    const entryOk = (o) => rom[o] < groups.length && rom[o + 1] < (groups[rom[o]] || []).length && [4, 8, 12, 16].every((k) => infoOk(u32(rom, o + k))) && [4, 8, 12, 16].some((k) => u32(rom, o + k));
    let wh = -1;
    for (let o = 0; o + 400 < rom.length && wh < 0; o += 4) {
      if (!entryOk(o)) continue; let k = 1; while (k < 20 && entryOk(o + k * 20)) k++;
      if (k === 20) wh = o;
    }
    const wild = new Map();
    if (wh >= 0) for (let o = wh; rom[o] !== 0xFF && o < wh + 20 * 1000 && entryOk(o); o += 20) {
      const SLOTS = [[20, 20, 10, 10, 10, 10, 5, 5, 4, 4, 1, 1], [60, 30, 5, 4, 1], [60, 30, 5, 4, 1], [70, 30, 60, 20, 20, 40, 40, 15, 4, 1]];
      const e = {};
      ['land', 'water', 'rock', 'fish'].forEach((kind, k) => {
        const p = u32(rom, o + 4 + k * 4); if (!p) return; const io = p - 0x08000000, mo = u32(rom, io + 4) - 0x08000000;
        e[kind] = { rate: rom[io], mons: SLOTS[k].map((pct, i) => ({ min: rom[mo + i * 4], max: rom[mo + i * 4 + 1], species: u16(rom, mo + i * 4 + 2), pct, rod: k === 3 ? (i < 2 ? 'Old Rod' : i < 5 ? 'Good Rod' : 'Super Rod') : '' })) };
      });
      wild.set(rom[o] * 256 + rom[o + 1], e);
    }
    // map section names: Emerald/RS {x,y,w,h,name*} entries; FRLG pointer list starting at mapsec 0x58
    let names = null;
    for (const [txt, kind] of [['LITTLEROOT TOWN', 'rse'], ['PALLET TOWN', 'frlg']]) {
      const t = find(rom, encName(txt)); if (t < 0) continue; const pv = 0x08000000 + t, pb = [pv & 255, (pv >> 8) & 255, (pv >> 16) & 255, pv >>> 24];
      let q = -1, f = 0; while ((q = find(rom, pb, f)) >= 0 && q % 4) f = q + 1;
      if (q < 0) continue;
      if (kind === 'rse') { const base = q - 4; names = (sec) => { const a = u32(rom, base + sec * 8 + 4); return isPtr(rom, a) ? titleCase(decode(rom, a - 0x08000000, 24)) : ''; }; }
      else names = (sec) => { if (sec < 0x58) return ''; const a = u32(rom, q + (sec - 0x58) * 4); return isPtr(rom, a) ? titleCase(decode(rom, a - 0x08000000, 24)) : ''; };
      break;
    }
    D.maps = { groups, wild, names: names || (() => ''), at: { mapGroups: gm, wild: wh } };
    return D.maps;
  }
  // one map: size, blocks (metatile | collision<<10), per-metatile behavior, warps, people, connections, name
  function mapData(rom, D, g, n) {
    const M = readMaps(rom, D); if (!M || !M.groups[g] || M.groups[g][n] === undefined) return null;
    const h = M.groups[g][n], lo = u32(rom, h) - 0x08000000;
    const w = u32(rom, lo), ht = u32(rom, lo + 4), mp = u32(rom, lo + 12) - 0x08000000;
    const blocks = new Uint16Array(w * ht); for (let i = 0; i < w * ht; i++) blocks[i] = u16(rom, mp + i * 2);
    const frlg = D.game === 'FRLG', nPrim = frlg ? 640 : 512;
    const behaviorOf = (tsPtr, idx) => {
      if (!isPtr(rom, tsPtr)) return 0; const to = tsPtr - 0x08000000; const ap = u32(rom, to + (frlg ? 0x14 : 0x10)); if (!isPtr(rom, ap)) return 0;
      return frlg ? u32(rom, ap - 0x08000000 + idx * 4) & 0x1FF : u16(rom, ap - 0x08000000 + idx * 2) & 0xFF;
    };
    const p1 = u32(rom, lo + 16), p2 = u32(rom, lo + 20), beh = new Map();
    const behavior = (m) => { if (!beh.has(m)) beh.set(m, m < nPrim ? behaviorOf(p1, m) : behaviorOf(p2, m - nPrim)); return beh.get(m); };
    const ev = u32(rom, h + 4), warps = [], people = [];
    if (isPtr(rom, ev)) {
      const eo = ev - 0x08000000, nObj = rom[eo], nWarp = rom[eo + 1], op = u32(rom, eo + 4), wp = u32(rom, eo + 8);
      if (isPtr(rom, wp)) for (let i = 0; i < nWarp; i++) { const o = wp - 0x08000000 + i * 8; warps.push({ x: (u16(rom, o) << 16) >> 16, y: (u16(rom, o + 2) << 16) >> 16, warpId: rom[o + 5], num: rom[o + 6], group: rom[o + 7] }); }
      if (isPtr(rom, op)) for (let i = 0; i < nObj; i++) { const o = op - 0x08000000 + i * 24; people.push({ x: (u16(rom, o + 4) << 16) >> 16, y: (u16(rom, o + 6) << 16) >> 16, trainer: u16(rom, o + 12) !== 0 }); }
    }
    const cn = u32(rom, h + 12), connections = [];
    if (isPtr(rom, cn)) { const co = cn - 0x08000000, cnt = u32(rom, co), cp = u32(rom, co + 4); if (isPtr(rom, cp) && cnt < 10) for (let i = 0; i < cnt; i++) { const o = cp - 0x08000000 + i * 12; connections.push({ dir: ['', 'south', 'north', 'west', 'east', 'dive', 'emerge'][rom[o]] || '', offset: u32(rom, o + 4) | 0, group: rom[o + 8], num: rom[o + 9] }); } }
    const sec = rom[h + 0x14];
    return { g, n, w, h: ht, blocks, behavior, warps, people, connections, sec, name: M.names(sec), wild: M.wild.get(g * 256 + n) || null };
  }
  // where the player is: SaveBlock1 {pos x,y s16; location group, num, warpId}. Pointer in IWRAM (E/FRLG) or fixed (RS)
  const SB1 = { E: { ptr: 0x03005D8C, party: 0x234 }, FRLG: { ptr: 0x03005008, party: 0x34 }, RS: { fixed: 0x02025734, party: 0x234 } };
  function sb1Ok(mem, a, D, partyLen) {
    if (a < 0x02000000 || a >= 0x02040000 - 0x300) return false;
    const b = mem(a, 0x240), M = D.maps; const g = b[4], n = b[5];
    if (!M || !M.groups[g] || n >= M.groups[g].length) return false;
    const L = SB1[D.game] || SB1.E; return !partyLen || b[L.party] === partyLen;
  }
  function findSB1(mem, D, partyLen) {
    const L = SB1[D.game] || SB1.E;
    if (L.ptr) { const p = u32(mem(L.ptr, 4), 0); if (sb1Ok(mem, p, D, partyLen)) return { ptr: L.ptr }; }
    if (L.fixed && sb1Ok(mem, L.fixed, D, partyLen)) return { fixed: L.fixed };
    const iw = mem(0x03000000, 0x8000);
    for (let o = 0; o < 0x8000; o += 4) { const p = u32(iw, o); if (p >= 0x02000000 && p < 0x02040000 && sb1Ok(mem, p, D, partyLen)) return { ptr: 0x03000000 + o }; }
    return null;
  }
  function position(mem, D, where) {
    const a = where.ptr ? u32(mem(where.ptr, 4), 0) : where.fixed; if (a < 0x02000000 || a >= 0x02040000) return null;
    const b = mem(a, 8); return { x: (u16(b, 0) << 16) >> 16, y: (u16(b, 2) << 16) >> 16, group: b[4], num: b[5] };
  }
  // shortest walk on the map grid (no surfing); ledges only downhill in their direction
  function path(md, sx, sy, tx, ty) {
    const { w, h, blocks } = md, prev = new Int32Array(w * h).fill(-1), q = [sy * w + sx];
    const walk = (x, y) => x >= 0 && y >= 0 && x < w && y < h;
    const water = (b) => b >= 0x10 && b <= 0x17 && b !== 0x16;
    if (!walk(sx, sy)) return null; prev[sy * w + sx] = sy * w + sx;
    const goal = ty * w + tx;
    for (let i = 0; i < q.length; i++) {
      const c = q[i]; if (c === goal) break; const x = c % w, y = (c / w) | 0;
      for (const [dx, dy, jump] of [[0, 1, 0x3B], [0, -1, 0x3A], [1, 0, 0x38], [-1, 0, 0x39]]) {
        let nx = x + dx, ny = y + dy; if (!walk(nx, ny)) continue;
        let k = ny * w + nx; const bl = blocks[k], be = md.behavior(bl & 0x3FF);
        if (be === jump) { nx += dx; ny += dy; if (!walk(nx, ny)) continue; k = ny * w + nx; }
        else if (k !== goal && ((bl & 0xC00) || water(be) || (be >= 0x38 && be <= 0x3F))) continue;
        if (prev[k] >= 0) continue; prev[k] = c; q.push(k);
      }
    }
    if (prev[goal] < 0) return null;
    const out = []; for (let c = goal; c !== sy * w + sx; c = prev[c]) out.push([c % w, (c / w) | 0]); return out.reverse();
  }

  // ---------------------------------------------------------------- damage (Gen 3 formula, no items/abilities/weather)
  const stageMul = (s) => (s >= 0 ? (2 + s) / 2 : 2 / (2 - s));
  function damage(D, atk, def, mv, crit) {
    if (!mv || !mv.power) return null;
    const phys = PHYSICAL_TYPES.has(mv.type);
    const ai = phys ? 1 : 4, di = phys ? 2 : 5;
    let A = atk.stats[ai], Df = def.stats[di];
    const as = atk.stages ? atk.stages[ai] : 0, ds = def.stages ? def.stages[di] : 0;
    A = Math.floor(A * stageMul(crit ? Math.max(0, as) : as)); Df = Math.floor(Df * stageMul(crit ? Math.min(0, ds) : ds));
    let base = Math.floor(Math.floor(Math.floor(2 * atk.level / 5 + 2) * mv.power * A / Math.max(1, Df)) / 50);
    if (phys && atk.status1 && (atk.status1 & 0x10)) base = Math.floor(base / 2);
    base += 2;
    if (crit) base *= 2;
    const atkTypes = atk.types || D.species[atk.species].types, defTypes = def.types || D.species[def.species].types;
    if (atkTypes.includes(mv.type)) base = Math.floor(base * 1.5);
    const eff = effectiveness(D, mv.type, defTypes);
    base = Math.floor(base * eff);
    return { min: Math.floor(base * 85 / 100), max: base, eff, phys };
  }

  // ---------------------------------------------------------------- guide facts (gyms in badge order)
  const GYMS = {
    E: [['Roxanne', 'Rustboro City', 'Rock', 15], ['Brawly', 'Dewford Town', 'Fighting', 19], ['Wattson', 'Mauville City', 'Electric', 24], ['Flannery', 'Lavaridge Town', 'Fire', 29], ['Norman', 'Petalburg City', 'Normal', 31], ['Winona', 'Fortree City', 'Flying', 33], ['Tate & Liza', 'Mossdeep City', 'Psychic', 42], ['Juan', 'Sootopolis City', 'Water', 46]],
    RS: [['Roxanne', 'Rustboro City', 'Rock', 15], ['Brawly', 'Dewford Town', 'Fighting', 18], ['Wattson', 'Mauville City', 'Electric', 23], ['Flannery', 'Lavaridge Town', 'Fire', 28], ['Norman', 'Petalburg City', 'Normal', 31], ['Winona', 'Fortree City', 'Flying', 33], ['Tate & Liza', 'Mossdeep City', 'Psychic', 42], ['Wallace', 'Sootopolis City', 'Water', 43]],
    FRLG: [['Brock', 'Pewter City', 'Rock', 14], ['Misty', 'Cerulean City', 'Water', 21], ['Lt. Surge', 'Vermilion City', 'Electric', 24], ['Erika', 'Celadon City', 'Grass', 29], ['Koga', 'Fuchsia City', 'Poison', 43], ['Sabrina', 'Saffron City', 'Psychic', 43], ['Blaine', 'Cinnabar Island', 'Fire', 47], ['Giovanni', 'Viridian City', 'Ground', 50]],
  };

  const Gen3 = { TYPES, NATURES, STAT_NAMES, PHYSICAL_TYPES, GYMS, LAYOUT, natureMod, decode, encode, readRom, effectiveness, expFor, levelFor, decodeMon, encodeMon, calcStats, derive, setLevel, setNature, parseSave, writeSave, trainer, setMoney, setCoins, flag, setFlag, dexGet, dexSet, party, setPartyMon, boxMon, setBoxMon, boxName, pocket, setPocket, Live, damage, battleMon, u16, u32, readMaps, mapData, findSB1, position, path };
  if (typeof module !== 'undefined' && module.exports) module.exports = Gen3; else root.Gen3 = Gen3;
})(typeof window !== 'undefined' ? window : globalThis);
