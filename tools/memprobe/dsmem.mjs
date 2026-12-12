// Peak-memory probe for the phone app's DS core (app/kestrel-core.js), run in Node.
//   node dsmem.mjs <kestrel-core.js> <game.nds> [save.sav] [playFrames=3600] [linkFrames=1800]
// Mirrors what the app holds: the whole game file in a JS buffer (Core.roms[0]), the wasm heap
// (grows, never shrinks, so each reading is the peak so far), rewind snapshots, a save state
// round trip, and DS link play (both consoles run on one phone, same game file shared).
import fs from 'fs'; import { createRequire } from 'module';
const require = createRequire(import.meta.url);
const [,, corePath, romPath, savPath, playS, linkS] = process.argv;
const PLAY = +(playS || 3600), LINK = +(linkS || 1800);
const MB = (n) => (n / 1048576).toFixed(0) + ' MB';
const KestrelCore = require(fs.realpathSync(corePath));
const m = await KestrelCore({ locateFile: (f) => fs.realpathSync(corePath).replace(/[^/]+$/, '') + f });
const rom = fs.readFileSync(romPath); // one copy, like the app (a Buffer is a Uint8Array)
m.kRomRead = (ctx, off, len, dst) => m.HEAPU8.set(rom.subarray(off, Math.min(off + len, rom.length)), dst);
const rows = [];
const mark = (phase) => {
  const u = process.memoryUsage();
  rows.push({ phase, wasm: m.HEAPU8.length, js: u.arrayBuffers, rss: u.rss, peakRss: process.resourceUsage().maxRSS * 1024 });
};
if (!m._k_load_nds(rom.length, 0)) { console.log('load failed'); process.exit(1); }
if (savPath && savPath !== '-') { const d = fs.readFileSync(savPath); m.HEAPU8.set(d, m._k_alloc(d.length)); m._k_save_set(d.length); }
m._k_nds_rtc(1765400000);
const run = (n, keysAt) => { for (let f = 0; f < n; f++) { m._k_set_keys(keysAt ? keysAt(f) : 0); m._k_run_frame(); m._k_audio_clear(); } };
run(60); mark('startup (1 s)');
// play: mash A/Start through the title, then walk about (rewind snapshots fill up meanwhile)
run(PLAY, (f) => (f % 40 < 4 ? (f < 1800 ? 1 | (f % 160 < 4 ? 8 : 0) : (64 << ((f >> 7) & 3)) & 0xF0) : 0));
mark(`play (${(PLAY / 60).toFixed(0)} s, rewind full)`);
const p = m._k_state_get(); const n = m._k_out_len(); const state = m.HEAPU8.slice(p, p + n);
m.HEAPU8.set(state, m._k_alloc(n)); const ok = m._k_state_set(n);
run(60); mark(`save state ${MB(n)} saved + loaded (${ok ? 'ok' : 'FAILED'})`);
// link play: both consoles on this phone from the two players' states (here: the same state twice)
const q = m._k_alloc(n * 2); m.HEAPU8.set(state, q); m.HEAPU8.set(state, q + n);
const r = m._k_dsnp_begin(0, n, n, rom.length, 0, 1765400000);
for (let f = 0; f < LINK; f++) { m._k_dsnp_frame(f % 40 < 4 ? 1 : 0, f % 50 < 4 ? 1 : 0); m._k_audio_clear(); }
mark(`link play (${(LINK / 60).toFixed(0)} s, 2 consoles, begin=${r})`);
m._k_dsnp_end(); run(60); mark('after link ends');
console.log(`DS memory probe: game file ${MB(rom.length)} held in JS`);
console.log('phase | wasm heap | JS buffers | process RSS | peak RSS');
for (const x of rows) console.log(`${x.phase} | ${MB(x.wasm)} | ${MB(x.js)} | ${MB(x.rss)} | ${MB(x.peakRss)}`);
