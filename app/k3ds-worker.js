// Kestrel 3DS worker: runs the 3DS core off the main thread so the buttons stay responsive.
// The game file never leaves the phone: it is read here, in pieces, from the File/Blob the page hands over
// (or from the app's private storage, OPFS). Keys stay in memory; the save folder is sent back to the page,
// which keeps it in IndexedDB.
/* global Kestrel3DS, FileReaderSync */
importScripts('kestrel-3ds.js');

let M = null, file = null, reader = null, running = false, keys = 0, touch = 0, tx = 0, ty = 0;
let frames = 0, fpsT = 0, fpsN = 0, fps = 0, nextT = 0, saveT = 0;
const FRAME_MS = 1000 / 59.83;
const hashes = new Map();

// ---- game file reads with a small block cache (RomFS reads are many and small)
const BLOCK = 256 * 1024, MAX_BLOCKS = 256; // 64 MB
const cache = new Map();
function block(i) {
  let b = cache.get(i);
  if (b) { cache.delete(i); cache.set(i, b); return b; }
  const off = i * BLOCK;
  b = new Uint8Array(reader.readAsArrayBuffer(file.slice(off, Math.min(file.size, off + BLOCK))));
  cache.set(i, b);
  if (cache.size > MAX_BLOCKS) cache.delete(cache.keys().next().value);
  return b;
}
function read(off, n, dst) {
  if (off >= file.size) return 0;
  n = Math.min(n, file.size - off);
  let done = 0;
  if (n >= 4 * BLOCK) { // big reads (code, large files) skip the cache
    const ab = reader.readAsArrayBuffer(file.slice(off, off + n));
    M.HEAPU8.set(new Uint8Array(ab), dst); return ab.byteLength;
  }
  while (done < n) {
    const p = off + done, bi = Math.floor(p / BLOCK), b = block(bi), o = p - bi * BLOCK;
    const k = Math.min(n - done, b.length - o);
    if (k <= 0) break;
    M.HEAPU8.set(b.subarray(o, o + k), dst + done); done += k;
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
    const d = M.FS.readFile(p), h = fnv(d) ^ d.length;
    if (force || hashes.get(p) !== h) { hashes.set(p, h); changed.push({ p, d: d.slice().buffer }); }
  }
  if (changed.length) postMessage({ t: 'save', files: changed }, changed.map((f) => f.d));
}
function mkdirs(p) { let cur = ''; for (const part of p.split('/').slice(1, -1)) { cur += '/' + part; try { M.FS.mkdir(cur); } catch (e) { /* exists */ } } }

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
  const ok = M._k3_frame(keys, touch, tx, ty);
  frames++; fpsN++;
  if (now - fpsT > 1000) { fps = fpsN * 1000 / (now - fpsT); fpsT = now; fpsN = 0; }
  const p = M._k3_frame_rgba() >> 2, px = M.HEAPU32.slice(p, p + 400 * 480);
  const al = M._k3_audio_len(), a = al ? M.HEAP16.slice(M._k3_audio() >> 1, (M._k3_audio() >> 1) + al) : null;
  M._k3_audio_clear();
  postMessage({ t: 'frame', px: px.buffer, audio: a ? a.buffer : null, fps }, a ? [px.buffer, a.buffer] : [px.buffer]);
  if (now - saveT > 2000) { saveT = now; try { syncSaves(false); } catch (e) { /* ignore */ } }
  if (!ok) { running = false; syncSaves(false); postMessage({ t: 'stopped', reason: M.UTF8ToString(M._k3_stop_reason()) }); return; }
  schedule();
}

// ---- copy the game into the app's private storage (OPFS), trimmed to the used size
async function copyToOpfs(src, name) {
  const head = new Uint8Array(new FileReaderSync().readAsArrayBuffer(src.slice(0, 0x200)));
  let size = src.size;
  if (head[0x100] === 0x4E && head[0x101] === 0x43 && head[0x102] === 0x53 && head[0x103] === 0x44) { // NCSD: end of the last partition
    const dv = new DataView(head.buffer); let end = 0;
    for (let i = 0; i < 8; i++) { const o = dv.getUint32(0x120 + i * 8, true), s = dv.getUint32(0x124 + i * 8, true); if (s) end = Math.max(end, (o + s) * 0x200); }
    if (end > 0x4000 && end <= size) size = end;
  }
  const root = await navigator.storage.getDirectory();
  const fh = await root.getFileHandle(name, { create: true });
  const h = await fh.createSyncAccessHandle();
  try {
    h.truncate(0);
    const rd = new FileReaderSync(), CH = 8 << 20;
    for (let off = 0; off < size; off += CH) {
      const buf = new Uint8Array(rd.readAsArrayBuffer(src.slice(off, Math.min(size, off + CH))));
      h.write(buf, { at: off });
      if ((off / CH) % 8 === 0) postMessage({ t: 'copy', done: off, size });
    }
    h.flush();
  } finally { h.close(); }
  postMessage({ t: 'copied', size });
}

onmessage = async (e) => {
  const m = e.data;
  try {
    if (m.t === 'copy') { await copyToOpfs(m.file, m.name); return; }
    if (m.t === 'start') {
      if (!M) M = await Kestrel3DS({ locateFile: (f) => f });
      file = m.file; reader = new FileReaderSync(); cache.clear(); hashes.clear();
      M.k3Read = read;
      try { M.FS.mkdir('/user'); } catch (_) { /* exists */ }
      for (const f of m.user || []) { mkdirs(f.p); M.FS.writeFile(f.p, new Uint8Array(f.d)); hashes.set(f.p, fnv(new Uint8Array(f.d)) ^ f.d.byteLength); }
      M.FS.writeFile('/keys.txt', m.keys || '');
      if (!M._k3_load(M.stringToNewUTF8('js:game'), M.stringToNewUTF8('/keys.txt'), M.stringToNewUTF8('/user'), m.rtc || 0)) {
        postMessage({ t: 'error', msg: M.UTF8ToString(M._k3_error()) }); return;
      }
      M.FS.writeFile('/keys.txt', ''); // keys only needed while loading
      postMessage({ t: 'ready', title: M._k3_title_id() });
      running = true; nextT = performance.now(); fpsT = nextT; saveT = nextT; tick();
    } else if (m.t === 'input') { keys = m.k; touch = m.touch; tx = m.x; ty = m.y; }
    else if (m.t === 'pause') { running = false; syncSaves(false); }
    else if (m.t === 'resume') { if (!running && M) { running = true; nextT = performance.now(); tick(); } }
    else if (m.t === 'quit') { running = false; if (M) { syncSaves(false); M._k3_close(); } postMessage({ t: 'closed' }); }
  } catch (err) { postMessage({ t: 'error', msg: String(err && err.message || err) }); }
};
