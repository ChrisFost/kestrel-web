// Kestrel 3DS worker: runs the 3DS core off the main thread so the buttons stay responsive.
// The game file never leaves the phone: it is read here, in pieces, from the File/Blob the page hands over
// (or from the app's private storage, OPFS). Keys stay in memory; the save folder is sent back to the page,
// which keeps it in IndexedDB.
/* global Kestrel3DS, Kestrel3DSMT, FileReaderSync */
// Threaded core (drawing split over the phone's cores) when the page is cross-origin isolated (sw.js adds the
// headers), else the one-thread core. If the threaded one can't start (memory, old Safari), fall back.
const CAN_MT = self.crossOriginIsolated === true && typeof SharedArrayBuffer !== 'undefined' && !self.name.includes('nomt');
async function makeCore() {
  if (CAN_MT) {
    try { importScripts('kestrel-3ds-mt.js'); return { M: await Kestrel3DSMT({ locateFile: (f) => f, mainScriptUrlOrBlob: 'kestrel-3ds-mt.js' }), mt: true }; }
    catch (e) { postMessage({ t: 'note', msg: 'threads off: ' + (e && e.message || e) }); }
  }
  importScripts('kestrel-3ds.js');
  return { M: await Kestrel3DS({ locateFile: (f) => f }), mt: false };
}
// views of the core's memory (it can grow, and with threads the old views go stale)
let H8 = null, H16 = null, H32 = null;
function heap() {
  const b = M.wasmMemory ? M.wasmMemory.buffer : M.HEAPU8.buffer;
  if (!H8 || H8.buffer !== b) { H8 = new Uint8Array(b); H16 = new Int16Array(b); H32 = new Uint32Array(b); }
}

let M = null, MT = false, file = null, parts = null, partSize = 0, reader = null, running = false, keys = 0, touch = 0, tx = 0, ty = 0;
let frames = 0, fpsT = 0, fpsN = 0, fps = 0, nextT = 0, saveT = 0, emuSum = 0, emuMax = 0;
const FRAME_MS = 1000 / 59.83;
const hashes = new Map(), stamps = new Map();

// ---- game file reads with a small block cache (RomFS reads are many and small)
const BLOCK = 256 * 1024, MAX_BLOCKS = 256; // 64 MB
const cache = new Map();
function block(i) {
  let b = cache.get(i);
  if (b) { cache.delete(i); cache.set(i, b); return b; }
  b = rawRead(i * BLOCK, BLOCK);
  cache.set(i, b);
  if (cache.size > MAX_BLOCKS) cache.delete(cache.keys().next().value);
  return b;
}
// the game is one File/Blob, or pieces of partSize bytes each (kept in the app's storage)
let total = 0;
function rawRead(off, n) {
  n = Math.min(n, total - off);
  if (n <= 0) return new Uint8Array(0);
  if (!parts) return new Uint8Array(reader.readAsArrayBuffer(file.slice(off, off + n)));
  const out = new Uint8Array(n); let done = 0;
  while (done < n) {
    const p = off + done, i = Math.floor(p / partSize), o = p - i * partSize, k = Math.min(n - done, partSize - o);
    out.set(new Uint8Array(reader.readAsArrayBuffer(parts[i].slice(o, o + k))), done); done += k;
  }
  return out;
}
function read(off, n, dst) {
  if (off >= total) return 0;
  n = Math.min(n, total - off);
  let done = 0;
  if (n >= 4 * BLOCK) { // big reads (code, large files) skip the cache
    const u8 = rawRead(off, n);
    heap(); H8.set(u8, dst); return u8.length;
  }
  heap();
  while (done < n) {
    const p = off + done, bi = Math.floor(p / BLOCK), b = block(bi), o = p - bi * BLOCK;
    const k = Math.min(n - done, b.length - o);
    if (k <= 0) break;
    H8.set(b.subarray(o, o + k), dst + done); done += k;
  }
  return done;
}

// ---- save folder (memory file system) <-> page
function walk(dir, out) {
  for (const name of M.FS.readdir(dir)) {
    if (name === '.' || name === '..') continue;
    const p = dir + '/' + name, st = M.FS.stat(p);
    if (M.FS.isDir(st.mode)) walk(p, out); else out.push(p);
  }
  return out;
}
function fnv(u8) { let h = 0x811c9dc5; for (let i = 0; i < u8.length; i++) { h ^= u8[i]; h = Math.imul(h, 0x01000193); } return h >>> 0; }
function syncSaves(force) {
  const changed = [];
  for (const p of walk('/user', [])) {
    const st = M.FS.stat(p), stamp = +st.mtime + ':' + st.size;
    if (!force && stamps.get(p) === stamp) continue; // unchanged since last look: skip reading and hashing it
    if (Date.now() - st.mtime > 3000) stamps.set(p, stamp); else stamps.delete(p); // fresh writes: look again next time
    const d = M.FS.readFile(p), h = fnv(d) ^ d.length;
    if (force || hashes.get(p) !== h) { hashes.set(p, h); changed.push({ p, d: d.slice().buffer }); }
  }
  if (changed.length) postMessage({ t: 'save', files: changed }, changed.map((f) => f.d));
}
function mkdirs(p) { let cur = ''; for (const part of p.split('/').slice(1, -1)) { cur += '/' + part; try { M.FS.mkdir(cur); } catch (e) { /* exists */ } } }

// ---- frame skip: when a frame takes longer than the 3DS allows, draw only every 2nd (then 3rd) game frame.
// Steps back down when there is plenty of time to spare. Off when the player turns it off in Settings.
let skipOn = true, skip = 0, msAvg = 0, skipT = 0;
function autoSkip(ms) {
  msAvg = msAvg ? msAvg * 0.95 + ms * 0.05 : ms;
  const now = performance.now();
  if (!skipOn) { if (skip) { skip = 0; M._k3_set_skip(0); } return; }
  if (now - skipT < 2000) return;
  let want = skip;
  if (msAvg > FRAME_MS * 0.97 && skip < 2) want = skip + 1;
  else if (skip > 0 && msAvg < FRAME_MS * 0.45) want = skip - 1;
  if (want !== skip) { skip = want; M._k3_set_skip(skip); skipT = now; msAvg = 0; }
}

// ---- main loop: one frame per tick at the 3DS rate, as fast as possible when behind
const ch = new MessageChannel();
ch.port1.onmessage = tick;
function schedule() {
  const wait = nextT - performance.now();
  if (wait > 1) setTimeout(tick, wait); else ch.port2.postMessage(0);
}
function tick() {
  if (!running) return;
  const now = performance.now();
  if (now < nextT - 1) { schedule(); return; }
  nextT = Math.max(nextT + FRAME_MS, now - FRAME_MS * 2);
  const t0 = performance.now();
  const ok = M._k3_frame(keys, touch, tx, ty);
  const ems = performance.now() - t0;
  autoSkip(ems);
  frames++; fpsN++; emuSum += ems; if (ems > emuMax) emuMax = ems;
  let st = null;
  if (now - fpsT > 1000) {
    fps = fpsN * 1000 / (now - fpsT);
    // one line of numbers a second for the speed log (Settings): emulation time per frame, skip level, memory
    st = { fps, emuAvg: emuSum / fpsN, emuMax, skip, threads: M._k3_threads(), mt: MT, heapMB: M.HEAPU8.length / 1048576 };
    fpsT = now; fpsN = 0; emuSum = 0; emuMax = 0;
  }
  const p = M._k3_frame_rgba() >> 2; heap();
  const px = H32.slice(p, p + 400 * 480);
  const al = M._k3_audio_len(), a = al ? H16.slice(M._k3_audio() >> 1, (M._k3_audio() >> 1) + al) : null;
  M._k3_audio_clear();
  postMessage({ t: 'frame', px: px.buffer, audio: a ? a.buffer : null, fps, threads: M._k3_threads(), skip, st }, a ? [px.buffer, a.buffer] : [px.buffer]);
  if (now - saveT > 2000) { saveT = now; try { syncSaves(false); } catch (e) { /* ignore */ } }
  if (!ok) { running = false; syncSaves(false); postMessage({ t: 'stopped', reason: M.UTF8ToString(M._k3_stop_reason()) }); return; }
  schedule();
}

// ---- copy the game into the app's private storage (OPFS). Only the game itself is kept: partition 0 of a .3ds
// (the e-manual, update data and the empty padding are left out), in pieces of 256 MB (big single files and big
// offsets are where phones fail). Errors are reported with the step and position, so they can be fixed.
let PART = 256 << 20;
function gameRange(src) {
  const head = new Uint8Array(new FileReaderSync().readAsArrayBuffer(src.slice(0, 0x200)));
  if (head[0x100] === 0x4E && head[0x101] === 0x43 && head[0x102] === 0x53 && head[0x103] === 0x44) { // NCSD: partition 0
    const dv = new DataView(head.buffer), o = dv.getUint32(0x120, true) * 0x200, n = dv.getUint32(0x124, true) * 0x200;
    if (n > 0x4000 && o + n <= src.size) return [o, n];
  }
  return [0, src.size];
}
async function copyToOpfs(src, name) {
  const [start, size] = gameRange(src);
  const nparts = Math.ceil(size / PART);
  const root = await navigator.storage.getDirectory();
  const rd = new FileReaderSync(), CH = 8 << 20;
  let step = 'start', at = 0;
  try {
    for (let i = 0; i < nparts; i++) {
      step = 'create piece ' + i;
      const fh = await root.getFileHandle(name + '.' + i, { create: true });
      step = 'open piece ' + i;
      const h = await fh.createSyncAccessHandle();
      try {
        h.truncate(0);
        const plen = Math.min(PART, size - i * PART);
        for (let o = 0; o < plen; o += CH) {
          at = i * PART + o; step = 'read';
          const buf = new Uint8Array(rd.readAsArrayBuffer(src.slice(start + at, start + at + Math.min(CH, plen - o))));
          step = 'write';
          const w = h.write(buf, { at: o });
          if (w !== buf.length) throw new Error('wrote ' + w + ' of ' + buf.length + ' bytes (storage full?)');
          if ((at / CH) % 8 === 0) postMessage({ t: 'copy', done: at, size });
        }
        step = 'flush'; h.flush();
      } finally { h.close(); }
    }
  } catch (err) {
    for (let i = 0; i < nparts; i++) { try { await root.removeEntry(name + '.' + i); } catch (_) { /* not there */ } }
    postMessage({ t: 'copyfail', msg: (err && (err.name + ': ' + err.message)) || String(err), step, at, size });
    return;
  }
  postMessage({ t: 'copied', size, parts: nparts, partSize: PART });
}

onmessage = async (e) => {
  const m = e.data;
  try {
    if (m.t === 'copy') { if (m.part) PART = m.part; await copyToOpfs(m.file, m.name); return; }
    if (m.t === 'start') {
      if (!M) ({ M, mt: MT } = await makeCore());
      file = m.file || null; parts = m.parts || null; partSize = m.partSize || 0; reader = new FileReaderSync(); cache.clear(); hashes.clear(); stamps.clear();
      total = parts ? m.size : file.size;
      M.k3Read = read;
      try { M.FS.mkdir('/user'); } catch (_) { /* exists */ }
      for (const f of m.user || []) { mkdirs(f.p); M.FS.writeFile(f.p, new Uint8Array(f.d)); hashes.set(f.p, fnv(new Uint8Array(f.d)) ^ f.d.byteLength); }
      M.FS.writeFile('/keys.txt', m.keys || '');
      if (!M._k3_load(M.stringToNewUTF8('js:game'), M.stringToNewUTF8('/keys.txt'), M.stringToNewUTF8('/user'), m.rtc || 0)) {
        postMessage({ t: 'error', msg: M.UTF8ToString(M._k3_error()) }); return;
      }
      M.FS.writeFile('/keys.txt', ''); // keys only needed while loading
      postMessage({ t: 'ready', title: M._k3_title_id() });
      skipOn = m.skip !== false; skip = 0; msAvg = 0; skipT = performance.now();
      running = true; nextT = performance.now(); fpsT = nextT; saveT = nextT; emuSum = 0; emuMax = 0; fpsN = 0; tick();
    } else if (m.t === 'skip') { skipOn = !!m.on; }
    else if (m.t === 'input') { keys = m.k; touch = m.touch; tx = m.x; ty = m.y; }
    else if (m.t === 'pause') { running = false; syncSaves(false); }
    else if (m.t === 'resume') { if (!running && M) { running = true; nextT = performance.now(); fpsT = nextT; fpsN = 0; emuSum = 0; emuMax = 0; tick(); } }
    else if (m.t === 'quit') { running = false; if (M) { syncSaves(false); M._k3_close(); } postMessage({ t: 'closed' }); }
  } catch (err) { postMessage({ t: 'error', msg: String(err && err.message || err) }); }
};
