// plays many AI-vs-AI Gen 3 battles to shake out crashes and stuck loops
const G = require('../../app/editor/gen3.js');
global.Gen3 = G;
const B = require('../../app/editor/gen3battle.js');
const D = G.readRom(new Uint8Array(require('fs').readFileSync('/tmp/g3/fake-emerald.gba')));
let wins = [0, 0], turns = 0, msgs = new Map();
for (let s = 1; s <= 300; s++) {
  const lv = 5 + (s * 7) % 95;
  const t0 = B.randomTeam(D, 6, lv, s * 2 + 1, { legends: s % 5 === 0 }).map((m) => G.derive(D, m) && m);
  const t1 = B.randomTeam(D, 6, lv, s * 2 + 2).map((m) => G.derive(D, m) && m);
  const b = new B.Battle(D, [t0, t1], { seed: s, names: ['You', 'Foe'] });
  let n = 0;
  while (b.over < 0 && n++ < 400) b.play(b.ai(0), b.ai(1));
  if (b.over < 0) { console.log('STUCK seed', s, b.log.slice(-8).map((l) => l.t)); process.exitCode = 1; break; }
  wins[b.over]++; turns += b.turn;
  for (const l of b.log) if (/no effect in this simulator|no lasting/.test(l.t)) { const k = l.t.replace(/ has no.*| was affected by /, '|'); msgs.set(k, (msgs.get(k) || 0) + 1); }
  if (s === 7) console.log(b.log.slice(0, 40).map((l) => l.t).join('\n'));
}
console.log('wins', wins, 'avg turns', (turns / 300).toFixed(1));
console.log('unsupported (top):', [...msgs.entries()].sort((a, b) => b[1] - a[1]).slice(0, 15).map(([k, v]) => k + ' x' + v).join(', '));
