// Run on a machine that has a real Gen 3 cartridge dump: node real_rom_check.js GAME.gba [GAME.sav]
// Prints what app/editor/gen3.js finds (no game data is written anywhere).
const G = require('../../app/editor/gen3.js');
const fs = require('fs');
const rom = new Uint8Array(fs.readFileSync(process.argv[2]));
const t = Date.now(); const D = G.readRom(rom);
console.log('readRom', Date.now() - t, 'ms ok', D.ok, D.why || '', 'game', D.game, D.code, JSON.stringify(D.title));
if (!D.ok) process.exit(1);
console.log('tables at', Object.entries(D.at).map(([k, v]) => k + '=0x' + v.toString(16)).join(' '));
console.log('species', D.species.length, 'moves', D.moves.length, 'chart', D.chart.length, 'abilities', D.abilities.length, 'items', D.items.length, 'learnsets', D.learn.length);
const sp = (n) => { const s = D.species.find((x) => x.name === n); return s ? `${s.name}#${s.id} dex${s.dex} ${s.base.join('/')} ${s.types.map((x) => G.TYPES[x]).join('/')} ab ${s.abilities.map((a) => D.abilities[a]).join('/')} gr${s.growth} learn ${D.learn[s.id] ? D.learn[s.id].length : '-'}` : n + ' MISSING'; };
for (const n of ['Bulbasaur', 'Treecko', 'Torchic', 'Mudkip', 'Rayquaza', 'Deoxys', 'Chimecho']) console.log(' ', sp(n));
for (const id of [1, 33, 53, 89, 354]) { const m = D.moves[id]; console.log('  move', id, m && JSON.stringify(m)); }
console.log('  fire vs grass', G.effectiveness(D, 10, [12]), 'normal vs ghost', G.effectiveness(D, 0, [7]), 'items', D.items.slice(1, 6).join(', '), '...', D.items[D.items.length - 1]);
if (process.argv[3]) {
  const sav = new Uint8Array(fs.readFileSync(process.argv[3])); const S = G.parseSave(sav, D.game);
  console.log('save', sav.length, 'ok', S.ok, S.why || '', S.ok ? 'slot ' + S.slot.base.toString(16) + ' idx ' + S.slot.idx : '');
  if (S.ok) {
    const T = G.trainer(S); console.log('trainer', T.name, 'tid', T.tid, 'money', T.money, 'badges', T.badges.map(Number).join(''), `${T.hours}h${T.minutes}`);
    for (const m of G.party(S)) { G.derive(D, m); console.log('  party', m.bad ? 'BAD' : '', m.nickname, D.species[m.species].name, 'L' + m.level, 'hp', m.hp + '/' + m.stats[0], 'calc', m.calc.join('/'), 'stored', m.stats.join('/'), G.NATURES[m.nature], 'moves', m.moves.map((x) => D.moves[x] && D.moves[x].name).join(',')); }
    let n = 0, bad = 0; for (let b = 0; b < 14; b++) for (let i = 0; i < 30; i++) { const m = G.boxMon(S, b, i); if (m) { n++; if (m.bad) bad++; } }
    console.log('boxes', n, 'mons', bad, 'bad; box1', G.boxName(S, 0));
    for (let p = -1; p < G.LAYOUT[S.game].pockets.length; p++) { const P = G.pocket(S, p); console.log('  pocket', P.name, P.items.filter((x) => x.id).map((x) => (D.items[x.id] || '#' + x.id) + 'x' + x.qty).join(', ')); }
    const out = G.writeSave(S); console.log('rewrite identical', out.every((v, i) => v === sav[i]));
  }
}
