const G = require('../../app/editor/gen3.js');
const fs = require('fs');
const D = G.readRom(new Uint8Array(fs.readFileSync('/tmp/g3/fake-emerald.gba')));
const ok = (c, m) => { if (!c) { console.log('FAIL', m); process.exitCode = 1; } else console.log('ok', m); };
// build an Emerald-shaped save: slot B newer than slot A
const sizes = [0xF2C, 0xF80, 0xF80, 0xF80, 0xF08, 0xF80, 0xF80, 0xF80, 0xF80, 0xF80, 0xF80, 0xF80, 0xF80, 0x7D0];
const sav = new Uint8Array(0x20000).fill(0);
const sb2 = new Uint8Array(3968), sb1 = new Uint8Array(3968 * 4), pc = new Uint8Array(3968 * 9);
sb2.set(G.encode('CHRIS', 8), 0); sb2[0x0A] = 0x39; sb2[0x0B] = 0x30; sb2[0x0C] = 0x01; sb2[0x0D] = 0x00;
const key = 0xA1B2C3D4; [0, 8, 16, 24].forEach((s, i) => sb2[0xAC + i] = (key >>> s) & 255);
const mon = (sp, lv, pid) => G.setLevel(D, { pid, otid: 0x00013039, nickname: D.species[sp].name.toUpperCase(), otName: 'CHRIS', species: sp, item: 0, exp: 0, ppBonuses: 0, friendship: 70, moves: [33, 45, 0, 0], pp: [35, 40, 0, 0], evs: [0, 0, 0, 0, 0, 0], ivs: [10, 11, 12, 13, 14, 15], abilityNum: 0, flags: 2 }, lv);
const tmp = { game: 'E', sb1, sb2, pc };
G.setPartyMon(tmp, 0, mon(280, 12, 1111)); G.setPartyMon(tmp, 1, mon(286, 9, 2222));
G.setBoxMon(tmp, 0, 0, mon(1, 5, 3333)); G.setBoxMon(tmp, 13, 29, mon(150, 70, 4444));
G.setMoney(tmp, 3000); G.setCoins(tmp, 50); G.setFlag(tmp, 0x867, true); G.setFlag(tmp, 0x868, true);
G.setPocket(tmp, 0, [{ id: 13, qty: 5 }, { id: 4, qty: 2 }]);
const parts = [sb2.subarray(0, 3968), ...[0, 1, 2, 3].map((k) => sb1.subarray(k * 3968, (k + 1) * 3968)), ...[0, 1, 2, 3, 4, 5, 6, 7, 8].map((k) => pc.subarray(k * 3968, (k + 1) * 3968))];
for (const [slot, idx] of [[0, 7], [1, 8]]) for (let i = 0; i < 14; i++) {
  const sector = (i + 3) % 14, o = slot * 0xE000 + sector * 4096; // rotated like the game does
  sav.set(parts[i], o); const v = (k) => sav[o + k] | sav[o + k + 1] << 8 | sav[o + k + 2] << 16 | sav[o + k + 3] << 24;
  let s = 0; for (let k = 0; k < sizes[i]; k += 4) s = (s + (v(k) >>> 0)) >>> 0;
  const ck = ((s >>> 16) + (s & 0xFFFF)) & 0xFFFF;
  sav[o + 0xFF4] = i; sav[o + 0xFF6] = ck & 255; sav[o + 0xFF7] = ck >> 8;
  [0x25, 0x20, 0x01, 0x08].forEach((b, k) => sav[o + 0xFF8 + k] = b); sav[o + 0xFFC] = idx;
}
// make slot A differ (older) so we can tell which slot was used
let S = G.parseSave(sav, 'E'); ok(S.ok && S.slot.base === 0xE000, 'parse picks newer slot B');
let T = G.trainer(S); console.log(T); ok(T.name === 'CHRIS' && T.tid === 12345 && T.money === 3000 && T.coins === 50 && T.badges[0] && T.badges[1] && !T.badges[2], 'trainer');
let P = G.party(S).map((m) => G.derive(D, m)); ok(P.length === 2 && P[0].species === 280 && P[0].level === 12 && !P[0].bad, 'party ' + P.map((m) => D.species[m.species].name + ' L' + m.level));
const b = G.boxMon(S, 13, 29); ok(b && !b.bad && b.species === 150 && G.derive(D, b).level === 70, 'box 14 slot 30 Mewtwo L' + b.level);
ok(G.pocket(S, 0).items[0].qty === 5 && G.pocket(S, 0).items[0].id === 13, 'bag');
// edit: level up Ralts, give Rare Candy x99, money 999999, then write and re-parse
const r = P[0]; G.setLevel(D, r, 30); G.setPartyMon(S, 0, r); G.setMoney(S, 1234567); G.setPocket(S, 0, [{ id: 68, qty: 99 }]);
const out = G.writeSave(S); const S2 = G.parseSave(out, 'E');
ok(S2.ok && G.party(S2)[0].level === 30 && G.trainer(S2).money === 999999 && G.pocket(S2, 0).items[0].qty === 99, 'edit round trip');
ok(out.subarray(0, 0xE000).every((v, i) => v === sav[i]), 'other slot untouched');
// detection without game
ok(G.parseSave(out).game === 'E', 'detect Emerald from key');
// live: fake EWRAM with party at known Emerald address, enemy after, gBattleMons elsewhere
const ram = new Uint8Array(0x40000), iw = new Uint8Array(0x8000);
const P2 = G.party(S2).map((m) => G.derive(D, m));
const put = (addr, m) => G.encodeMon(ram, addr - 0x02000000, m, true);
put(0x020244EC, P2[0]); put(0x020244EC + 100, P2[1]);
const foe = mon(288, 4, 9999); foe.otid = 0x1; put(0x02024744, foe);
const bm = 0x02024084 - 0x02000000;
const wBM = (o, m, st) => { const B = ram; const w16 = (a, v) => { B[a] = v & 255; B[a + 1] = v >> 8; }; w16(o, m.species); G.encode(m.nickname, 11).forEach((v, k) => B[o + 0x30 + k] = v); m.stats.slice(1).forEach((v, i) => w16(o + 2 + i * 2, v)); m.moves.forEach((v, i) => w16(o + 0x0C + i * 2, v)); for (let i = 0; i < 8; i++) B[o + 0x18 + i] = 6 + (st[i] || 0); B[o + 0x21] = D.species[m.species].types[0]; B[o + 0x22] = D.species[m.species].types[1]; w16(o + 0x28, m.hp); B[o + 0x2A] = m.level; w16(o + 0x2C, m.stats[0]); [0, 8, 16, 24].forEach((s, i) => B[o + 0x48 + i] = (m.pid >>> s) & 255); };
wBM(bm, P2[0], [0, 2]); wBM(bm + 0x58, foe, [0, 0, -1]);
const mem = (a, n) => a >= 0x03000000 ? iw.subarray(a - 0x03000000, a - 0x03000000 + n) : ram.subarray(a - 0x02000000, a - 0x02000000 + n);
const L = new G.Live(D, 'E'); const st = L.read(mem, 0);
ok(st.ok && st.party.length === 2 && st.enemy.length === 1 && st.battle && st.battle.foe.species === 288 && st.battle.mine.stages[1] === 2, 'live battle found at ' + L.bmAt.toString(16));
const dm = G.damage(D, st.battle.mine, st.battle.foe, D.moves[33]); console.log('tackle dmg', dm, 'foe hp', st.battle.foe.hp);
// scan fallback: put party somewhere else
const ram2 = new Uint8Array(0x40000); ram2.set(ram.subarray(0x244EC, 0x244EC + 200), 0x10000);
const L2 = new G.Live(D, 'E'); const st2 = L2.read((a, n) => a >= 0x03000000 ? iw.subarray(a - 0x03000000, a - 0x03000000 + n) : ram2.subarray(a - 0x02000000, a - 0x02000000 + n), 0);
ok(st2.ok && L2.partyAt === 0x02010000 && st2.party.length === 2, 'scan fallback');
let t = Date.now(); for (let i = 0; i < 20; i++) L.read(mem, i); console.log('live read ms/20', Date.now() - t);
console.log(st.battle.mine.stats, st.battle.mine.stages, st.battle.foe.stats, st.battle.foe.stages, st.battle.mine.level);
