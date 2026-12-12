// Kestrel web app: library, player, touch controls, saves (IndexedDB), link cable relay.
'use strict';

const $ = (s) => document.querySelector(s);
const KEY = { A: 1, B: 2, SELECT: 4, START: 8, RIGHT: 16, LEFT: 32, UP: 64, DOWN: 128, R: 256, L: 512, X: 1024, Y: 2048 };
const FPS = 59.7275;

// ------------------------------------------------------------------ storage
const DB = {
  db: null,
  open() {
    return new Promise((res, rej) => {
      const r = indexedDB.open('kestrel', 1);
      r.onupgradeneeded = () => {
        const d = r.result;
        d.createObjectStore('games', { keyPath: 'id' });
        d.createObjectStore('roms');
        d.createObjectStore('saves');
        d.createObjectStore('states');
        d.createObjectStore('settings');
      };
      r.onsuccess = () => { this.db = r.result; res(); };
      r.onerror = () => rej(r.error);
    });
  },
  tx(store, mode, fn) {
    return new Promise((res, rej) => {
      const t = this.db.transaction(store, mode);
      const s = t.objectStore(store);
      const req = fn(s);
      t.oncomplete = () => res(req && req.result);
      t.onerror = () => rej(t.error);
    });
  },
  get(store, key) { return this.tx(store, 'readonly', (s) => s.get(key)); },
  put(store, val, key) { return this.tx(store, 'readwrite', (s) => key === undefined ? s.put(val) : s.put(val, key)); },
  del(store, key) { return this.tx(store, 'readwrite', (s) => s.delete(key)); },
  all(store) { return this.tx(store, 'readonly', (s) => s.getAll()); },
};
const setting = async (k, d) => { const v = await DB.get('settings', k); return v === undefined ? d : v; };
const setSetting = (k, v) => DB.put('settings', v, k);

// ------------------------------------------------------------------ player profiles (one per person, for every game)
// Like the human desk: pick or create who is playing when Kestrel opens; every game's save, save states and cheats
// then belong to that person. Storage keys: the first profile (key '') keeps the plain game id, so saves made before
// profiles existed stay with it; other profiles use '<game id>@<profile key>'. 3DS save folders add '3ds:' in front.
const Profiles = {
  _l: null,
  async list() { if (!this._l) this._l = await setting('players', null) || [{ name: '', key: '' }]; return this._l; },
  async save(l) { this._l = l; await setSetting('players', l); },
  async current() {
    const l = await this.list(); const k = await setting('player', '');
    return l.find((p) => p.key === k) || l[0];
  },
  async setCurrent(key) { await setSetting('player', key); },
  sk(g, key) { return key ? g.id + '@' + key : g.id; },
  async saveKey(g) { return this.sk(g, (await this.current()).key); },
  cleanName(n) { return String(n || '').replace(/[\\/:*?"<>|@]/g, '').trim().slice(0, 24); },
  async named(name) { const n = name.toLowerCase(); return (await this.list()).find((p) => p.name.toLowerCase() === n); },
  async add(name) {
    const l = await this.list(); const key = 'p' + Date.now().toString(36);
    l.push({ name, key }); await this.save(l); return key;
  },
  async rename(key, name) { const l = await this.list(); const p = l.find((x) => x.key === key); if (p) p.name = name; await this.save(l); },
  // everything one profile keeps for one game (toKey null + del = erase it)
  async moveGameData(g, fromKey, toKey, del) {
    const a = this.sk(g, fromKey), b = this.sk(g, toKey);
    const pairs = [['saves', a, b], ['saves', '3ds:' + a, '3ds:' + b], ['saves', a + ':before-edit', b + ':before-edit'], ['settings', 'cheats:' + a, 'cheats:' + b]];
    for (let s = 1; s <= 5; s++) pairs.push(['states', a + ':' + s, b + ':' + s]);
    for (const [store, x, y] of pairs) {
      const v = await DB.get(store, x); if (v === undefined) continue;
      let moved = toKey === null;
      if (!moved && (await DB.get(store, y)) === undefined) { await DB.put(store, v, y); moved = true; }
      if (del && moved) await DB.del(store, x);   // never drop something that could not be moved
    }
  },
  async remove(key) {
    let l = await this.list(); if (l.length <= 1) return false;
    for (const g of await DB.all('games')) await this.moveGameData(g, key, null, true);
    l = l.filter((x) => x.key !== key); await this.save(l);
    if ((await setting('player', '')) === key) await this.setCurrent(l[0].key);
    return true;
  },
  // v51: profiles used to be per game. Turn them into people: same name = same person; the first profile of every
  // game (its saves sit under the plain game id) becomes the first person. Nothing is deleted on the way.
  async migrate() {
    if ((await setting('players', null)) !== null) return;
    const l = [{ name: '', key: '' }];
    for (const g of await DB.all('games')) {
      const old = await setting('profiles:' + g.id, null); if (!old) continue;
      for (const p of old) {
        const nm = this.cleanName(p.name);
        if (!p.key) { if (!l[0].name && nm && nm !== 'Player 1') l[0].name = nm; continue; }
        let to = l.find((x) => nm && x.name.toLowerCase() === nm.toLowerCase());
        if (!to) { to = { name: nm || 'Player ' + (l.length + 1), key: l.some((x) => x.key === p.key) ? 'p' + Date.now().toString(36) + l.length : p.key }; l.push(to); }
        if (to.key !== p.key) await this.moveGameData(g, p.key, to.key, true);
      }
    }
    await this.save(l);
  },
};

// ------------------------------------------------------------------ helpers
async function sha1hex(buf) {
  const h = await crypto.subtle.digest('SHA-1', buf);
  return [...new Uint8Array(h)].map((b) => b.toString(16).padStart(2, '0')).join('');
}
function detectSystem(name, u8) {
  if (/\.(3ds|cci|cxi)$/i.test(name) || is3dsHeader(u8)) return '3ds';
  if (/\.nds$/i.test(name) || isNdsHeader(u8)) return 'nds';
  if (/\.gba$/i.test(name)) return 'gba';
  if (u8.length > 0xC0 && u8[0xB2] === 0x96 && u8.length >= 0x100000 && !(u8[0x104] === 0xCE && u8[0x105] === 0xED)) return 'gba';
  if (u8.length > 0x150) return (u8[0x143] & 0x80) ? 'gbc' : 'gb';
  return null;
}
// 3DS game image: NCSD or NCCH magic at 100h
function is3dsHeader(u8) { return u8.length > 0x104 && u8[0x100] === 0x4E && u8[0x101] === 0x43 && ((u8[0x102] === 0x53 && u8[0x103] === 0x44) || (u8[0x102] === 0x43 && u8[0x103] === 0x48)); }
// DS header: logo checksum CF56h at 15Ch
function isNdsHeader(u8) { return u8.length > 0x200 && u8[0x15C] === 0x56 && u8[0x15D] === 0xCF; }
function romTitle(sys, u8) {
  let t = '';
  const [a, b] = sys === 'nds' ? [0, 12] : sys === 'gba' ? [0xA0, 0xAC] : [0x134, 0x144];
  for (let i = a; i < b; i++) { const c = u8[i]; if (!c) break; if (c >= 32 && c < 127) t += String.fromCharCode(c); }
  return t.trim();
}
function gbRomKey(u8) {
  let t = '';
  for (let i = 0x134; i < 0x144; i++) { const c = u8[i]; if (!c) break; if (c >= 32 && c < 127) t += String.fromCharCode(c); }
  t = t.replace(/ +$/, '');
  return t + '-' + u8[0x14E].toString(16).padStart(2, '0') + u8[0x14F].toString(16).padStart(2, '0');
}
function niceName(file) { return file.replace(/\.(gba|gbc|gb|nds|3ds|cci|cxi|zip)$/i, '').replace(/[_]+/g, ' ').trim(); }
function toast(msg, ms = 1800) {
  const t = $('#toast'); t.textContent = msg; t.classList.remove('hidden');
  clearTimeout(toast.h); toast.h = setTimeout(() => t.classList.add('hidden'), ms);
}
async function shareOrDownload(bytes, filename) {
  const file = new File([bytes], filename, { type: 'application/octet-stream' });
  if (navigator.canShare && navigator.canShare({ files: [file] })) {
    try { await navigator.share({ files: [file], title: filename }); return; } catch (e) { if (e.name === 'AbortError') return; }
  }
  const a = document.createElement('a');
  a.href = URL.createObjectURL(file); a.download = filename; document.body.appendChild(a); a.click();
  setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 2000);
}
function pickFile(input) {
  return new Promise((res) => {
    input.value = '';
    input.onchange = () => res(input.files && input.files[0] ? input.files[0] : null);
    input.click();
  });
}

// ------------------------------------------------------------------ sheets
function openSheet(id) {
  document.querySelectorAll('.sheet').forEach((s) => s.classList.add('hidden'));
  $('#sheet-backdrop').classList.remove('hidden');
  $(id).classList.remove('hidden');
}
function closeSheets() {
  document.querySelectorAll('.sheet').forEach((s) => s.classList.add('hidden'));
  $('#sheet-backdrop').classList.add('hidden');
}
$('#sheet-backdrop').addEventListener('click', () => { closeSheets(); if (Player.game) Player.resume(); });

// ------------------------------------------------------------------ core
let Core = null;
async function loadCore() {
  if (Core) return Core;
  const m = await KestrelCore();
  // DS games are too big for wasm memory: the core reads pages from these JS buffers (ctx = index)
  const roms = [];
  m.kRomRead = (ctx, off, len, dst) => { const r = roms[ctx]; m.HEAPU8.set(r.subarray(off, Math.min(off + len, r.length)), dst); };
  Core = {
    m, roms,
    loadNds(romU8) { roms[0] = romU8; return m._k_load_nds(romU8.length, 0) === 1; },
    load(romU8, system, biosU8) {
      const total = romU8.length + (biosU8 ? biosU8.length : 0);
      const p = m._k_alloc(total);
      m.HEAPU8.set(romU8, p);
      if (biosU8) m.HEAPU8.set(biosU8, p + romU8.length);
      return m._k_load(romU8.length, system === 'gba' ? 2 : 1, biosU8 ? biosU8.length : 0) === 1;
    },
    bytesIn(u8) { const p = m._k_alloc(u8.length); m.HEAPU8.set(u8, p); return u8.length; },
    out(ptr) { const n = m._k_out_len(); return m.HEAPU8.slice(ptr, ptr + n); },
    save() { return this.out(m._k_save_get()); },
    setSave(u8) { m._k_save_set(this.bytesIn(u8)); },
    state() { return this.out(m._k_state_get()); },
    setState(u8) { return m._k_state_set(this.bytesIn(u8)) === 1; },
  };
  return Core;
}

// ------------------------------------------------------------------ audio
const Audio = {
  ctx: null, node: null, level: 0, enabled: true, ready: false,
  async init() {
    if (this.ctx) { if (this.ctx.state !== 'running') this.ctx.resume(); return; }
    const AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return;
    try {
      this.ctx = new AC({ latencyHint: 'interactive' });
      await this.ctx.audioWorklet.addModule('audio-worklet.js');
      this.node = new AudioWorkletNode(this.ctx, 'kestrel-audio', { outputChannelCount: [2] });
      this.node.port.onmessage = (e) => { this.level = e.data; };
      this.node.connect(this.ctx.destination);
      this.ready = true;
      if (this.ctx.state !== 'running') await this.ctx.resume();
    } catch (e) { console.warn('audio unavailable', e); }
  },
  rate() { return this.ctx ? this.ctx.sampleRate : 48000; },
  push(i16) {
    if (!this.ready || !this.enabled || !i16.length) return;
    const f = new Float32Array(i16.length);
    for (let i = 0; i < i16.length; i++) f[i] = i16[i] / 32768;
    this.node.port.postMessage(f, [f.buffer]);
    this.level += i16.length / 2;
  },
  clear() { if (this.node) this.node.port.postMessage('clear'); this.level = 0; },
};

// ------------------------------------------------------------------ touch controls
const Pad = {
  keys: 0, touchKeys: 0, kbKeys: 0, ff: false, click: false,
  // Which control is under a finger, from the controls' own boxes. (iPhones can leave the page shifted after the
  // keyboard was up, e.g. on a naming screen; then elementFromPoint answers for a spot higher up than the finger,
  // and every tap landed on the control above it.) Smallest box wins where boxes overlap.
  hit(x, y) {
    let best = null, area = Infinity;
    for (const el of document.querySelectorAll('#pad [data-key], #pad #btn-rew, #pad #btn-ff, #pad #dpad, #pad #stick')) {
      if (el.offsetParent === null) continue; // hidden
      const r = el.getBoundingClientRect();
      if (x < r.left || x > r.right || y < r.top || y > r.bottom) continue;
      const a = r.width * r.height;
      if (a < area) { area = a; best = el; }
    }
    return best;
  },
  init() {
    const pad = $('#pad');
    const update = (e) => {
      e.preventDefault();
      // D-pad / joystick: the finger that lands on it owns it until lifted, even if it rolls or slides off,
      // so a direction never jumps to another control or drops mid-walk
      for (const t of e.changedTouches || []) {
        if ((e.type === 'touchend' || e.type === 'touchcancel') && t.identifier === this.stickId) this.stickRelease();
        if (e.type === 'touchstart' && this.stickId === null) {
          const el = this.hit(t.clientX, t.clientY);
          if (el && el.closest(this.mode === 'dpad' ? '#dpad' : '#stick')) { this.stickId = t.identifier; this.stickDir = 0; }
        }
      }
      // a lost touchend (iOS can drop one) must not leave the control stuck to a finger that is gone
      if (this.stickId !== null && ![...e.touches].some((t) => t.identifier === this.stickId)) this.stickRelease();
      let k = 0; let ff = false; let rew = false;
      for (const t of e.touches) {
        if (t.identifier === this.stickId) { k |= this.stickMove(t); continue; }
        const el = this.hit(t.clientX, t.clientY);
        if (!el) continue;
        if (el.closest('#stick') || el.closest('#dpad')) continue; // a second finger on the direction control does nothing
        const b = el.closest('[data-key]');
        if (b) k |= +b.dataset.key;
        if (el.closest('#btn-rew')) rew = true;
      }
      if (k & ~this.touchKeys && this.click) this.tick();
      // tapping the game buttons puts the phone keyboard away (it covers the buttons)
      if (k && document.activeElement === $('#type-input')) $('#type-input').blur();
      this.touchKeys = k; this.rewind = rew;
      this.render();
    };
    for (const ev of ['touchstart', 'touchmove', 'touchend', 'touchcancel']) pad.addEventListener(ev, update, { passive: false });
    // FAST is a switch: tap once for fast forward, tap again for normal speed (hands stay free to play)
    pad.addEventListener('touchstart', (e) => {
      for (const t of e.changedTouches) { const el = this.hit(t.clientX, t.clientY); if (el && el.closest('#btn-ff')) { this.ffLatch = !this.ffLatch; toast(this.ffLatch ? 'Fast forward on (tap FAST again to stop)' : 'Normal speed', 1200); this.render(); } }
    }, { passive: false });
    $('#btn-ff').addEventListener('click', (e) => { if (e.pointerType === 'touch' || !e.detail) return; this.ffLatch = !this.ffLatch; this.render(); });
    // mouse (desktop testing)
    let mouseDown = false;
    const mouse = (e) => {
      if (e.type === 'mousedown') mouseDown = true;
      if (e.type === 'mouseup') mouseDown = false;
      const t = { identifier: 'mouse', clientX: e.clientX, clientY: e.clientY };
      const type = e.type === 'mousedown' ? 'touchstart' : e.type === 'mouseup' ? 'touchend' : 'touchmove';
      update({ preventDefault() {}, type, changedTouches: [t], touches: mouseDown ? [t] : [] });
    };
    pad.addEventListener('mousedown', mouse); window.addEventListener('mouseup', mouse); pad.addEventListener('mousemove', (e) => mouseDown && mouse(e));
    // keyboard
    const map = { ArrowRight: KEY.RIGHT, ArrowLeft: KEY.LEFT, ArrowUp: KEY.UP, ArrowDown: KEY.DOWN, x: KEY.A, z: KEY.B,
      a: KEY.L, s: KEY.R, Enter: KEY.START, Backspace: KEY.SELECT, Shift: KEY.SELECT, c: KEY.X, d: KEY.Y };
    window.addEventListener('keydown', (e) => { if (!Player.game) return;
      if (e.target && e.target.id !== 'type-input' && (e.target.tagName === 'INPUT' || e.target.tagName === 'TEXTAREA' || e.target.isContentEditable)) return; // text fields keep their own keys
      if (Player.naming && !e.key.startsWith('Arrow') && e.key !== 'Enter') { // typing a name: keys are letters, not buttons
        if (e.target.id === 'type-input' || e.ctrlKey || e.metaKey) return;
        if (e.key.length === 1) { Core.m._k_name_type(e.key.charCodeAt(0)); e.preventDefault(); return; }
        if (e.key === 'Backspace') { Core.m._k_name_back(); e.preventDefault(); return; }
        return;
      } if (map[e.key]) { this.kbKeys |= map[e.key]; e.preventDefault(); } if (e.key === 'Tab') { this.ff = true; e.preventDefault(); } if (e.key === 'r') this.rewind = true; if (e.key === 'g') Assist.toggleGuide(); this.render(); });
    window.addEventListener('keyup', (e) => { if (map[e.key]) this.kbKeys &= ~map[e.key]; if (e.key === 'Tab') this.ff = false; if (e.key === 'r') this.rewind = false; this.render(); });
    // gamepads
    window.addEventListener('gamepadconnected', () => toast('Controller connected'));
  },
  // ---- joystick
  mode: 'dpad', stickId: null, stickDir: 0,
  setMode(m) {
    this.mode = ['dpad', 'stick', 'stick8'].includes(m) ? m : 'dpad';
    $('#dpad').classList.toggle('hidden', this.mode !== 'dpad');
    $('#stick').classList.toggle('hidden', this.mode === 'dpad');
    this.stickRelease();
  },
  stickMove(t) {
    const stick = this.mode !== 'dpad';
    const st = $(stick ? '#stick' : '#dpad'), r = st.getBoundingClientRect();
    const R = r.width / 2;
    const dx = t.clientX - (r.left + R), dy = t.clientY - (r.top + R);
    const dist = Math.hypot(dx, dy);
    if (stick) {
      const max = R * 0.55; // knob travel
      const kx = dist > max ? dx * max / dist : dx, ky = dist > max ? dy * max / dist : dy;
      st.querySelector('.stick-knob').style.transform = `translate(${kx}px, ${ky}px)`;
      st.classList.add('held');
    }
    // dead zone: joystick 22% of the radius, D-pad 15%; a little less to keep going than to start
    const dead = R * (stick ? 0.22 : 0.15) * (this.stickDir ? 0.8 : 1);
    let dir = 0;
    if (dist > dead) {
      const ang = (Math.atan2(dy, dx) * 180 / Math.PI + 360) % 360; // 0 = right, 90 = down
      const near = (a, half) => Math.abs(((ang - a + 540) % 360) - 180) <= half;
      const dirs = [[0, KEY.RIGHT], [90, KEY.DOWN], [180, KEY.LEFT], [270, KEY.UP]];
      if (this.mode === 'stick8') {
        // 8 ways, diagonals get a narrow 30° wedge so straight lines stay easy
        for (const [a, key] of dirs) if (near(a, 37.5)) dir |= key;
        for (const [a, key] of [[45, KEY.RIGHT | KEY.DOWN], [135, KEY.DOWN | KEY.LEFT], [225, KEY.LEFT | KEY.UP], [315, KEY.UP | KEY.RIGHT]])
          if (near(a, 15)) dir = key;
      } else {
        // 4 ways, one direction at a time (90° wedges); keep the current one until the thumb is 10° past the 45° line
        const cur = dirs.find(([, key]) => key === this.stickDir);
        if (cur && near(cur[0], 55)) dir = cur[1];
        else for (const [a, key] of dirs) if (near(a, 45)) { dir = key; break; }
      }
    }
    this.stickDir = dir;
    if (stick) {
      st.classList.toggle('up', !!(dir & KEY.UP)); st.classList.toggle('down', !!(dir & KEY.DOWN));
      st.classList.toggle('left', !!(dir & KEY.LEFT)); st.classList.toggle('right', !!(dir & KEY.RIGHT));
    }
    return dir;
  },
  stickRelease() {
    this.stickId = null; this.stickDir = 0;
    const st = $('#stick'); if (!st) return;
    st.querySelector('.stick-knob').style.transform = '';
    st.classList.remove('held', 'up', 'down', 'left', 'right');
  },
  tick() {
    if (!Audio.ctx) return;
    const o = Audio.ctx.createOscillator(), g = Audio.ctx.createGain();
    o.frequency.value = 1400; g.gain.value = 0.04;
    o.connect(g); g.connect(Audio.ctx.destination); o.start(); o.stop(Audio.ctx.currentTime + 0.012);
  },
  poll() {
    let gk = 0;
    const pads = navigator.getGamepads ? navigator.getGamepads() : [];
    for (const gp of pads) {
      if (!gp) continue;
      const b = (i) => gp.buttons[i] && gp.buttons[i].pressed;
      // standard mapping, Nintendo layout: right face = A, bottom = B
      const ds = Player.game && Player.game.system === 'nds';
      if (b(1) || (b(3) && !ds)) gk |= KEY.A; if (b(0) || (b(2) && !ds)) gk |= KEY.B;
      if (ds && b(3)) gk |= KEY.X; if (ds && b(2)) gk |= KEY.Y;
      if (b(4)) gk |= KEY.L; if (b(5)) gk |= KEY.R; if (b(8)) gk |= KEY.SELECT; if (b(9)) gk |= KEY.START;
      if (b(12) || gp.axes[1] < -0.5) gk |= KEY.UP; if (b(13) || gp.axes[1] > 0.5) gk |= KEY.DOWN;
      if (b(14) || gp.axes[0] < -0.5) gk |= KEY.LEFT; if (b(15) || gp.axes[0] > 0.5) gk |= KEY.RIGHT;
      if (b(7)) this.ffPad = true; else this.ffPad = false;
    }
    this.keys = this.touchKeys | this.kbKeys | gk;
    return this.keys;
  },
  render() {
    const k = this.touchKeys | this.kbKeys;
    document.querySelectorAll('#pad [data-key]').forEach((b) => b.classList.toggle('on', !!(k & +b.dataset.key)));
    const d = $('#dpad');
    d.classList.toggle('up', !!(k & KEY.UP)); d.classList.toggle('down', !!(k & KEY.DOWN));
    d.classList.toggle('left', !!(k & KEY.LEFT)); d.classList.toggle('right', !!(k & KEY.RIGHT));
    $('#btn-ff').classList.toggle('on', !!(this.ff || this.ffLatch) && !Link.coreUp);
    $('#btn-rew').classList.toggle('on', !!this.rewind);
  },
};

const APP_VERSION = 'v57 (Dec 12)'; // shown in Settings and the Link sheet, so you can tell which version a phone runs
document.querySelectorAll('.app-ver').forEach((e) => { e.textContent = 'Kestrel ' + APP_VERSION; });
// A Home Screen app can stay open for days on an old version: check version.json and offer a one-tap update.
const Updater = {
  shown: false,
  num: (v) => parseInt(String(v).replace(/\D+/g, ' ').trim().split(' ')[0] || '0', 10),
  async check() {
    if (this.shown || document.hidden) return;
    try {
      const r = await fetch('version.json?t=' + Date.now(), { cache: 'no-store' }); if (!r.ok) return;
      const j = await r.json(); if (this.num(j.v) <= this.num(APP_VERSION)) return;
      this.shown = true;
      const b = document.createElement('div'); b.id = 'update-bar';
      b.style.cssText = 'position:fixed;left:8px;right:8px;top:calc(env(safe-area-inset-top) + 6px);z-index:9999;background:#3a6fd8;color:#fff;border-radius:10px;padding:10px 12px;display:flex;gap:10px;align-items:center;font:600 14px system-ui;box-shadow:0 4px 16px #0008';
      b.innerHTML = `<span style="flex:1">Kestrel ${String(j.v).replace(/[<>&]/g, '')} is ready (you have ${APP_VERSION.split(' ')[0]}).</span><button style="background:#fff;color:#1b3f8f;border:0;border-radius:8px;padding:6px 12px;font-weight:700">Update</button><button aria-label="Later" style="background:none;border:0;color:#fff;font-size:18px">×</button>`;
      b.children[1].onclick = async () => { try { await Player.flushSave(true); } catch (e) {} location.reload(); };
      b.children[2].onclick = () => b.remove();
      document.body.appendChild(b);
    } catch (e) {}
  },
};
document.addEventListener('visibilitychange', () => Updater.check());
setInterval(() => Updater.check(), 10 * 60 * 1000); setTimeout(() => Updater.check(), 4000);

// ------------------------------------------------------------------ link cable
// The relay only forwards messages to whoever is connected right now, and an iPhone drops the
// connection whenever Kestrel leaves the screen (a screenshot, another app, the screen locking).
// Link bytes sent during that gap used to be lost, and both games then waited forever (PLEASE
// WAIT!). So every message carries a number: the partner says which numbers it got, and after a
// reconnect each side sends again what the other missed. While the partner is away, this game
// pauses, so neither game gives up on the other.
// Frames: 1 = hello [id x4, last number received x4], 2 = data [number x4, ack x4, (type, byte) pairs],
//         3 = ack [ack x4], 4 = partner left the screen [0/1].
const LINK_ID = (() => { try { let v = localStorage.getItem('kestrel-link-id'); if (!v) { v = Array.from(crypto.getRandomValues(new Uint8Array(12)), (b) => b.toString(16).padStart(2, '0')).join(''); localStorage.setItem('kestrel-link-id', v); } return v; } catch (e) { return ''; } })();
const u32 = (a, i) => ((a[i] << 24) | (a[i + 1] << 16) | (a[i + 2] << 8) | a[i + 3]) >>> 0;
const put32 = (a, i, v) => { a[i] = v >>> 24; a[i + 1] = (v >>> 16) & 255; a[i + 2] = (v >>> 8) & 255; a[i + 3] = v & 255; };
const Link = {
  ws: null, host: false, up: false, code: '', coreUp: false, sid: 0, peerSid: 0, outSeq: 0, inSeq: 0, unacked: [], ackDirty: false, lastAck: 0, peerAway: false,
  status(msg) { $('#link-status').textContent = msg; this.badge && this.badge(); },
  async relayUrl() { return (await setting('relay', '')) || ''; },
  // partner was here and is gone for now (reconnecting): the game waits
  get away() { return !!(this.want && this.peerSid && !this.up); },
  async connect(host, code) {
    this.close();
    if (!code) code = Array.from(crypto.getRandomValues(new Uint8Array(6)), (b) => 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'[b % 32]).join(''); // 6 characters: about a billion codes, so nobody guesses yours
    code = code.toUpperCase().replace(/[^A-Z0-9]/g, '');
    if (code.length < 4) { this.status('Type the room code from the other phone.'); return; }
    this.want = { host, code, tries: 0 };
    this.sid = crypto.getRandomValues(new Uint32Array(1))[0] || 1; this.peerSid = 0; this.reset();
    this.open();
  },
  reset() { this.outSeq = 0; this.inSeq = 0; this.unacked = []; this.ackDirty = false; this.rx = 0; this.tx = 0; this.peer = null; this.hbuf = ''; this.peerAway = false; },
  setCore(up) { this.coreUp = up; if (Core) Core.m._k_link_state(up ? 1 : 0, this.host ? 1 : 0); },
  send(u8) { if (this.ws && this.ws.readyState === 1) this.ws.send(u8); },
  sendHello() { const f = new Uint8Array(9); f[0] = 1; put32(f, 1, this.sid); put32(f, 5, this.inSeq); this.send(f); },
  async open() {
    const w = this.want; if (!w) return;
    let base = await this.relayUrl() || window.KESTREL_RELAY || '';
    if (!base) { this.status('Set the link relay address in Settings first.'); return; }
    base = base.replace(/\/+$/, '');
    const { host, code } = w;
    this.code = code; this.host = host; this.lastErr = '';
    // id = this phone's link id: the relay keeps each seat for the phone that took it, so it can reconnect and nobody else can
    const ws = new WebSocket(`${base}/room/${encodeURIComponent(code)}?role=${host ? 'host' : 'join'}&id=${LINK_ID}`);
    ws.binaryType = 'arraybuffer';
    this.ws = ws;
    if (!this.peerSid) this.status(host ? `Your room code is ${code}. Tell the other player to type ${code} and tap Join. Keep Kestrel open while you wait.` : `Joining room ${code}…`);
    ws.onmessage = (e) => {
      if (typeof e.data === 'string') {
        let msg; try { msg = JSON.parse(e.data); } catch { return; }
        if (msg.type === 'peer' && msg.state === 'joined') { if (this.want) this.want.tries = 0; this.sendHello(); }
        else if (msg.type === 'peer' && msg.state === 'left') { this.up = false; this.status(`Room ${code}: the other player's Kestrel lost the connection (or left the screen). Your game waits for them to come back.`); }
        else if (msg.type === 'error') { this.lastErr = msg.message || 'Relay error'; this.status(this.lastErr); }
        return;
      }
      this.onFrame(new Uint8Array(e.data));
    };
    ws.onclose = () => {
      if (this.ws !== ws) return;
      this.up = false; this.ws = null; this.badge();
      const w2 = this.want;
      if (!w2) { this.status('Disconnected'); return; }
      // the host keeps its room by reconnecting; a joiner retries too, in case the host is reconnecting
      if (w2.tries++ < (host || this.peerSid ? 60 : 8)) {
        this.status(this.peerSid ? `Reconnecting room ${code}… (your game waits)` : host ? `Reconnecting room ${code}…` : (this.lastErr ? this.lastErr + ' Trying again…' : `Joining room ${code}… (retrying)`));
        if (!document.hidden) this.retry = setTimeout(() => this.open(), 2000);
      } else { const was = this.peerSid; this.want = null; this.peerSid = 0; this.setCore(false); this.status((this.lastErr || 'Disconnected.') + ' Tap ' + (host ? 'Create a room' : 'Join') + ' to try again.' + (was ? ' (Restart both games if one is stuck on PLEASE WAIT.)' : '')); }
    };
    ws.onerror = () => {};
  },
  onFrame(f) {
    if (!f.length) return;
    const k = f[0];
    if (k >= 64) { if (!this.legacyTold) { this.legacyTold = true; this.warn('The other phone runs an older Kestrel. On that phone: close Kestrel completely and open it again, until Settings shows ' + APP_VERSION.split(' ')[0] + '.'); } return; }
    if (k === 1 && f.length >= 9) {
      const id = u32(f, 1), got = u32(f, 5);
      if (id !== this.peerSid) {
        // a new partner (or the partner restarted Kestrel): start the link fresh on both sides
        const replied = !!this.peerSid || this.outSeq > 0;
        if (this.coreUp) this.setCore(false);
        NP.end();
        this.reset(); this.peerSid = id; this.up = true;
        this.setCore(true);
        this.sendHello(); // tell them who we are (they may not know us yet)
        this.onUp(replied);
      } else {
        const fresh = !this.up; this.up = true;
        this.unacked = this.unacked.filter((x) => x.seq > got);
        for (const x of this.unacked) this.send(x.data); // what the partner missed while away
        if (fresh) { this.sendHello(); this.status(`Connected again (room ${this.code}).`); toast('Link cable connected again'); }
      }
      this.badge(); return;
    }
    if (k === 4) { this.peerAway = !!f[1]; if (this.peerAway) toast("The other player left Kestrel's screen. Your game waits for them.", 3000); this.badge(); return; }
    if (k === 3 || k === 2) { const ack = u32(f, k === 3 ? 1 : 5); if (this.unacked.length && this.unacked[0].seq <= ack) this.unacked = this.unacked.filter((x) => x.seq > ack); }
    if (k !== 2 || f.length < 9) return;
    const seq = u32(f, 1);
    if (seq <= this.inSeq) return; // already had it
    if (seq !== this.inSeq + 1) { this.sendHello(); return; } // a gap: ask for a resend
    this.inSeq = seq; this.ackDirty = true;
    if (!Core) return;
    for (let i = 9; i + 1 < f.length; i += 2) {
      if (f[i] === 72) { this.hello(f[i + 1]); continue; } // 'H': partner's version/game note, not for the Game Boy
      if (f[i] === 78) { NP.onByte(f[i + 1]); continue; } // 'N': GBA link play stream
      this.rx++; Core.m._k_link_in(f[i], f[i + 1]);
    }
    if (Core.m._k_link_poll) { Core.m._k_link_poll(); this.pump(); } // answer now, not next frame
  },
  onUp() {
    this.status(`Connected (room ${this.code}). Talk to the Cable Club attendant. Starting a battle or trade takes a few seconds (PLEASE WAIT!). Keep Kestrel on screen on both phones until the battle or trade starts.`); toast('Link cable connected');
    const note = `${APP_VERSION.split(' ')[0]}|${Player.game ? Player.game.id.slice(0, 12) : ''}|${Player.game ? Player.game.name : ''}\n`;
    const out = new Uint8Array(note.length * 2); for (let i = 0; i < note.length; i++) { out[2 * i] = 72; out[2 * i + 1] = note.charCodeAt(i) & 0xFF; }
    this.queue(out);
    if (Player.game && (Player.game.system === 'gba' || Player.game.system === 'nds')) NP.start();
    clearTimeout(this.helloTimer);
    this.helloTimer = setTimeout(() => { if (this.up && !this.peer) this.warn('The other phone is running an older Kestrel. On that phone: close Kestrel completely and open it again (maybe twice), until Settings shows ' + APP_VERSION.split(' ')[0] + '.'); }, 5000);
  },
  hello(c) {
    if (c !== 10) { if (this.hbuf.length < 200) this.hbuf += String.fromCharCode(c); return; }
    const [ver, game, name] = this.hbuf.split('|'); this.hbuf = ''; this.peer = { ver, game, name };
    const mine = APP_VERSION.split(' ')[0], myGame = Player.game ? Player.game.id.slice(0, 12) : '';
    if (ver !== mine && ver !== 'pc') this.warn(`The other phone runs Kestrel ${ver}, this one ${mine}. Close and reopen Kestrel on the older one.`);
    else if (game && myGame && game !== myGame && !(Player.game && (Player.game.system === 'gba' || Player.game.system === 'nds'))) this.warn(`Different games: the other phone plays "${name}", this one "${Player.game.name}". Trading works best on the same version (both Kestrel Blue, or both Classic).`);
  },
  warn(msg) { this.status(msg); toast(msg, 7000); },
  // on-screen chip: LINKED (partner connected), WAITING (in a room, no partner yet), hidden = not linked
  badge() {
    const b = $('#link-badge'); const inRoom = !!this.want;
    b.classList.toggle('hidden', !this.up && !inRoom);
    b.classList.toggle('wait', !this.up && inRoom);
    b.textContent = this.up ? `LINKED ${this.code}` : this.away ? 'RECONNECTING ' + this.code : 'WAITING ' + (this.code || '');
    b.title = this.up ? `sent ${this.tx || 0} · received ${this.rx || 0}` : ''; // byte counts kept for troubleshooting (long-press/hover)
  },
  // a numbered data frame, kept until the partner says it arrived
  queue(pairs) {
    const f = new Uint8Array(9 + pairs.length); f[0] = 2; put32(f, 1, ++this.outSeq); put32(f, 5, this.inSeq); f.set(pairs, 9);
    this.unacked.push({ seq: this.outSeq, data: f }); this.ackDirty = false;
    if (this.unacked.length > 20000) this.unacked.shift();
    this.send(f);
  },
  pump() {
    if (!Core) return;
    const p = Core.m._k_link_out(), n = Core.m._k_out_len();
    if (n && this.coreUp) { this.queue(Core.m.HEAPU8.slice(p, p + n)); this.tx = (this.tx || 0) + n / 2; }
    const now = performance.now();
    if (this.ackDirty && now - this.lastAck > 40) { const f = new Uint8Array(5); f[0] = 3; put32(f, 1, this.inSeq); this.send(f); this.ackDirty = false; this.lastAck = now; }
  },
  close() { NP.end(); this.want = null; this.peerSid = 0; clearTimeout(this.retry); if (this.ws) { const w = this.ws; this.ws = null; w.close(); } this.up = false; this.setCore(false); this.badge(); },
};

// ------------------------------------------------------------------ GBA link play over the internet
// Both phones run BOTH linked GBAs from identical copies; only button presses travel (a few frames ahead,
// so the games never wait for each byte of the cable like a real wire would need). Each phone needs both
// games in its library (Kestrel never sends games); the copies of where each player is are sent once at the start.
const NP = {
  phase: '', me: 0, frame: 0, D: 5, local: new Map(), remote: new Map(), out: [], rx: null, rxLen: 0,
  myHello: null, peerHello: null, myState: null, peerState: null, hashes: new Map(), told: false,
  msg(kind, payload) {
    const h = new Uint8Array(5 + payload.length); h[0] = kind; put32(h, 1, payload.length); h.set(payload, 5);
    for (let o = 0; o < h.length; o += 4096) {
      const part = h.subarray(o, o + 4096), pairs = new Uint8Array(part.length * 2);
      for (let i = 0; i < part.length; i++) { pairs[2 * i] = 78; pairs[2 * i + 1] = part[i]; }
      Link.queue(pairs);
    }
  },
  onByte(b) {
    if (!this.rx) { this.rx = new Uint8Array(1 << 16); this.rxLen = 0; }
    if (this.rxLen === this.rx.length) { const n = new Uint8Array(this.rx.length * 2); n.set(this.rx); this.rx = n; }
    this.rx[this.rxLen++] = b;
    if (this.rxLen >= 5) {
      const len = u32(this.rx, 1);
      if (this.rxLen === 5 + len) { const kind = this.rx[0], body = this.rx.slice(5, 5 + len); this.rxLen = 0; if (this.rx.length > 1 << 20) this.rx = null; this.onMsg(kind, body); }
    }
  },
  get ds() { return !!(Player.game && Player.game.system === 'nds'); },
  async start() {
    if (!Core || !Player.game || (Player.game.system !== 'gba' && Player.game.system !== 'nds')) return;
    this.end();
    this.phase = 'sync'; this.peerHello = null; this.peerState = null; this.rx = null; this.told = false; this.myHello = null;
    Core.m._k_cheat_clear(); if (window.G3C) G3C.set([]); // the other phone runs your game without your cheats, so they are off while linked
    this.myState = Core.state();
    // a DS state is ~5 MB: send it compressed
    if (this.ds && window.CompressionStream) { try { this.myStateZ = new Uint8Array(await new Response(new Blob([this.myState]).stream().pipeThrough(new CompressionStream('deflate'))).arrayBuffer()); } catch (e) { this.myStateZ = null; } } else this.myStateZ = null;
    const T = Math.floor(Date.now() / 1000) - new Date().getTimezoneOffset() * 60;
    this.myHello = { v: APP_VERSION.split(' ')[0], sha: Player.game.id, name: Player.game.name, T, D: this.D, sys: Player.game.system, z: this.myStateZ ? 1 : 0 };
    this.msg(1, new TextEncoder().encode(JSON.stringify(this.myHello)));
    this.msg(2, this.myStateZ || this.myState);
    Link.status(`Connected (room ${Link.code}). Swapping where you both are in your games…`);
    this.tryBegin();
  },
  async onMsg(kind, body) {
    if (kind === 1) { try { this.peerHello = JSON.parse(new TextDecoder().decode(body)); } catch { return; } this.tryBegin(); }
    else if (kind === 2) {
      if (this.peerHello && this.peerHello.z) { try { body = new Uint8Array(await new Response(new Blob([body]).stream().pipeThrough(new DecompressionStream('deflate'))).arrayBuffer()); } catch (e) { Link.warn('Could not read the other phone\'s game state.'); return; } }
      this.peerState = body; this.tryBegin();
    }
    else if (kind === 3) {
      if (this.ds) { for (let i = 0; i + 7 < body.length; i += 8) this.remote.set(u32(body, i), u32(body, i + 4)); }
      else for (let i = 0; i + 5 < body.length; i += 6) this.remote.set(u32(body, i), body[i + 4] | body[i + 5] << 8);
    }
    else if (kind === 4) { const f = u32(body, 0), h = u32(body, 4); this.check(f, h, 'peer'); }
  },
  async tryBegin() {
    if (this.phase !== 'sync' || !this.peerHello || !this.peerState || !this.myState || !this.myHello) return;
    if (this.ds) return this.tryBeginDs();
    const peerRom = await DB.get('roms', this.peerHello.sha);
    if (!peerRom) { this.phase = ''; Link.warn(`To link, this phone also needs "${this.peerHello.name}" in its library (each phone runs both games). Add that game here, then join the room again.`); Cheats.apply(); return; }
    const myRom = await DB.get('roms', Player.game.id);
    const me = Link.host ? 0 : 1, T = Link.host ? this.myHello.T : this.peerHello.T;
    this.D = Math.max(this.myHello.D, this.peerHello.D || 5);
    const parts = [new Uint8Array(myRom), this.myState, new Uint8Array(peerRom), this.peerState];
    const p = Core.m._k_alloc(parts.reduce((a, x) => a + x.length, 0)); let o = 0;
    for (const x of parts) { Core.m.HEAPU8.set(x, p + o); o += x.length; }
    const r = Core.m._k_np_begin(me, parts[0].length, parts[1].length, parts[2].length, parts[3].length, T);
    if (r !== 1) { this.phase = ''; Link.warn('Could not start GBA link play (' + r + '). Leave the room on both phones and try again.'); return; }
    this.me = me; this.frame = 0; this.local.clear(); this.hashes.clear(); this.out = [];
    // the first D frames have no buttons from either side
    for (let f = 0; f < this.D; f++) this.local.set(f, 0);
    for (const [f, k] of this.local) this.queueInput(f, k);
    this.flush();
    this.phase = 'run';
    Link.status(`Linked with "${this.peerHello.name}" (room ${Link.code}). Go to the link/Cable Club spot in both games. Keep Kestrel on screen on both phones.`);
    toast('GBA link cable connected');
  },
  // DS: both consoles run on each phone (nds::LinkRunner); the peer's game file must be in this phone's library
  async tryBeginDs() {
    const ph = this.peerHello;
    if (ph.sys && ph.sys !== 'nds') { this.phase = ''; Link.warn('The other phone is playing a ' + ph.sys.toUpperCase() + ' game. Both phones need a DS game to link.'); return; }
    let ctx = 0, size = Core.roms[0].length;
    if (ph.sha !== Player.game.id) {
      const peerRom = await DB.get('roms', ph.sha);
      if (!peerRom) { this.phase = ''; Link.warn(`To link, this phone also needs "${ph.name}" in its library (each phone runs both games). Add that game here, then join the room again.`); Cheats.apply(); return; }
      try { Core.roms[1] = peerRom instanceof Blob ? new Uint8Array(await peerRom.arrayBuffer()) : new Uint8Array(peerRom); } catch (e) { this.phase = ''; Link.warn('Not enough memory on this phone for both games. Link with the same game file on both phones.'); return; }
      ctx = 1; size = Core.roms[1].length;
    }
    const me = Link.host ? 0 : 1, T = Link.host ? this.myHello.T : ph.T;
    this.D = Math.max(this.myHello.D, ph.D || 5);
    const p = Core.m._k_alloc(this.myState.length + this.peerState.length);
    Core.m.HEAPU8.set(this.myState, p); Core.m.HEAPU8.set(this.peerState, p + this.myState.length);
    const r = Core.m._k_dsnp_begin(me, this.myState.length, this.peerState.length, size, ctx, T);
    if (r !== 1) { this.phase = ''; Link.warn('Could not start DS link play (' + r + '). Leave the room on both phones and try again.'); return; }
    this.me = me; this.frame = 0; this.local.clear(); this.hashes.clear(); this.out = [];
    for (let f = 0; f < this.D; f++) this.local.set(f, 0);
    for (const [f, k] of this.local) this.queueInput(f, k);
    this.flush(); this.phase = 'run';
    Link.status(`Linked with "${ph.name}" (room ${Link.code}). In White 2: go to the Union Room (Pokémon Center, upstairs) in both games. Keep Kestrel on screen on both phones. The games may run slower while linked: this phone runs both.`);
    toast('DS wireless connected');
  },
  queueInput(f, k) { this.out.push(f, k); },
  flush() {
    if (!this.out.length) return;
    if (this.ds) {
      const b = new Uint8Array(this.out.length * 4); let o = 0;
      for (let i = 0; i < this.out.length; i += 2) { put32(b, o, this.out[i]); put32(b, o + 4, this.out[i + 1] >>> 0); o += 8; }
      this.out = []; this.msg(3, b); return;
    }
    const b = new Uint8Array(this.out.length * 3); let o = 0;
    for (let i = 0; i < this.out.length; i += 2) { put32(b, o, this.out[i]); b[o + 4] = this.out[i + 1] & 255; b[o + 5] = this.out[i + 1] >> 8; o += 6; }
    this.out = []; this.msg(3, b);
  },
  // run one linked frame if both players' buttons for it are here; false = waiting for the partner
  step(keys) {
    const f = this.frame, ahead = f + this.D;
    let inp = keys & 0x3FF;
    if (this.ds) { Core.m._k_set_keys(keys); inp = Core.m._k_ds_input() >>> 0; }
    if (!this.local.has(ahead)) { this.local.set(ahead, inp); this.queueInput(ahead, inp); }
    if (!this.remote.has(f)) return false;
    const mine = this.local.get(f), theirs = this.remote.get(f);
    this.local.delete(f); this.remote.delete(f);
    (this.ds ? Core.m._k_dsnp_frame : Core.m._k_np_frame)(this.me === 0 ? mine : theirs, this.me === 0 ? theirs : mine);
    this.frame++;
    if (this.frame % 120 === 0) { const h = (this.ds ? Core.m._k_dsnp_hash() : Core.m._k_np_hash()) >>> 0, b = new Uint8Array(8); put32(b, 0, this.frame); put32(b, 4, h); this.msg(4, b); this.check(this.frame, h, 'mine'); }
    return true;
  },
  check(f, h, who) {
    const e = this.hashes.get(f) || {}; e[who] = h >>> 0; this.hashes.set(f, e);
    if (e.mine !== undefined && e.peer !== undefined) {
      this.hashes.delete(f);
      if (e.mine !== e.peer && !this.told) { this.told = true; Link.warn('The two phones went out of sync. Leave the room on both phones (Disconnect), save in your games, and link again.'); }
    }
  },
  end() {
    if (this.phase && Core && Core.m._k_dsnp_active && Core.m._k_dsnp_active()) { Core.m._k_dsnp_end(); if (Core.roms) Core.roms.length = 1; Cheats.apply(); }
    else if (this.phase && Core && Core.m._k_np_active && Core.m._k_np_active()) { Core.m._k_np_end(); Cheats.apply(); }
    else if (this.phase === 'sync') Cheats.apply();
    this.phase = ''; this.remote.clear(); this.local.clear();
  },
};

// ------------------------------------------------------------------ cheats (GB/GBC)
const Cheats = {
  list: null, enabled: [],
  parse(text, key) {
    const out = { game: '', match: false, cheats: [] };
    for (const raw of text.split(/\r?\n/)) {
      const line = raw.trim();
      if (!line || line[0] === '#') continue;
      if (line.startsWith('game ')) out.game = line.slice(5);
      else if (line.startsWith('match ')) { if (line.slice(6) === key) out.match = true; }
      else if (line[0] === '[') {
        const rb = line.indexOf(']'), eq = line.indexOf(' = ');
        if (rb < 0 || eq < 0) continue;
        out.cheats.push({ cat: line.slice(1, rb), name: line.slice(rb + 2, eq), codes: line.slice(eq + 3).split(/\s+/).filter(Boolean) });
      }
    }
    return out;
  },
  async forGame(game) {
    this.list = null; this.enabled = [];
    const custom = await setting('cht:' + game.id, null);
    if (custom) { const l = this.parse(custom, game.romKey); l.match = true; this.list = l; }
    else {
      try {
        const idx = await (await fetch('cheats/index.json')).json();
        for (const f of idx) {
          const l = this.parse(await (await fetch('cheats/' + f)).text(), game.romKey);
          if (l.match) { this.list = l; break; }
        }
      } catch (e) { /* offline without cache */ }
    }
    this.enabled = await setting('cheats:' + await Profiles.saveKey(game), []);
    this.apply();
  },
  apply() {
    if (!Core) return;
    Core.m._k_cheat_clear();
    if (window.G3C) G3C.set([]);
    if (!this.list) return 0;
    let n = 0; const smart = []; this.bad = [];
    const gba = Player.game && Player.game.system === 'gba';
    for (const c of this.list.cheats) if (this.enabled.includes(c.name)) {
      if (c.smart) { smart.push(c.smart); n++; continue; }
      // GBA: the whole cheat in one call (GameShark / Action Replay codes need all their lines together)
      const parts = gba ? [c.codes.join(' ')] : this.codes(c.codes);
      let ok = true;
      for (const code of parts) { const p = Core.m.stringToNewUTF8(code); if (!Core.m._k_cheat_add(p)) ok = false; Core.m._free(p); }
      if (ok) n++; else this.bad.push(c.name);
    }
    if (smart.length && window.G3C) G3C.set(smart);
    return n;
  },
  // Gen 3 Pokémon: Kestrel's own quick cheats (they follow the moving save blocks)
  addGen3() {
    if (!window.G3C || !Player.game || Player.game.system !== 'gba' || !Assist.g3) return;
    if (!this.list) this.list = { game: Player.game.name, match: true, cheats: [] };
    const have = new Set(this.list.cheats.map((c) => c.name));
    this.list.cheats = [...G3C.list().filter((c) => !have.has(c.name)), ...this.list.cheats];
    this.apply();
  },
  // GBA CodeBreaker codes are written "82025BC4 03E7": put the two halves back together
  codes(list) {
    const out = [];
    for (let i = 0; i < list.length; i++) {
      if (/^[0-9a-f]{8}$/i.test(list[i]) && /^[0-9a-f]{4}$/i.test(list[i + 1] || '')) { out.push(list[i] + ' ' + list[i + 1]); i++; } else out.push(list[i]);
    }
    return out;
  },
  // "Add code": keeps the game's own list and adds the new line to this game's custom list
  async addCode(name, code) {
    const g = Player.game; if (!g || !code.trim()) return;
    code = code.trim().replace(/\s+/g, ' ');
    let ok = true, why = '';
    if (g.system === 'gba') { const p = Core.m.stringToNewUTF8(code); ok = !!Core.m._k_cheat_add(p); Core.m._free(p); why = Core.m.UTF8ToString(Core.m._k_cheat_error()); }
    else for (const c of this.codes(code.split(' '))) { const p = Core.m.stringToNewUTF8(c); if (!Core.m._k_cheat_add(p)) ok = false; Core.m._free(p); }
    this.apply();
    if (!ok) { alert(g.system === 'gba' ? 'Kestrel could not read that code' + (why ? ' (' + why + ')' : '') + '. It reads CodeBreaker (82025BC4 03E7), GameShark v1/v2 and Action Replay v3 / GameShark SP (8+8 digits, encrypted or not), and address:value (02025BC4:03E7). Paste all lines of one cheat together. If the guess is wrong, start with GS: , AR: , GSRAW: or ARRAW: .' : 'That does not look like a GameShark (8 digits) or Game Genie (6 or 9 digits) code.'); return; }
    name = (name.trim() || code).replace(/[\[\]=]/g, ' ');
    const cur = (await setting('cht:' + g.id, null)) || (this.list ? this.list.cheats.filter((c) => !c.smart).map((c) => `[${c.cat}] ${c.name} = ${c.codes.join(' ')}`).join('\n') : '');
    await setSetting('cht:' + g.id, cur + `\n[Mine] ${name} = ${code}`);
    await Cheats.forGame(g); this.addGen3();
    this.enabled = [...this.enabled, name]; await setSetting('cheats:' + Player.skey, this.enabled); this.apply();
    this.render(); toast('Added and turned on: ' + name);
  },
  render(filter = '') {
    const box = $('#cheat-list'); box.innerHTML = '';
    if (Assist.ok) {
      const words = filter.toLowerCase().split(/\s+/).filter(Boolean).map((w) => w.replace(/s$/, ''));
      const TL = Assist.g5 ? TOOLS5 : Assist.g3 ? TOOLS3 : TOOLS;
      for (const t of TL) {
        const hay = (t.name + ' ' + t.keys).toLowerCase();
        if (words.length && !words.every((w) => hay.includes(w))) continue;
        if (!words.length && t !== TL[0]) continue;
        const b = document.createElement('button'); b.className = 'tool-row';
        b.innerHTML = '<span>🛠</span><span></span><span class="cat">Tool</span>'; b.children[1].textContent = t.name;
        b.onclick = () => { closeSheets(); Editor.open(t.tab); };
        box.appendChild(b);
      }
    }
    if (!this.list) { box.insertAdjacentHTML('beforeend', '<p class="small">No cheat list for this game yet.</p>'); return; }
    for (const c of this.list.cheats) {
      if (filter) { const hay = (c.name + ' ' + c.cat).toLowerCase(); if (!filter.toLowerCase().split(/\s+/).filter(Boolean).every((w) => hay.includes(w.replace(/s$/, '')))) continue; }
      const l = document.createElement('label');
      const cb = document.createElement('input'); cb.type = 'checkbox'; cb.checked = this.enabled.includes(c.name);
      cb.onchange = async () => {
        this.enabled = cb.checked ? [...this.enabled, c.name] : this.enabled.filter((x) => x !== c.name);
        await setSetting('cheats:' + Player.skey, this.enabled);
        const n = this.apply(); toast(n ? `${n} cheat(s) on` : 'Cheats off');
      };
      const nm = document.createElement('span'); nm.textContent = c.name + ((this.bad || []).includes(c.name) ? '  ⚠ code not readable' : '') + (c.smart ? '  ✦' : '');
      const cat = document.createElement('span'); cat.className = 'cat'; cat.textContent = c.cat;
      l.append(cb, nm, cat); box.appendChild(l);
    }
  },
};

// ------------------------------------------------------------------ player
const Player = {
  game: null, running: false, raf: 0, last: 0, acc: 0, ctx2d: null, img: null, w: 160, h: 144,
  saveTimer: 0, slot: 1, naming: false, nameTick: 0, skey: '', profile: '', rewinding: false,
  thumb() { try { return $('#screen').toDataURL('image/png'); } catch (e) { return null; } },
  async start(game) {
    await Audio.init();
    if (game.system === '3ds') return P3.start(game);
    await loadCore();
    const rom = await DB.get('roms', game.id);
    if (!rom) { alert('This game file is missing. Remove it and add it again.'); return; }
    let bios = null;
    if (game.system === 'gba') { const b = await setting('gba-bios', null); if (b) bios = new Uint8Array(b); }
    if (game.system === 'nds') {
      toast('Loading ' + game.name + '…', 4000);
      let u8;
      try { u8 = rom instanceof Blob ? new Uint8Array(await rom.arrayBuffer()) : new Uint8Array(rom); }
      catch (e) { alert('This phone could not load the whole game into memory (' + (e.message || e) + '). Close other apps or Safari tabs and try again.'); return; }
      if (!Core.loadNds(u8)) { alert('Kestrel could not start this DS game.'); return; }
    } else if (!Core.load(new Uint8Array(rom instanceof Blob ? await rom.arrayBuffer() : rom), game.system, bios)) { alert('Kestrel could not start this file.'); return; }
    Core.m._k_set_rate(Audio.rate());
    this.skey = await Profiles.saveKey(game);
    this.profile = (await Profiles.current()).name;
    const sav = await DB.get('saves', this.skey);
    if (sav && Core.m._k_has_save()) Core.setSave(new Uint8Array(sav.data));
    this.game = game;
    game.played = Date.now(); await DB.put('games', game);
    this.w = Core.m._k_width(); this.h = Core.m._k_height();
    this.fps = game.system === 'nds' ? 59.8261 : FPS;
    this.dsShow = await setting('dsShow', 1); // landscape starts on the touch screen
    this.dsSkip = game.system === 'nds' && await setting('frameSkip', true);
    const cv = $('#screen'); cv.width = this.w; cv.height = this.h;
    const ovc = $('#overlay'); ovc.width = this.w * 4; ovc.height = this.h * 4; // same shape as the screen (GBA is 3:2, GB 10:9)
    this.ctx2d = cv.getContext('2d'); this.img = this.ctx2d.createImageData(this.w, this.h);
    document.body.classList.toggle('gba', game.system === 'gba' || game.system === 'nds');
    document.body.classList.toggle('nds', game.system === 'nds');
    document.querySelectorAll('.shoulder').forEach((b) => b.style.visibility = game.system === 'gba' || game.system === 'nds' ? 'visible' : 'hidden');
    // menu: the editor shows for Gen 1 and Gen 3 Pokémon (Assist.start decides); the battle simulator works from any game
    $('#library').classList.add('hidden'); $('#player').classList.remove('hidden');
    $('#menu-title').textContent = game.name;
    $('#play-title').textContent = game.name + (this.profile && this.profile !== 'Player 1' ? '  ·  ' + this.profile : '');
    this.layout();
    await Cheats.forGame(game);
    Assist.start();
    if (Link.coreUp) Core.m._k_link_state(1, Link.host ? 1 : 0);
    Audio.clear();
    this.resume();
    clearInterval(this.saveTimer);
    this.saveTimer = setInterval(() => this.flushSave(), 3000);
  },
  // DS: portrait shows both screens; landscape shows one big screen (⇅ or the small picture swaps them)
  dsSingle: false, dsShow: 0,
  blit() {
    if (!this.dsSingle) { this.ctx2d.putImageData(this.img, 0, 0); return; }
    if (this.game && this.game.system === '3ds') {
      // landscape: one screen big (upper 400x240, or the touch screen 320x240 at x 40), the other small
      const big = this.dsShow, cv = $('#screen'), bw = big ? 320 : 400;
      if (cv.width !== bw) { this.layout(); return; }
      this.ctx2d.putImageData(this.img, big ? -40 : 0, -240 * big, big ? 40 : 0, 240 * big, bw, 240);
      const pip = $('#pip'), pw = big ? 400 : 320;
      if (pip.width !== pw || pip.height !== 240) { pip.width = pw; pip.height = 240; pip.style.height = Math.round(136 * 240 / pw) + 'px'; }
      if (!this.pipCtx) this.pipCtx = pip.getContext('2d');
      this.pipCtx.putImageData(this.img, big ? 0 : -40, -240 * (1 - big), big ? 0 : 40, 240 * (1 - big), pw, 240);
      return;
    }
    this.ctx2d.putImageData(this.img, 0, -192 * this.dsShow, 0, 192 * this.dsShow, 256, 192);
    if (!this.pipCtx) this.pipCtx = $('#pip').getContext('2d');
    const pp = $('#pip'); if (pp.width !== 256 || pp.height !== 192) { pp.width = 256; pp.height = 192; pp.style.height = ''; }
    this.pipCtx.putImageData(this.img, 0, -192 * (1 - this.dsShow), 0, 192 * (1 - this.dsShow), 256, 192);
  },
  dsSwap(to) {
    this.dsShow = to === undefined ? 1 - this.dsShow : to;
    setSetting('dsShow', this.dsShow); this.blit();
  },
  layout() {
    const wrap = $('#screen-wrap'), cv = $('#screen');
    const land = window.matchMedia('(orientation: landscape) and (max-height: 600px)').matches;
    if (this.game && this.game.system === '3ds') {
      this.dsSingle = land; this.h = land ? 240 : 480; this.w = land && this.dsShow ? 320 : 400;
      if (cv.height !== this.h || cv.width !== this.w) { cv.width = this.w; cv.height = this.h; $('#overlay').width = this.w * 4; $('#overlay').height = this.h * 4; }
      $('#pip').classList.toggle('hidden', !land); $('#btn-swap').classList.toggle('hidden', !land);
      if (this.img) this.blit();
    } else if (this.game && this.game.system === 'nds') {
      this.dsSingle = land; this.h = land ? 192 : 384;
      if (cv.height !== this.h) { cv.height = this.h; $('#overlay').height = this.h * 4; }
      $('#pip').classList.toggle('hidden', !land); $('#btn-swap').classList.toggle('hidden', !land);
      if (this.img) this.blit();
    } else { $('#pip').classList.add('hidden'); $('#btn-swap').classList.add('hidden'); this.dsSingle = false; }
    const W = window.innerWidth, H = window.innerHeight;
    let maxW = W, maxH = land ? H : H * (Assist.ok ? 0.44 : 0.48);
    if (land) {
      // landscape: the screen sits between the two button columns and must never go under them
      const dir = $(Pad.mode === 'dpad' ? '#dpad' : '#stick').getBoundingClientRect(), face = $('.face').getBoundingClientRect();
      if (document.body.classList.contains('land-big')) maxW = W;
      else if (dir.width && face.width) maxW = Math.max(W * 0.4, W - 2 * Math.max(dir.right, W - face.left) - 12);
    } else if (this.w === 240) {
      // GBA portrait: the wide screen uses the full width; leave room for L/R and the buttons
      maxH = H * 0.42;
    } else if (this.h === 480) {
      // 3DS portrait: upper screen full width, touch screen under it
      maxH = Math.max(H * 0.5, H - (Assist.ok ? 390 : 330));
    } else if (this.h === 384) {
      // DS portrait: both screens stacked, as big as the buttons allow
      maxH = Math.max(H * 0.5, H - (Assist.ok ? 390 : 340));
    }
    let s = Math.min(maxW / this.w, maxH / this.h);
    if (s >= 2) s = Math.floor(s * 2) / 2; // crisp-ish
    cv.style.width = Math.floor(this.w * s) + 'px'; cv.style.height = Math.floor(this.h * s) + 'px';
    const ov = $('#overlay'); ov.style.width = cv.style.width; ov.style.height = cv.style.height;
    this.scale = s;
    wrap.style.height = land ? '' : Math.floor(this.h * s + 8) + 'px';
  },
  resume() {
    if (P3.on) { P3.resume(); return; }
    if (!this.game || this.running) return;
    this.running = true; this.last = performance.now(); this.acc = 0;
    if (Audio.ctx && Audio.ctx.state !== 'running') Audio.ctx.resume();
    const loop = (t) => {
      if (!this.running) return;
      this.raf = requestAnimationFrame(loop);
      let dt = Math.min(0.1, (t - this.last) / 1000); this.last = t;
      // While linked both games must run at real speed: a game on Fast (or rewinding) runs ahead of
      // its partner, gives up waiting for it and the battle splits into two different battles.
      const ff = (Pad.ff || Pad.ffPad || Pad.ffLatch) && !Link.coreUp;
      if ((Pad.ff || Pad.ffPad || Pad.ffLatch || Pad.rewind) && Link.coreUp && !this.linkSpeedTold) { this.linkSpeedTold = true; toast('Fast and Rewind are off while linked (both games must run at the same speed)', 3500); }
      if (!Link.coreUp) this.linkSpeedTold = false;
      if (Link.away) { this.acc = 0; return; } // partner reconnecting: hold the game so neither side gives up
      this.acc += dt * (this.fps || FPS) * (ff ? 4 : 1);
      // keep audio fed: nudge the frame count by the device buffer level
      if (!ff && Audio.ready && Audio.enabled) {
        const frames = Audio.level / (Audio.rate() / FPS);
        if (frames < 2) this.acc += 0.5; else if (frames > 7) this.acc -= 0.5;
      }
      let n = Math.min(Math.floor(this.acc), ff ? 10 : 3);
      this.acc -= Math.floor(this.acc);
      if ((this.rewinding || Pad.rewind) && !Link.coreUp) {
        if (n > 0) {
          const left = Core.m._k_rewind_step();
          Core.m._k_audio_clear(); Audio.clear();
          if (left < 0) toast('No more rewind history'); else if (left % 8 === 0) toast('Rewinding… ' + Math.round(left * 8 / 60) + ' s left', 700);
          const fp = Core.m._k_frame();
          this.img.data.set(Core.m.HEAPU8.subarray(fp, fp + this.w * this.h * 4));
          this.blit();
          Assist.tick(true);
        }
        return;
      }
      if (NP.phase === 'sync') { Link.pump(); return; } // GBA link starting: both games wait for each other's copy
      if (n > 0 && NP.phase === 'run') {
        const keys = Pad.poll(); let ran = 0;
        for (let i = 0; i < n; i++) { if (this.dsSkip) Core.m._k_skip_draw(i < n - 1 ? 1 : 0); if (!NP.step(keys)) break; ran++; }
        if (this.dsSkip) Core.m._k_skip_draw(0);
        NP.flush(); Link.pump();
        this.acc = Math.min(3, this.acc + (n - ran)); // frames we waited for come back once the partner's buttons arrive
        if (!ran) return; // waiting for the partner's buttons
      } else if (n > 0) {
        Core.m._k_set_keys(Pad.poll());
        for (let i = 0; i < n; i++) {
          if (this.dsSkip) Core.m._k_skip_draw(i < n - 1 ? 1 : 0); // DS running behind: only draw the last frame of the batch
          Core.m._k_run_frame();
          if (G3C.on.size) G3C.tick();
          Link.pump();
          if (Core.m._k_link_stalled && Core.m._k_link_stalled()) break; // waiting for the partner: one frame per screen frame, even on Fast (keeps link timeouts in real seconds)
        }
        if (this.dsSkip) Core.m._k_skip_draw(0);
      }
      if (n > 0) {
        const len = Core.m._k_audio_len();
        if (len) {
          if (!ff) { const p = Core.m._k_audio() >> 1; Audio.push(Core.m.HEAP16.subarray(p, p + len)); }
          Core.m._k_audio_clear();
        }
        if (++this.nameTick % 10 === 0) {
          const n = !!Core.m._k_name_active();
          if (n !== this.naming) { this.naming = n; $('#btn-type').classList.toggle('hidden', !n); if (!n) $('#type-input').blur(); else toast('Naming screen: B deletes a letter. The game only leaves this screen when you pick END (or press Start).', 4500); }
        }
        const fp = Core.m._k_frame();
        this.img.data.set(Core.m.HEAPU8.subarray(fp, fp + this.w * this.h * 4));
        this.blit();
        TapWalk.draw(this.ctx2d);
        Assist.tick(false);
      }
    };
    this.raf = requestAnimationFrame(loop);
  },
  pause() { if (P3.on) { P3.pause(); return; } this.running = false; cancelAnimationFrame(this.raf); this.flushSave(); },
  async flushSave(force) {
    if (!this.game || !Core || !Core.m._k_has_save()) return;
    if (!force && !Core.m._k_save_dirty()) return;
    const data = Core.save();
    await DB.put('saves', { data: data.buffer, updated: Date.now() }, this.skey);
  },
  async quit() {
    if (P3.on) { await P3.quit(); return; }
    if (NP.phase) Link.close(); // leaving the game ends GBA link play
    this.pause();
    await this.flushSave(true);
    clearInterval(this.saveTimer);
    this.game = null;
    $('#player').classList.add('hidden'); $('#library').classList.remove('hidden');
    if (Core && Core.roms) Core.roms.length = 0; // let the phone free a big DS game
    Library.render();
  },
  async saveState() {
    const st = Core.state();
    if (!st.length) { toast('Save states are not available for this system yet'); return; }
    await DB.put('states', { data: st.buffer, updated: Date.now(), thumb: this.thumb() }, this.skey + ':' + this.slot);
    toast('Saved state ' + this.slot);
  },
  async loadState() {
    if (NP.phase) { toast('Loading a state is off while the GBA link cable is connected'); return; }
    const st = await DB.get('states', this.skey + ':' + this.slot);
    if (!st) { toast('No state in slot ' + this.slot); return; }
    toast(Core.setState(new Uint8Array(st.data)) ? 'Loaded state ' + this.slot : 'That state could not be loaded');
    Audio.clear();
  },
};
window.addEventListener('resize', () => Player.game && Player.layout());
document.addEventListener('visibilitychange', () => {
  if (document.hidden) { if (Player.game) Player.pause(); }
  else if (Player.game && document.querySelectorAll('.sheet:not(.hidden)').length === 0) Player.resume();
});
window.addEventListener('pagehide', () => Player.flushSave());

document.addEventListener('visibilitychange', () => {
  if (Link.want && Link.peerSid) { const f = new Uint8Array(2); f[0] = 4; f[1] = document.hidden ? 1 : 0; Link.send(f); }
  if (!document.hidden && Link.want && !Link.ws) { clearTimeout(Link.retry); Link.open(); }
});

// typing names on the phone keyboard
$('#btn-type').addEventListener('click', () => { const i = $('#type-input'); i.value = ''; i.focus(); });
$('#btn-type').addEventListener('touchstart', (e) => e.stopPropagation(), { passive: true });
$('#type-input').addEventListener('beforeinput', (e) => {
  if (!Core) return;
  if (e.inputType === 'deleteContentBackward') Core.m._k_name_back();
  else if (e.inputType === 'insertLineBreak') { Core.m._k_name_done(); e.target.blur(); }
  else if (e.data) for (const ch of e.data) Core.m._k_name_type(ch.charCodeAt(0));
  e.preventDefault();
});
$('#type-input').addEventListener('blur', () => setTimeout(() => window.scrollTo(0, 0), 50)); // iPhone leaves the page shifted up after the keyboard
if (window.visualViewport) window.visualViewport.addEventListener('resize', () => { if (Player.game && document.activeElement !== $('#type-input')) window.scrollTo(0, 0); });
$('#type-input').addEventListener('keydown', (e) => { if (e.key === 'Enter') { Core.m._k_name_done(); e.target.blur(); e.preventDefault(); } });

// ------------------------------------------------------------------ Gen 1 Pokémon assist (panels, guide path, move card)
const hex = (c) => '#' + (c >>> 0).toString(16).padStart(6, '0').slice(-6);
const Assist = {
  ok: false, data: null, frame: 0, guide: true, tab: 'main', mapSerial: -1, mapCanvas: null,
  g3: false, g5: false,
  async start() {
    this.g3 = Player.game && Player.game.system === 'gba' ? await G3.start(Player.game) : false;
    // DS Pokémon Black 2 / White 2 (game codes IRE = Black 2, IRD = White 2)
    this.g5 = !!(Player.game && Player.game.system === 'nds' && /^IR[DE]/.test(Core.m.UTF8ToString(Core.m._k_game_code())));
    if (this.g5 && window.G5UI) await G5UI.start(); else if (window.G5UI) G5UI.stop();
    this.ok = this.g3 || this.g5 || !!(Core && Core.m._k_assist_ok());
    this.guide = await setting('guide', true);
    if (this.ok && !this.g3) Core.m._k_assist_guide(this.guide ? 1 : 0);
    if (this.g3) { G3.have = null; Cheats.addGen3(); }
    document.body.classList.toggle('assist', this.ok);
    $('#info-strip').classList.toggle('hidden', !this.ok);
    $('#menu-sheet [data-act=guide]').classList.toggle('hidden', !this.ok);
    $('#menu-sheet [data-act=editor]').classList.toggle('hidden', !this.ok);
    $('#menu-sheet [data-act=battle]').classList.toggle('hidden', !this.ok);
    $('#menu-sheet [data-act=battle]').textContent = this.g3 ? 'Battle (Gen 3 rules, vs computer, 2 players)…' : 'Battle (rules, vs computer, 2 players, room code)…';
    $('#menu-sheet [data-act=panels]').classList.toggle('hidden', !this.ok);
    if (this.g5 && !(window.G5UI && G5UI.panels)) { // editor + battle for now; panels/guide arrive with the DS Pokémon tools
      $('#info-strip').classList.add('hidden'); document.body.classList.remove('assist');
      $('#menu-sheet [data-act=guide]').classList.add('hidden'); $('#menu-sheet [data-act=panels]').classList.add('hidden');
    }
    if (this.g5) $('#menu-sheet [data-act=battle]').textContent = 'Battle (Gen 5 rules, vs computer, 2 players)…';
    this.data = null; this.mapSerial = -1; this.clearOverlay();
    Player.layout();
  },
  async toggleGuide() {
    if (!this.ok) return;
    this.guide = !this.guide; await setSetting('guide', this.guide);
    if (!this.g3) Core.m._k_assist_guide(this.guide ? 1 : 0);
    toast(this.guide ? 'Guide path on' : 'Guide path off');
    if (!this.guide) this.clearOverlay();
  },
  tick(force) {
    if (!this.ok || (!force && ++this.frame % 8 !== 0)) return;
    if (this.g5 && !(window.G5UI && G5UI.panels)) return;
    try { this.data = this.g5 ? G5UI.data() : this.g3 ? G3.data() : JSON.parse(Core.m.UTF8ToString(Core.m._k_assist_json())); } catch (e) { if (this.g3 || this.g5) console.log(e); return; }
    this.drawOverlay(); this.renderStrip();
    if (!$('#panels-sheet').classList.contains('hidden')) this.renderPanels();
  },
  clearOverlay() { const c = $('#overlay'); c.getContext('2d').clearRect(0, 0, c.width, c.height); },
  drawOverlay() {
    const d = this.data, c = $('#overlay'), x = c.getContext('2d');
    const S = c.width / Player.w, T = c.height / Player.h;
    x.clearRect(0, 0, c.width, c.height);
    if (!d || !d.ok || !this.guide || d.battle || !d.overlay_ok) return;
    for (const [px, py] of d.overlay) {
      x.fillStyle = 'rgba(48,32,0,0.7)'; x.fillRect(px * S - 7, py * T - 7, 14, 14);
      x.fillStyle = '#ffd84a'; x.fillRect(px * S - 5, py * T - 5, 10, 10);
    }
    const [tx, ty] = d.target;
    if (tx >= 0 && ty >= 0 && tx < Player.w && ty < Player.h) { x.strokeStyle = '#ff5a78'; x.lineWidth = 4; x.strokeRect(tx * S - 26, ty * T - 26, 52, 52); }
  },
  lineHTML(l) {
    const span = (t, c) => `<span style="color:${hex(c)}">${t.replace(/&/g, '&amp;').replace(/</g, '&lt;')}</span>`;
    let h = l.s.map(([t, c]) => span(t, c)).join('') || '&nbsp;';
    if (l.bar !== undefined) h += `<div class="bar"><i style="width:${Math.round(l.bar * 100)}%;background:${hex(l.barc)}"></i></div>`;
    return `<div class="pl">${h}</div>`;
  },
  panelHTML(p, title = true) {
    if (!p || !p.lines || !p.lines.length) return '';
    return `<div class="pcard" style="border-top-color:${hex(p.accent)}">` + (title ? `<div class="pt" style="color:${hex(p.accent)}">${p.title}</div>` : '') + p.lines.map((l) => this.lineHTML(l)).join('') + '</div>';
  },
  renderStrip() {
    const d = this.data, el = $('#info-strip');
    if (!d || !d.ok) { el.innerHTML = ''; return; }
    let h = '';
    if (d.gen3) h = this.panelHTML(d.panels.card, false) || '<div class="pl dim">Tap for panels.</div>';
    else if (d.battle) h = d.panels.card.lines.length ? this.panelHTML(d.panels.card, false) : '<div class="pl dim">Open FIGHT to see the move under the cursor. Tap for the full battle panel.</div>';
    else if (this.guide) h = this.panelHTML({ ...d.panels.guide, lines: d.panels.guide.lines.filter((l) => !/^G: path|^ *Shift\+T/.test((l.s[0] || [''])[0])).slice(0, 6) }, false);
    else h = '<div class="pl dim">Guide is off. Tap ☰ for panels.</div>';
    if (el.dataset.h !== h) { el.innerHTML = h; el.dataset.h = h; }
  },
  renderPanels() {
    const d = this.data; if (!d || !d.ok) return;
    const P = d.panels, t = this.tab;
    let h = '';
    if (t === 'main') h = this.panelHTML(d.battle ? P.battle : P.party);
    else if (t === 'guide' && d.gen3) h = this.panelHTML(P.guide) + (d.map.w ? '<canvas id="minimap"></canvas><div class="row"><button data-act="tgt-prev">◀ Target</button><button data-act="tgt-reset">Nearest</button><button data-act="tgt-next">Target ▶</button></div>' : '');
    else if (t === 'guide') h = this.panelHTML({ ...P.guide, lines: P.guide.lines.filter((l) => !/^G: path|^ *Shift\+T/.test((l.s[0] || [''])[0])) }) + '<canvas id="minimap"></canvas><div class="row"><button data-act="tgt-prev">◀ Target</button><button data-act="tgt-reset">Suggested</button><button data-act="tgt-next">Target ▶</button></div>';
    else if (t === 'area') h = this.panelHTML(P.area);
    else if (t === 'dex') h = this.panelHTML(P.dex);
    const box = $('#panels-body');
    if (box.dataset.h !== h) { box.innerHTML = h; box.dataset.h = h; }
    if (t === 'guide') { if (d.gen3) G3.drawMap($('#minimap')); else this.drawMinimap(); }
  },
  drawMinimap() {
    const d = this.data, cv = $('#minimap'); if (!cv || !d.map.w) return;
    const m = Core.m;
    if (this.mapSerial !== d.map.serial || !this.mapCanvas) {
      const p = m._k_assist_map();
      this.mapCanvas = document.createElement('canvas'); this.mapCanvas.width = d.map.w; this.mapCanvas.height = d.map.h;
      const ctx = this.mapCanvas.getContext('2d'), img = ctx.createImageData(d.map.w, d.map.h);
      img.data.set(m.HEAPU8.subarray(p, p + d.map.w * d.map.h * 4)); ctx.putImageData(img, 0, 0);
      this.mapSerial = d.map.serial;
    }
    const W = cv.clientWidth || 320, H = Math.round(W * 0.75);
    cv.width = W * 2; cv.height = H * 2; const x = cv.getContext('2d'); x.imageSmoothingEnabled = false;
    const cell = Math.max(10, Math.min(28, Math.floor(Math.min(cv.width * 16 / d.map.w, cv.height * 16 / d.map.h))));
    const sw = d.map.w * cell / 16, sh = d.map.h * cell / 16;
    let ox = cv.width / 2 - (d.map.px * cell + cell / 2), oy = cv.height / 2 - (d.map.py * cell + cell / 2);
    ox = sw <= cv.width ? (cv.width - sw) / 2 : Math.min(0, Math.max(cv.width - sw, ox));
    oy = sh <= cv.height ? (cv.height - sh) / 2 : Math.min(0, Math.max(cv.height - sh, oy));
    x.fillStyle = '#0d0f15'; x.fillRect(0, 0, cv.width, cv.height);
    x.drawImage(this.mapCanvas, ox, oy, sw, sh);
    x.fillStyle = '#ffd84a'; for (const [px, py] of d.path.slice(1)) x.fillRect(ox + px * cell + cell / 4, oy + py * cell + cell / 4, cell / 2, cell / 2);
    x.font = `${Math.round(cell * 0.9)}px sans-serif`;
    for (const [mx, my, label] of d.marks) { x.fillStyle = 'rgba(255,90,200,0.6)'; x.fillRect(ox + mx * cell, oy + my * cell, cell, cell); x.fillStyle = '#ff9ae0'; x.fillText(label, ox + mx * cell + cell + 2, oy + my * cell + cell * 0.8); }
    x.fillStyle = '#ff3050'; x.fillRect(ox + d.map.px * cell + 1, oy + d.map.py * cell + 1, cell - 2, cell - 2);
  },
  open(tab) { this.tab = tab || (this.data && this.data.battle ? 'main' : 'guide'); this.tabs(); openSheet('#panels-sheet'); this.tick(true); },
  tabs() { document.querySelectorAll('#panels-tabs button').forEach((b) => b.classList.toggle('on', b.dataset.tab === this.tab)); },
};
$('#info-strip').addEventListener('click', () => { if (Assist.ok) { Player.pause(); Assist.open(); } });
$('#info-strip').addEventListener('touchstart', (e) => e.stopPropagation(), { passive: true });
$('#panels-sheet').addEventListener('click', (e) => {
  const b = e.target.closest('button'); if (!b) return;
  if (b.dataset.tab) { Assist.tab = b.dataset.tab; Assist.tabs(); Assist.renderPanels(); return; }
  const act = b.dataset.act;
  if (act === 'close') { closeSheets(); Player.resume(); }
  else if (act === 'tgt-prev' || act === 'tgt-next' || act === 'tgt-reset') {
    if (Assist.g3) { G3.cycleTarget(act === 'tgt-prev' ? -1 : act === 'tgt-next' ? 1 : 0); Assist.tick(true); return; }
    Core.m._k_assist_target(act === 'tgt-prev' ? -1 : act === 'tgt-next' ? 1 : 0);
    for (let i = 0; i < 9; i++) Core.m._k_run_frame(); // let the path update (9 frames)
    Assist.tick(true);
  }
});

// ------------------------------------------------------------------ PKHeX-style editor (iframe) + its backend
window.KestrelEditorBackend = {
  async data() { return JSON.parse(Core.m.UTF8ToString(Core.m._k_editor_data())); },
  async read() { const p = Core.m._k_live_get(); return Core.out(p); },
  async apply(bytes) { const msg = Core.m.UTF8ToString(Core.m._k_live_put(Core.bytesIn(bytes))); if (!msg) Player.flushSave(true); return { ok: !msg, msg }; },
  async rom() { const r = Player.game && await DB.get('roms', Player.game.id); return r ? new Uint8Array(r) : null; },
  close() { closeSheets(); Player.resume(); },
};
// Gen 3 editor backend: edits the battery save, then restarts the game so it loads the edited save
window.KestrelGen3Backend = {
  async relay() { return (await Link.relayUrl()) || window.KESTREL_RELAY || ''; },
  async rom() { const r = Player.game && await DB.get('roms', Player.game.id); return r ? new Uint8Array(r) : null; },
  async save() { const b = Core.save(); return b && b.length ? b : null; },
  async write(bytes) {
    const old = Core.save(); // one backup of the save from before the last edit
    if (old && old.length) await DB.put('saves', { data: old.buffer, updated: Date.now() }, Player.skey + ':before-edit');
    Core.setSave(bytes); Core.m._k_reset(); Player.flushSave(true); G3.saveT = 0;
    return { ok: true };
  },
  close() { closeSheets(); Player.resume(); },
};
// DS / 3DS editor backend (editor/dsedit.html): edits the battery save, then restarts the game so it loads it
window.KestrelDSBackend = {
  gen() { return Player.game && Player.game.system === '3ds' ? 7 : 5; },
  async save() { await Player.flushSave(true); const b = Core.save(); return b && b.length ? b : null; },
  async write(bytes) {
    const old = Core.save();
    if (old && old.length) await DB.put('saves', { data: old.buffer, updated: Date.now() }, Player.skey + ':before-edit');
    Core.setSave(bytes); Core.m._k_reset(); await Player.flushSave(true); Audio.clear();
    return { ok: true };
  },
  close() { closeSheets(); Player.resume(); },
};
const Editor = {
  open(tab) {
    if (!Assist.ok) { toast('The editor works with Pokémon Red/Blue/Yellow/PureRGB, Ruby/Sapphire/Emerald/FireRed/LeafGreen and Black 2/White 2'); return; }
    Player.pause();
    $('#editor-frame').src = (Assist.g5 ? 'editor/dsedit.html?v=' : Assist.g3 ? 'editor/gen3editor.html?v=' : 'editor/editor.html?v=') + Date.now() + (tab ? '#' + tab : '');
    openSheet('#editor-sheet');
  },
};
// tools listed in the cheat search
const TOOLS = [
  { name: 'Pokémon editor (PKHeX-style)', keys: 'edit editor pkhex change modify pokemon pokémon mon party box stats dvs moves level nickname species', tab: 'party' },
  { name: 'Give / spawn a Pokémon', keys: 'give spawn add new get create catch pokemon pokémon mon', tab: 'give' },
  { name: 'Edit party Pokémon', keys: 'edit change party pokemon pokémon level moves dvs species nickname heal', tab: 'party' },
  { name: 'Edit PC boxes', keys: 'edit pc box boxes storage pokemon pokémon', tab: 'boxes' },
  { name: 'Edit item bag', keys: 'edit bag item items add give inventory balls potions', tab: 'bag' },
  { name: 'Edit PC items', keys: 'pc items storage edit', tab: 'pc' },
  { name: 'Trainer: money, coins, badges, names', keys: 'money cash coins badges trainer name rival id edit', tab: 'trainer' },
  { name: 'Battle: rule sets, vs computer, 2 players, room code', keys: 'battle fight vs versus pvp link rules doubles vgc little cup legendary', tab: 'battle' },
  { name: 'Pokédex: seen / owned', keys: 'pokedex pokédex dex seen owned caught complete', tab: 'dex' },
];

// the same tools for Gen 3 (tabs of editor/gen3editor.html)
const TOOLS3 = [
  { name: 'Pokémon editor (PKHeX-style)', keys: 'edit editor pkhex change modify pokemon pokémon mon party box stats ivs evs nature shiny moves level nickname species ability item', tab: 'party' },
  { name: 'Give / spawn a Pokémon (empty party or box slot)', keys: 'give spawn add new get create catch pokemon pokémon mon shiny', tab: 'party' },
  { name: 'Edit party Pokémon', keys: 'edit change party pokemon pokémon level moves ivs evs nature shiny species nickname heal', tab: 'party' },
  { name: 'Edit PC boxes', keys: 'edit pc box boxes storage pokemon pokémon', tab: 'boxes' },
  { name: 'Edit bag and PC items', keys: 'edit bag item items add give inventory balls potions tm hm berries key pc', tab: 'bag' },
  { name: 'Trainer: money, coins, badges', keys: 'money cash coins badges trainer', tab: 'trainer' },
  { name: 'Pokédex: seen / owned', keys: 'pokedex pokédex dex seen owned caught complete', tab: 'dex' },
  { name: 'Battle: Gen 3 rules, vs computer, 2 players, room code', keys: 'battle fight vs versus pvp link rules doubles room online', tab: 'battle' },
];

// the same tools for Gen 5 DS (tabs of editor/dsedit.html)
const TOOLS5 = [
  { name: 'Pokémon editor (PKHeX-style)', keys: 'edit editor pkhex change modify pokemon pokémon mon party box stats ivs evs nature shiny moves level nickname species ability item hidden', tab: 'party' },
  { name: 'Give / spawn a Pokémon (empty party or box slot)', keys: 'give spawn add new get create catch pokemon pokémon mon shiny', tab: 'party' },
  { name: 'Edit PC boxes', keys: 'edit pc box boxes storage pokemon pokémon', tab: 'boxes' },
  { name: 'Edit bag items', keys: 'edit bag item items add give inventory balls potions tm hm berries key', tab: 'bag' },
  { name: 'Trainer: money, badges, name', keys: 'money cash badges trainer name', tab: 'trainer' },
  { name: 'Pokédex: seen / owned', keys: 'pokedex pokédex dex seen owned caught complete', tab: 'dex' },
  { name: 'Battle: Gen 5 rules, vs computer, 2 players', keys: 'battle fight vs versus pvp rules', tab: 'battle' },
];

// ------------------------------------------------------------------ "Who's playing?" sheet
const ProfileUI = {
  async open(start) {
    const l = await Profiles.list(), cur = await Profiles.current();
    const games = await DB.all('games');
    const box = $('#profile-list'); box.innerHTML = '';
    $('#profile-title').textContent = start ? 'Who\'s playing?' : 'Profiles';
    for (const p of l) {
      const row = document.createElement('div'); row.className = 'prow' + (p.key === cur.key ? ' on' : '');
      let n = 0, last = 0;
      for (const g of games) { const sv = (await DB.get('saves', Profiles.sk(g, p.key))) || (await DB.get('saves', '3ds:' + Profiles.sk(g, p.key))); if (sv) { n++; last = Math.max(last, sv.updated || 0); } }
      row.innerHTML = '<b></b><span class="small"></span>';
      row.querySelector('b').textContent = (p.name || 'Me (tap Rename to add your name)') + (p.key === cur.key ? '  ✓' : '');
      row.querySelector('.small').textContent = n ? n + ' game' + (n > 1 ? 's' : '') + ' saved, last ' + new Date(last).toLocaleDateString() : 'no saves yet';
      const pick = document.createElement('button'); pick.textContent = p.key === cur.key ? 'Play' : 'Play as ' + (p.name || 'this one'); pick.onclick = () => this.pick(p.key);
      const ren = document.createElement('button'); ren.textContent = 'Rename'; ren.onclick = async () => { const nm = await this.askName('Profile name', p.name, p.key); if (nm) { await Profiles.rename(p.key, nm); this.chip(); if (Player.game && p.key === cur.key) Player.profile = nm; this.open(start); } };
      const del = document.createElement('button'); del.textContent = 'Delete'; del.className = 'danger';
      del.onclick = async () => {
        if (l.length <= 1) { alert('Keep at least one profile.'); return; }
        if (Player.game && p.key === cur.key) { alert('Go back to the library first, then delete this profile.'); return; }
        if (!confirm('Delete ' + (p.name || 'this profile') + ' and ALL of their saves, save states and cheats for every game? Export saves first (Settings > Back up all saves) if you want to keep them.')) return;
        await Profiles.remove(p.key); this.chip(); this.open(start);
      };
      const btns = document.createElement('div'); btns.className = 'row'; btns.append(pick, ren, del);
      row.appendChild(btns); box.appendChild(row);
    }
    openSheet('#profile-sheet');
  },
  async askName(q, def, selfKey) {
    for (;;) {
      const raw = prompt(q, def || ''); if (raw === null) return null;
      const nm = Profiles.cleanName(raw); if (!nm) continue;
      const same = await Profiles.named(nm);
      if (same && same.key !== selfKey) { alert(nm + ' already has a profile. One profile per person.'); def = nm; continue; }
      return nm;
    }
  },
  async pick(key) {
    const before = (await Profiles.current()).key;
    await Profiles.setCurrent(key); this.chip();
    if (Player.game && key !== before) {
      const g = Player.game; await Player.flushSave(true); closeSheets(); Player.pause(); Player.game = null; await Player.start(g); toast('Playing as ' + (Player.profile || 'you'));
    } else { closeSheets(); if (Player.game) Player.resume(); }
  },
  async chip() { const p = await Profiles.current(); $('#btn-who').textContent = '👤 ' + (p.name || 'Me'); },
  // when Kestrel opens: ask who is playing if there is more than one person, or the only one has no name yet
  async startup() {
    await Profiles.migrate(); await this.chip();
    const l = await Profiles.list();
    if (l.length === 1 && !l[0].name) {
      const nm = await this.askName('Welcome to Kestrel! Type your name for your profile. All your saves for every game are kept in it. (More people can add their own later.)', '');
      if (nm) { await Profiles.rename('', nm); await this.chip(); }
    } else if (l.length > 1) this.open(true);
  },
};
$('#profile-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  if (act === 'add') {
    const nm = await ProfileUI.askName('New profile: the person\'s name. They get their own saves for every game.', '');
    if (nm) { const k = await Profiles.add(nm); await ProfileUI.pick(k); }
  } else if (act === 'close') { closeSheets(); if (Player.game) Player.resume(); }
});
$('#btn-who').addEventListener('click', () => ProfileUI.open());

// ------------------------------------------------------------------ library
// one-line descriptions for the Pokémon Blue family (by the file's SHA-1)
const GAME_ABOUT = {
  'd7037c83e1ae5b39bde3c30787637ba1d4c48ce2': 'Original 1998 game, untouched.',
  '2bda54862e47baa913ec270e7e73ac6e4143c0e8': 'Fan remaster: all 151, better moves, fixes, color. Classic type-based split.',
  '04e1406ea14a723e40d1d4cf12d5833d4009aaf5': 'PureBlue + Ultra Ball fix. Classic type-based split.',
  '9a759ebe7d29794b6b050524cfc8c8eef49b945d': 'Recommended. PureBlue + Ultra Ball fix + per-move physical/special split.',
};
const Library = {
  current: null,
  async render() {
    const games = (await DB.all('games')).sort((a, b) => (b.played || b.added) - (a.played || a.added));
    const box = $('#games'); box.innerHTML = '';
    $('#empty').classList.toggle('hidden', games.length > 0);
    for (const g of games) {
      const c = document.createElement('div'); c.className = 'card';
      const top = document.createElement('div');
      const badge = document.createElement('span'); badge.className = 'badge ' + g.system; badge.textContent = g.system.toUpperCase();
      const nm = document.createElement('div'); nm.className = 'name'; nm.textContent = g.name;
      top.append(badge, nm);
      const meta = document.createElement('div'); meta.className = 'meta';
      meta.textContent = g.played ? 'Played ' + new Date(g.played).toLocaleDateString() : 'Not played yet';
      const about = GAME_ABOUT[g.id];
      if (about) { const d = document.createElement('div'); d.className = 'about'; d.textContent = about; c.append(top, d, meta); } else c.append(top, meta);
      let pressTimer = 0, long = false;
      c.addEventListener('touchstart', () => { long = false; pressTimer = setTimeout(() => { long = true; this.sheet(g); }, 500); }, { passive: true });
      c.addEventListener('touchend', () => clearTimeout(pressTimer));
      c.addEventListener('touchmove', () => clearTimeout(pressTimer), { passive: true });
      c.addEventListener('click', () => { if (!long) this.sheet(g); });
      box.appendChild(c);
    }
  },
  sheet(g) {
    this.current = g;
    $('#game-sheet-title').textContent = g.name;
    openSheet('#game-sheet');
  },
  async add(file) {
    if (/aes_keys.*\.txt$/i.test(file.name)) { if (await P3.keysFrom(file)) toast('3DS keys saved on this phone. Now add the .3ds game.', 3500); return; }
    if (/^(seeddb\.bin|shared_font\.bin)$/i.test(file.name)) { toast(file.name + ' is not needed: Kestrel only needs aes_keys.txt and the game', 3500); return; }
    if (/\.(3ds|cci|cxi)$/i.test(file.name) || (file.size > 64 << 20 && is3dsHeader(new Uint8Array(await file.slice(0, 0x200).arrayBuffer())))) return this.add3ds(file);
    if (/\.nds$/i.test(file.name) || (file.size > 64 << 20 && isNdsHeader(new Uint8Array(await file.slice(0, 0x200).arrayBuffer())))) return this.addNds(file);
    let name = file.name, buf = await file.arrayBuffer();
    if (/\.zip$/i.test(name)) { const r = await unzipFirstRom(buf); name = r.name; buf = r.data; }
    return this.addBytes(name, buf);
  },
  // DS games (White 2 is 512 MB) are kept as a file in the phone's storage and never hashed whole:
  // the id is the SHA-1 of the first 1 MB plus the size (the same game file gives the same id on every phone)
  async addNds(file) {
    const head = new Uint8Array(await file.slice(0, 1 << 20).arrayBuffer());
    if (!isNdsHeader(head) && !/\.nds$/i.test(file.name)) { alert('That does not look like a Nintendo DS game file.'); return; }
    const tag = new TextEncoder().encode('|' + file.size);
    const all = new Uint8Array(head.length + tag.length); all.set(head); all.set(tag, head.length);
    const id = await sha1hex(all.buffer);
    const existing = await DB.get('games', id);
    const g = existing || { id, name: niceName(file.name) || romTitle('nds', head), system: 'nds', size: file.size, added: Date.now(), played: 0 };
    g.romKey = romTitle('nds', head) + '-' + String.fromCharCode(...head.subarray(12, 16));
    toast('Adding ' + g.name + ' (' + Math.round(file.size / 1048576) + ' MB)…', 8000);
    try { await DB.put('roms', file, id); }
    catch (e) {
      // older Safari can't keep a file in IndexedDB: store its bytes instead
      try { await DB.put('roms', await file.arrayBuffer(), id); } catch (e2) { alert('Not enough space on this phone for this game (' + (e2.message || e2) + ').'); return; }
    }
    await DB.put('games', g);
    if (navigator.storage && navigator.storage.persist) navigator.storage.persist();
    toast('Added ' + g.name);
    this.render();
  },
  // 3DS games are gigabytes: copied (trimmed to the used size) into the app's private storage on this phone by
  // the 3DS worker; if that storage isn't available, the game is picked from Files each time it starts.
  async add3ds(file) {
    const head = new Uint8Array(await file.slice(0, 1 << 20).arrayBuffer());
    if (!is3dsHeader(head) && !/\.(3ds|cci|cxi)$/i.test(file.name)) { alert('That does not look like a Nintendo 3DS game file.'); return; }
    const tag = new TextEncoder().encode('|' + file.size);
    const all = new Uint8Array(head.length + tag.length); all.set(head); all.set(tag, head.length);
    const id = await sha1hex(all.buffer);
    const existing = await DB.get('games', id);
    const pc = String.fromCharCode(...head.subarray(0x1150, 0x1160)).replace(/\0.*$/, '');
    const g = existing || { id, name: niceName(file.name) || pc || '3DS game', system: '3ds', size: file.size, added: Date.now(), played: 0 };
    g.romKey = pc || g.name;
    const r = await P3.copy(file, id, g.name);
    if (!r.err) { g.store = r; g.pick = false; g.opfs = null; } else { g.store = null; g.pick = true; }
    await DB.put('games', g);
    if (r.err) alert('Kestrel could not keep a copy of ' + g.name + ' on this phone yet. When you start it, Kestrel asks for the file and tries again.\n\n' + r.err);
    else toast('Added ' + g.name + ' (kept in Kestrel)', 3000);
    this.render();
  },
  async addBytes(name, buf, display) {
    const u8 = new Uint8Array(buf);
    const system = detectSystem(name, u8);
    if (!system) { alert('That does not look like a Game Boy, Game Boy Advance or DS game file.'); return; }
    if (system === 'nds') return this.addNds(new File([buf], name));
    if (system === '3ds') return this.add3ds(new File([buf], name));
    const id = await sha1hex(buf);
    const existing = await DB.get('games', id);
    const g = existing || { id, name: display || niceName(name) || romTitle(system, u8), system, size: u8.length, added: Date.now(), played: 0 };
    g.romKey = system === 'gba' ? romTitle(system, u8) : gbRomKey(u8);
    await DB.put('roms', buf, id);
    await DB.put('games', g);
    if (navigator.storage && navigator.storage.persist) navigator.storage.persist();
    this.render();
  },
};

// ------------------------------------------------------------------ wiring
// gentle backup reminder: browser storage is not a backup. Shown in the library at most every 3 days
// when saves haven't been exported for 2 weeks (or ever, once Kestrel has been in use for 3 days).
const BackupNudge = {
  DAY: 86400000,
  async done() { await setSetting('lastBackup', Date.now()); $('#backup-hint').classList.add('hidden'); },
  async check() {
    const now = Date.now();
    if (!(await DB.all('games')).length) return;
    let since = await setting('backupSince', 0);
    if (!since) { since = now; await setSetting('backupSince', since); }
    const last = await setting('lastBackup', 0), nudged = await setting('backupNudged', 0);
    const due = last ? now - last > 14 * this.DAY : now - since > 3 * this.DAY;
    $('#backup-hint').classList.toggle('hidden', !(due && now - nudged > 3 * this.DAY));
  },
};
$('#backup-hint').addEventListener('click', async (e) => {
  const k = e.target.dataset && e.target.dataset.bk; if (!k) return;
  $('#backup-hint').classList.add('hidden');
  await setSetting('backupNudged', Date.now());
  if (k === 'now') await backupAll();
});

async function backupAll() {
  if (Player.game) await Player.flushSave(true);
  const games = await DB.all('games'); let n = 0;
  for (const g of games) for (const pr of await Profiles.list()) { const s = await DB.get('saves', Profiles.sk(g, pr.key)); if (s && s.data) { await shareOrDownload(new Uint8Array(s.data), g.name.replace(/[\\/:*?"<>|]/g, '') + (pr.name ? ' - ' + pr.name : '') + '.sav'); n++; } }
  if (!n) alert('No saves yet.');
  if (n) await BackupNudge.done();
}
async function exportSave(g) {
  if (Player.game && Player.game.id === g.id) await Player.flushSave(true);
  const prof = await Profiles.current();
  const s = await DB.get('saves', await Profiles.saveKey(g));
  if (!s || !s.data) { alert('No save for this game yet' + (prof.name ? ' for ' + prof.name : '') + '.'); return; }
  await shareOrDownload(new Uint8Array(s.data), g.name.replace(/[\\/:*?"<>|]/g, '') + (prof.name ? ' - ' + prof.name : '') + '.sav');
  await BackupNudge.done();
}

// ------------------------------------------------------------------ Kestrel Blue builder (your ROM stays on this device)
const KB = { rom: null, bps: null, what: null,
  async readFile(f) { let name = f.name, buf = await f.arrayBuffer(); if (/\.zip$/i.test(name)) { const r = await unzipFirstRom(buf); buf = r.data; } return new Uint8Array(buf); },
  refresh() {
    $('#kb-bps-step').classList.toggle('hidden', this.what !== 'blue');
    $('#kb-go').disabled = !(this.what === 'pure' || this.what === 'blue');
  },
};
$('#btn-kblue').addEventListener('click', () => Setup.open());
$('#kb-rom').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  try {
    KB.rom = await KB.readFile(f); KB.what = await KestrelBlue.identify(KB.rom);
    $('#kb-rom-st').textContent = KB.what === 'blue' ? '✓ Pokémon Blue found.' : KB.what === 'pure' ? '✓ PureBlue 2.7.8 found.' :
      KB.what === 'kestrel' ? 'This is already Kestrel Blue. Add it with Add game.' : '✗ Not Pokémon Blue (USA/Europe) or PureBlue 2.7.8.';
    if (KB.what !== 'blue' && KB.what !== 'pure') KB.what = null;
  } catch (err) { $('#kb-rom-st').textContent = '✗ ' + (err.message || err); KB.what = null; }
  KB.refresh();
});
$('#kb-bps').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  KB.bps = new Uint8Array(await f.arrayBuffer());
  try { KestrelBlue.bps(KB.rom, KB.bps); $('#kb-bps-st').textContent = '✓ Patch fits your game.'; }
  catch (err) { KB.bps = null; $('#kb-bps-st').textContent = '✗ ' + (err.message || err); }
  KB.refresh();
});
$('#kb-go').addEventListener('click', async () => {
  const kind = (document.querySelector('input[name=kb-kind]:checked') || {}).value || 'split';
  $('#kb-st').textContent = 'Working…';
  try {
    const r = await KestrelBlue.build(KB.rom, kind, KB.bps);
    await Library.addBytes(r.file, r.rom.buffer.slice(r.rom.byteOffset, r.rom.byteOffset + r.rom.byteLength), r.name);
    $('#kb-st').textContent = '✓ ' + r.name + ' added to your games.';
  } catch (err) { $('#kb-st').textContent = '✗ ' + (err.message === 'need-bps' ? 'First get the PureBlue 2.7.8 patch (button above), then pick it.' : (err.message || err)); }
});
$('#kblue-sheet').addEventListener('click', (e) => { if (e.target.dataset && e.target.dataset.act === 'close') closeSheets(); });

// ------------------------------------------------------------------ first-run setup: pick many files, Kestrel sorts them out
const Setup = {
  log(msg) { const d = document.createElement('div'); d.textContent = msg; $('#setup-log').appendChild(d); d.scrollIntoView({ block: 'nearest' }); },
  blue: null, pure: null, bps: [],
  async run(files) {
    files = [...files];
    if (!files.length) return;
    this.log(`Checking ${files.length} file${files.length > 1 ? 's' : ''}…`);
    let added = 0;
    for (const f of files) {
      try {
        if (/\.bps$/i.test(f.name)) { this.bps.push(new Uint8Array(await f.arrayBuffer())); continue; }
        if (/\.nds$/i.test(f.name)) { await Library.addNds(f); this.log('✓ Added ' + f.name); added++; continue; }
        if (/aes_keys.*\.txt$/i.test(f.name)) { if (await P3.keysFrom(f)) this.log('✓ 3DS keys saved on this phone'); continue; }
        if (/\.(3ds|cci|cxi)$/i.test(f.name)) { await Library.add3ds(f); this.log('✓ Added ' + f.name); added++; continue; }
        if (!/\.(gb|gbc|gba|sgb|zip)$/i.test(f.name) || f.size > 64 * 1024 * 1024) continue;
        let name = f.name, buf = await f.arrayBuffer();
        if (/\.zip$/i.test(name)) { try { const r = await unzipFirstRom(buf); name = r.name; buf = r.data; } catch { continue; } }
        const u8 = new Uint8Array(buf), what = await KestrelBlue.identify(u8);
        if (what === 'blue') { this.blue = u8; await Library.addBytes(name, buf, 'Pokémon Blue'); this.log('✓ Found Pokémon Blue'); added++; }
        else if (what === 'pure') { this.pure = u8; await Library.addBytes(name, buf, 'PureBlue 2.7.8'); this.log('✓ Found PureBlue 2.7.8'); added++; }
        else if (what === 'kestrel') { await Library.addBytes(name, buf); this.log('✓ Found Kestrel Blue: ' + name); added++; }
        else if (detectSystem(name, u8)) { await Library.addBytes(name, buf); this.log('✓ Added ' + name); added++; }
      } catch (err) { this.log('✗ ' + f.name + ': ' + (err.message || err)); }
    }
    added += await this.build();
    this.log(added ? `Done. ${added} game${added > 1 ? 's' : ''} in your library.` : 'No games found in those files. Try another folder.');
  },
  // Blue/PureBlue found earlier stay in the library, so this still works after Safari reloads the page
  // (iOS often does that while you're away downloading the patch).
  showNeed() {
    const need = !!(this.blue && !this.pure), el = $('#setup-need-bps');
    el.classList.toggle('hidden', !need);
    if (need) setTimeout(() => el.scrollIntoView({ block: 'start', behavior: 'smooth' }), 150);
  },
  async fromLibrary() {
    const get = async (id) => { try { const b = await DB.get('roms', id); return b ? new Uint8Array(b) : null; } catch { return null; } };
    if (!this.pure) this.pure = await get('2bda54862e47baa913ec270e7e73ac6e4143c0e8');
    if (!this.blue) this.blue = await get('d7037c83e1ae5b39bde3c30787637ba1d4c48ce2');
  },
  async build() {
    let made = 0;
    await this.fromLibrary();
    if (!this.pure && this.blue) {
      for (const p of this.bps) { try { const out = KestrelBlue.bps(this.blue, p); if (await KestrelBlue.identify(out) === 'pure') { this.pure = out; await Library.addBytes('PureBlue.gbc', out.buffer, 'PureBlue 2.7.8'); this.log('✓ Made PureBlue 2.7.8'); made++; break; } } catch {} }
    }
    if (!this.pure && this.blue && !this.askedBps) { this.askedBps = true; this.log('Found Pokémon Blue. One more step: get the PureBlue patch below.'); }
    this.showNeed();
    if (!this.pure) return made;
    for (const kind of ['split', 'classic']) {
      try { const r = await KestrelBlue.build(this.pure, kind); await Library.addBytes(r.file, r.rom.buffer.slice(r.rom.byteOffset, r.rom.byteOffset + r.rom.byteLength), r.name); this.log('✓ Made ' + r.name); made++; }
      catch (err) { this.log('✗ ' + (err.message || err)); }
    }
    return made;
  },
  async open() {
    await this.fromLibrary();
    this.showNeed();
    $('#setup-rel').href = KestrelBlue.RELEASE;
    $('#setup-dl').href = KestrelBlue.BPS_URL;
    $('#setup-folder-btn').classList.toggle('hidden', !('webkitdirectory' in document.createElement('input')));
    openSheet('#setup-sheet');
  },
};
$('#setup-files').addEventListener('change', async (e) => { const fs = e.target.files; await Setup.run(fs); e.target.value = ''; });
$('#setup-folder').addEventListener('change', async (e) => { const fs = e.target.files; await Setup.run(fs); e.target.value = ''; });
$('#setup-bps').addEventListener('change', async (e) => { const f = e.target.files[0]; e.target.value = ''; if (!f) return; Setup.bps.push(new Uint8Array(await f.arrayBuffer())); const had = !!Setup.pure; await Setup.build(); if (!had && !Setup.pure) Setup.log('✗ That patch is not PureBlue 2.7.8 for this game.'); });
$('#setup-sheet').addEventListener('click', (e) => { const a = e.target.dataset && e.target.dataset.act; if (a === 'close') closeSheets(); else if (a === 'more') { $('#kb-rel').href = KestrelBlue.RELEASE; $('#kb-dl').href = KestrelBlue.BPS_URL; $('#kb-st').textContent = ''; KB.refresh(); openSheet('#kblue-sheet'); } });

$('#file-rom').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = '';
  if (!f) return;
  try { await Library.add(f); } catch (err) { alert(err.message || String(err)); }
});

$('#game-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  const g = Library.current;
  if (act === 'close') closeSheets();
  else if (act === 'play') { closeSheets(); Player.start(g); }
  else if (act === 'profiles') ProfileUI.open();
  else if (act === 'export-save') exportSave(g);
  else if (act === 'import-save') {
    const f = await pickFile($('#file-save')); if (!f) return;
    const sk = await Profiles.saveKey(g); const old = await DB.get('saves', sk);
    if (old && !confirm('Replace the current save for ' + g.name + '? (Export it first if you want to keep it.)')) return;
    let data = await f.arrayBuffer();
    // DeSmuME / Delta .dsv saves end with a 122-byte footer ("|<--Snip above here to create a raw sav") : keep the raw part
    if (g.system === 'nds') { const n = data.byteLength; for (const sz of [0x80000, 0x100000, 0x40000, 0x20000, 0x10000, 0x2000, 0x200]) if (n > sz && n - sz <= 128) { data = data.slice(0, sz); break; } }
    await DB.put('saves', { data, updated: Date.now() }, sk);
    alert('Save imported.');
  } else if (act === 'rename') {
    const n = prompt('Name', g.name); if (n && n.trim()) { g.name = n.trim(); await DB.put('games', g); Library.render(); closeSheets(); }
  } else if (act === 'delete') {
    if (!confirm('Remove ' + g.name + ' and its save from Kestrel on this device? Export the save first if you want to keep it.')) return;
    await DB.del('games', g.id); await DB.del('roms', g.id);
    for (const p of await Profiles.list()) await Profiles.moveGameData(g, p.key, null, true);
    closeSheets(); Library.render();
  }
});

$('#btn-menu').addEventListener('click', () => { Player.pause(); openSheet('#menu-sheet'); $('#menu-sheet [data-act=sound]').textContent = 'Sound: ' + (Audio.enabled ? 'on' : 'off'); $('#menu-sheet [data-act=guide]').textContent = 'Guide path: ' + (Assist.guide ? 'on' : 'off'); $('#menu-sheet [data-act=profiles]').textContent = 'Profile: ' + (Player.profile || 'Me') + ' (who is playing)…'; });
$('#btn-menu').addEventListener('touchstart', (e) => e.stopPropagation(), { passive: true });
$('#state-slot').addEventListener('change', (e) => { Player.slot = +e.target.value; });
$('#menu-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  if (act === 'resume') { closeSheets(); Player.resume(); }
  else if (act === 'share') { await shareSite(); }
  else if (act === 'state-save') { await Player.saveState(); closeSheets(); Player.resume(); }
  else if (act === 'state-load') { await Player.loadState(); closeSheets(); Player.resume(); }
  else if (act === 'link') { openSheet('#link-sheet'); if (!Link.ws) Link.status((await Link.relayUrl()) || window.KESTREL_RELAY ? 'Not connected' : 'Set the link relay address in Settings first.'); }
  else if (act === 'cheats') { Cheats.render(); openSheet('#cheat-sheet'); }
  else if (act === 'guide') { await Assist.toggleGuide(); e.target.textContent = 'Guide path: ' + (Assist.guide ? 'on' : 'off'); }
  else if (act === 'panels') Assist.open();
  else if (act === 'editor') Editor.open('party');
  else if (act === 'battle') Editor.open('battle');
  else if (act === 'profiles') ProfileUI.open();
  else if (act === 'sound') { Audio.enabled = !Audio.enabled; Audio.clear(); e.target.textContent = 'Sound: ' + (Audio.enabled ? 'on' : 'off'); }
  else if (act === 'export-save') exportSave(Player.game);
  else if (act === 'reset') { if (NP.phase) { toast('Disconnect the link cable first'); return; } if (confirm('Restart the game? Unsaved progress is lost.')) { await Player.flushSave(true); closeSheets(); const g = Player.game; Player.pause(); Player.game = null; Player.start(g); } }
  else if (act === 'quit') { closeSheets(); Player.quit(); }
});

$('#link-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  if (act === 'host') Link.connect(true);
  else if (act === 'join') { const c = $('#link-code').value; if (c.trim()) Link.connect(false, c); }
  else if (act === 'disconnect') { Link.close(); Link.status('Disconnected'); }
  else if (act === 'close') { closeSheets(); Player.resume(); }
});

$('#cheat-search').addEventListener('input', (e) => Cheats.render(e.target.value));
$('#cheat-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act;
  if (act === 'close') { closeSheets(); Player.resume(); }
  else if (act === 'add-code') { await Cheats.addCode($('#cheat-new-name').value, $('#cheat-new-code').value); $('#cheat-new-name').value = ''; $('#cheat-new-code').value = ''; }
});
$('#file-cht').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  const text = await f.text();
  await setSetting('cht:' + Player.game.id, text);
  await Cheats.forGame(Player.game); Cheats.addGen3(); Cheats.render();
});

// ------------------------------------------------------------------ share the website link (link only, never games or saves)
async function shareSite() {
  const url = 'https://chrisfost.github.io/kestrel-web/';
  const data = { title: 'Kestrel', text: 'Kestrel: play Game Boy games and make Kestrel Blue from your own Pokémon Blue.', url };
  try { if (navigator.share) { await navigator.share(data); return; } } catch (e) { if (e && e.name === 'AbortError') return; }
  try { await navigator.clipboard.writeText(url); toast('Link copied: ' + url); } catch { prompt('Copy this link:', url); }
}
$('#btn-share').addEventListener('click', shareSite);
$('#btn-settings').addEventListener('click', async () => {
  $('#set-relay').value = await setting('relay', '');
  $('#set-haptic').checked = await setting('click', false);
  $('#set-padmode').value = Pad.mode;
  $('#set-landbig').checked = document.body.classList.contains('land-big');
  $('#set-tapwalk').checked = TapWalk.on;
  $('#set-frameskip').checked = await setting('frameSkip', true);
  $('#set-k3log').checked = await setting('k3log', false);
  { const l = await setting('k3log-last', null); if (l) $('#k3log-status').textContent = 'Last log: ' + l.name; }
  $('#ctrkeys-status').textContent = (await setting('ctr-keys', '')) ? 'Your keys are set (kept only on this phone).' : 'Not set: encrypted 3DS games can\'t start.';
  $('#bios-status').textContent = (await setting('gba-bios', null)) ? 'Your BIOS is set.' : 'Not set: the built-in replacement is used.';
  if (navigator.storage && navigator.storage.estimate) {
    const est = await navigator.storage.estimate();
    const persisted = navigator.storage.persisted ? await navigator.storage.persisted() : false;
    $('#storage-info').textContent = `Using ${(est.usage / 1048576).toFixed(1)} MB on this device${persisted ? ' (protected storage)' : ''}.`;
  }
  openSheet('#settings-sheet');
});
$('#set-relay').addEventListener('change', (e) => setSetting('relay', e.target.value.trim()));
$('#set-padmode').addEventListener('change', (e) => { setSetting('padMode', e.target.value); Pad.setMode(e.target.value); });
$('#set-landbig').addEventListener('change', (e) => { setSetting('landBig', e.target.checked); document.body.classList.toggle('land-big', e.target.checked); if (Player.game) Player.layout(); });
$('#set-tapwalk').addEventListener('change', (e) => { setSetting('tapWalk', e.target.checked); TapWalk.set(e.target.checked); toast(e.target.checked ? 'Tap to walk and select on' : 'Tap to walk and select off'); });
$('#set-k3log').addEventListener('change', (e) => setSetting('k3log', e.target.checked));
$('#set-frameskip').addEventListener('change', (e) => { setSetting('frameSkip', e.target.checked); if (Player.game && Player.game.system === 'nds') Player.dsSkip = e.target.checked; if (P3.on && P3.w) P3.w.postMessage({ t: 'skip', on: e.target.checked }); });
$('#set-haptic').addEventListener('change', (e) => { setSetting('click', e.target.checked); Pad.click = e.target.checked; });
$('#file-bios').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  const b = await f.arrayBuffer();
  if (b.byteLength !== 16384) { alert('A GBA BIOS file is exactly 16 KB.'); return; }
  await setSetting('gba-bios', b); $('#bios-status').textContent = 'Your BIOS is set.';
});
$('#file-ctrkeys').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  const t = await f.text();
  if (!/slot0x[0-9a-f]{2}key[xyn]\s*=/i.test(t)) { alert('That is not an aes_keys.txt file (it should have lines like slot0x25KeyX=...).'); return; }
  await setSetting('ctr-keys', t); $('#ctrkeys-status').textContent = 'Your keys are set (kept only on this phone).';
});
$('#settings-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  if (act === 'close') closeSheets();
  else if (act === 'clear-ctrkeys') { await DB.del('settings', 'ctr-keys'); $('#ctrkeys-status').textContent = 'Not set: encrypted 3DS games can\'t start.'; }
  else if (act === 'share-k3log') { const l = await setting('k3log-last', null); if (l) SpeedLog.share(l.name, l.txt); else toast('No speed log yet', 2000); }
  else if (act === 'clear-bios') { await DB.del('settings', 'gba-bios'); $('#bios-status').textContent = 'Not set: the built-in replacement is used.'; }
  else if (act === 'backup') await backupAll();
});

// ------------------------------------------------------------------ tap to walk (Pokémon Gen 1 + Gen 3)
// Tap a spot on the game screen: the core finds a path on the game's own map (from your ROM/RAM) and
// presses the D-pad for you. Any button you press stops it; menus, text and battles stop it too.
const TapWalk = {
  on: true, was: false,
  init() {
    $('#screen').addEventListener('pointerdown', (e) => {
      if (!this.on || !Player.game || !Core || !Core.m._k_walk_tap) return;
      e.preventDefault();
      if (!Core.m._k_walk_ok()) { if (!this.toldNo) { this.toldNo = true; toast('Tap to walk works in Pokémon Red, Blue, Yellow, PureRGB, Ruby, Sapphire, Emerald, FireRed, LeafGreen, Black, White, Black 2 and White 2'); } return; }
      const r = e.currentTarget.getBoundingClientRect();
      let x = Math.floor((e.clientX - r.left) / r.width * Player.w), y = Math.floor((e.clientY - r.top) / r.height * Player.h);
      if (Player.game.system === 'nds' && Player.dsSingle) { x = Math.floor((e.clientX - r.left) / r.width * 256); y = Math.floor((e.clientY - r.top) / r.height * 192) + 192 * Player.dsShow; }
      this.closeToss();
      // on a bag item: a short tap picks it (on release), a long press offers to toss it
      const item = Core.m._k_toss_name ? Core.m.UTF8ToString(Core.m._k_toss_name(x, y)) : '';
      if (item) {
        const id = e.pointerId, cx = e.clientX, cy = e.clientY;
        const t = setTimeout(() => { this.press = null; this.tossBox(item, x, y, cx, cy); }, 500);
        this.press = { id, x, y, t };
        return;
      }
      this.tap(x, y);
    });
    const release = (e) => {
      const p = this.press; if (!p || p.id !== e.pointerId) return;
      clearTimeout(p.t); this.press = null;
      if (e.type === 'pointerup') this.tap(p.x, p.y);
    };
    $('#screen').addEventListener('pointerup', release); $('#screen').addEventListener('pointercancel', release);
    // computer: right-click an item to toss it
    $('#screen').addEventListener('contextmenu', (e) => {
      e.preventDefault();
      if (!this.on || !Player.game || !Core || !Core.m._k_toss_name) return;
      const r = e.currentTarget.getBoundingClientRect();
      const x = Math.floor((e.clientX - r.left) / r.width * Player.w), y = Math.floor((e.clientY - r.top) / r.height * Player.h);
      const item = Core.m.UTF8ToString(Core.m._k_toss_name(x, y));
      if (item) this.tossBox(item, x, y, e.clientX, e.clientY);
    });
  },
  tap(x, y) {
    const msg = Core.m.UTF8ToString(Core.m._k_walk_tap(x, y));
    if (msg) toast(msg, /^Tap again/.test(msg) ? 2600 : 1600);
    this.was = !!Core.m._k_walk_active();
  },
  // the toss square: tap it to throw the item away (all of it), tap anywhere else to keep it
  tossBox(item, x, y, cx, cy) {
    this.closeToss();
    if (Pad.click) Pad.tick();
    const b = document.createElement('button');
    b.id = 'toss-box';
    b.textContent = '🗑 Toss ' + item + '?';
    b.style.cssText = 'position:fixed;z-index:60;padding:12px 16px;border-radius:12px;border:2px solid #ff8a7a;background:#3a1d1d;color:#fff;font:700 16px system-ui;box-shadow:0 4px 16px #0008';
    b.style.left = Math.max(8, Math.min(window.innerWidth - 220, cx - 90)) + 'px';
    b.style.top = Math.max(8, cy - 70) + 'px';
    b.addEventListener('pointerdown', (e) => {
      e.preventDefault(); e.stopPropagation(); this.closeToss();
      const msg = Core.m.UTF8ToString(Core.m._k_toss(x, y));
      toast(msg || 'Tossing ' + item + '…', 1400); this.was = !!Core.m._k_walk_active();
    });
    document.body.appendChild(b);
    setTimeout(() => { this.tossOff = (e) => { if (e.target !== b) this.closeToss(); }; document.addEventListener('pointerdown', this.tossOff, true); }, 0);
  },
  closeToss() {
    const b = document.getElementById('toss-box'); if (b) b.remove();
    if (this.tossOff) { document.removeEventListener('pointerdown', this.tossOff, true); this.tossOff = null; }
  },
  set(on) { this.on = on; document.body.classList.toggle('tapwalk', on); if (!on && Core && Core.m._k_walk_cancel) Core.m._k_walk_cancel(); },
  // after each shown frame: a marker on the target, and a note when a walk ends early
  draw(ctx) {
    if (!Core || !Core.m._k_walk_active) return;
    const act = !!Core.m._k_walk_active();
    if (act) {
      const m = Core.m._k_walk_marker();
      if (m && !(Player.dsSingle && Player.dsShow === 1)) {
        const x = (m & 0xFFFF) - 1024, y = (m >>> 16) - 1024, t = performance.now() / 160;
        ctx.save(); ctx.globalAlpha = 0.65 + 0.25 * Math.sin(t);
        ctx.strokeStyle = '#000'; ctx.lineWidth = 3; ctx.strokeRect(x + 1.5, y + 1.5, 13, 13);
        ctx.strokeStyle = '#ffd84a'; ctx.lineWidth = 1; ctx.strokeRect(x + 1.5, y + 1.5, 13, 13);
        ctx.restore();
      }
    } else if (this.was) {
      const why = Core.m.UTF8ToString(Core.m._k_walk_status());
      if (why && !/pressed a button/.test(why)) toast(why, /^Tap again/.test(why) ? 2600 : 1400);
    }
    this.was = act;
  },
};

// ------------------------------------------------------------------ Nintendo 3DS (Pokémon Ultra Sun)
// The 3DS core runs in a worker (k3ds-worker.js). This page sends buttons and the stylus, draws the frames it
// sends back, plays its sound and keeps its save folder in IndexedDB ('saves' store, key '3ds:<id>[@profile]').
// Keys (aes_keys.txt) are the player's own and stay in this phone's storage; nothing is uploaded anywhere.
const P3 = {
  on: false, w: null, game: null, touch: 0, tx: 0, ty: 0, files: new Map(), fps: 0, lastFrame: 0, sentKeys: -1,
  worker() { if (!this.w) { this.w = new Worker('k3ds-worker.js'); this.w.onmessage = (e) => this.msg(e.data); } return this.w; },
  // A box with a real file button: iPhones only open the file picker from a direct tap, so the button is in the box.
  askFile(text, label) {
    return new Promise((res) => {
      const bg = document.createElement('div');
      bg.style.cssText = 'position:fixed;inset:0;z-index:9998;background:#000a;display:flex;align-items:center;justify-content:center;padding:20px';
      bg.innerHTML = '<div style="background:#1c1f28;color:#e8eaf0;border-radius:14px;padding:18px;max-width:420px;font:16px system-ui;line-height:1.4"><p style="margin:0 0 14px"></p>' +
        '<div style="display:flex;gap:10px;justify-content:flex-end"><button style="background:none;border:0;color:#9aa3b5;font-size:16px;padding:8px 12px">Cancel</button>' +
        '<label style="background:#3a6fd8;color:#fff;border-radius:10px;padding:8px 14px;font-weight:700"><span></span><input type="file" hidden></label></div></div>';
      bg.querySelector('p').textContent = text; bg.querySelector('label span').textContent = label;
      const done = (f) => { bg.remove(); res(f); };
      bg.querySelector('button').onclick = () => done(null);
      bg.querySelector('input').onchange = (e) => done(e.target.files[0] || null);
      document.body.appendChild(bg);
    });
  },
  async keysFrom(file) {
    const t = await file.text();
    if (!/slot0x[0-9a-f]{2}key[xyn]\s*=/i.test(t)) { alert('That is not aes_keys.txt (it should have lines like slot0x25KeyX=...).'); return false; }
    await setSetting('ctr-keys', t);
    toast('3DS keys saved on this phone', 2500);
    return true;
  },
  // Copy a picked game into the app's storage on this phone: the game partition only, in 256 MB pieces, into the
  // app's private files (OPFS); if the phone refuses those, into IndexedDB. Resolves {kind, parts, partSize, size}
  // or {err}.
  copy(file, id, title) {
    const opfs = () => new Promise((res) => {
      if (!navigator.storage || !navigator.storage.getDirectory || window.K3_TEST_NOOPFS) { res({ err: 'no app file storage (OPFS) in this browser' }); return; }
      const w = new Worker('k3ds-worker.js');
      w.onmessage = (e) => {
        const m = e.data;
        if (m.t === 'copy') toast('Copying ' + title + ' into Kestrel… ' + Math.round(m.done * 100 / m.size) + '% (keep Kestrel open)', 60000);
        else if (m.t === 'copied') { w.terminate(); res({ kind: 'opfs', parts: m.parts, partSize: m.partSize, size: m.size }); }
        else if (m.t === 'copyfail') { w.terminate(); res({ err: m.msg + ' at ' + m.step + ', ' + Math.round(m.at / 1048576) + ' of ' + Math.round(m.size / 1048576) + ' MB' }); }
        else if (m.t === 'error') { w.terminate(); res({ err: m.msg }); }
      };
      w.onerror = (e) => { w.terminate(); res({ err: e.message || 'worker failed' }); };
      w.postMessage({ t: 'copy', file, name: '3ds-' + id, part: window.K3_TEST_PART || 0 });
    });
    const idb = async () => {
      const head = new Uint8Array(await file.slice(0, 0x200).arrayBuffer()), dv = new DataView(head.buffer);
      let start = 0, size = file.size;
      if (head[0x100] === 0x4E && head[0x103] === 0x44) { const o = dv.getUint32(0x120, true) * 0x200, n = dv.getUint32(0x124, true) * 0x200; if (n > 0x4000 && o + n <= file.size) { start = o; size = n; } }
      const PART = window.K3_TEST_PART || (256 << 20), parts = Math.ceil(size / PART);
      try {
        for (let i = 0; i < parts; i++) {
          toast('Saving ' + title + ' in Kestrel… ' + Math.round(i * 100 / parts) + '% (keep Kestrel open)', 60000);
          const blob = new Blob([await file.slice(start + i * PART, start + Math.min(size, (i + 1) * PART)).arrayBuffer()]);
          await DB.put('roms', blob, id + ':' + i);
        }
      } catch (e) {
        for (let i = 0; i < parts; i++) await DB.del('roms', id + ':' + i).catch(() => {});
        return { err: (e && (e.name + ': ' + e.message)) || String(e) };
      }
      return { kind: 'idb', parts, partSize: PART, size };
    };
    return (async () => {
      if (navigator.storage && navigator.storage.persist) { try { await navigator.storage.persist(); } catch (_) { /* ignore */ } }
      const a = await opfs();
      if (!a.err) return a;
      console.warn('3DS copy to app files failed:', a.err);
      const b = await idb();
      if (!b.err) return b;
      let room = '';
      try { const est = await navigator.storage.estimate(); room = ' Space Kestrel may use: ' + Math.round((est.quota - est.usage) / 1048576) + ' MB.'; } catch (_) { /* ignore */ }
      return { err: 'App files: ' + a.err + '. Database: ' + b.err + '.' + room };
    })();
  },
  // where the game's bytes come from this time: the stored pieces, or the file picked now (then copied if possible)
  async gameSource(g) {
    const st = g.store;
    if (st && st.parts) {
      try {
        const parts = [];
        if (st.kind === 'opfs') { const root = await navigator.storage.getDirectory(); for (let i = 0; i < st.parts; i++) parts.push(await (await root.getFileHandle('3ds-' + g.id + '.' + i)).getFile()); }
        else for (let i = 0; i < st.parts; i++) { const b = await DB.get('roms', g.id + ':' + i); if (!b) throw new Error('missing piece ' + i); parts.push(b); }
        return { parts, partSize: st.partSize, size: st.size };
      } catch (e) { console.warn('stored 3DS game unreadable', e); }
    }
    if (g.opfs) {
      try { const root = await navigator.storage.getDirectory(); return { file: await (await root.getFileHandle(g.opfs)).getFile() }; }
      catch (e) { /* gone */ }
    }
    const f = await this.askFile('Pick ' + g.name + ' (the .3ds file). Kestrel will try to keep a copy so you only do this once.', 'Choose game file');
    if (!f) return null;
    const r = await this.copy(f, g.id, g.name);
    if (!r.err) { g.store = r; g.pick = false; g.opfs = null; await DB.put('games', g); toast(g.name + ' is now kept in Kestrel', 3000); return this.gameSource(g); }
    alert('Kestrel could not keep a copy of ' + g.name + ' on this phone, so this time it plays from the file you picked.\n\n' + r.err);
    return { file: f };
  },
  async start(game) {
    let keys = await setting('ctr-keys', '');
    if (!keys) {
      const f = await this.askFile('3DS games need your keys file, aes_keys.txt (from your own 3DS, or from your 3DS emulator\'s sysdata folder). It stays on this phone.', 'Choose aes_keys.txt');
      if (!f || !(await this.keysFrom(f))) return;
      keys = await setting('ctr-keys', '');
    }
    const src = await this.gameSource(game);
    if (!src) return;
    this.game = game; this.on = true;
    Player.game = game; Player.skey = '3ds:' + await Profiles.saveKey(game);
    Player.profile = (await Profiles.current()).name;
    const saved = await DB.get('saves', Player.skey);
    this.files = new Map(saved && saved.files ? saved.files.map((f) => [f.p, f.d]) : []);
    game.played = Date.now(); await DB.put('games', game);
    Player.w = 400; Player.h = 480; Player.fps = 59.83;
    Player.dsShow = await setting('dsShow', 1);
    const cv = $('#screen'); cv.width = 400; cv.height = 480;
    Player.ctx2d = cv.getContext('2d'); Player.img = Player.ctx2d.createImageData(400, 480);
    document.body.classList.toggle('gba', true); document.body.classList.toggle('nds', true);
    document.querySelectorAll('.shoulder').forEach((b) => b.style.visibility = 'visible');
    $('#library').classList.add('hidden'); $('#player').classList.remove('hidden');
    $('#menu-title').textContent = game.name;
    $('#play-title').textContent = game.name + (Player.profile && Player.profile !== 'Player 1' ? '  ·  ' + Player.profile : '');
    Player.layout();
    Audio.clear();
    toast('Starting ' + game.name + '… (the first start takes a while)', 6000);
    await SpeedLog.begin(game);
    this.worker().postMessage({ t: 'start', skip: await setting('frameSkip', true), file: src.file, parts: src.parts, partSize: src.partSize, size: src.size, keys, user: [...this.files].map(([p, d]) => ({ p, d })) });
    this.loop();
  },
  msg(m) {
    if (m.t === 'frame') {
      Player.img.data.set(new Uint8ClampedArray(m.px)); this.fresh = true; this.fps = m.fps;
      this.showFps(m); SpeedLog.frame(m);
      if (m.audio && Audio.enabled) Audio.push(this.resample(new Int16Array(m.audio)));
    } else if (m.t === 'save') {
      for (const f of m.files) this.files.set(f.p, f.d);
      DB.put('saves', { files: [...this.files].map(([p, d]) => ({ p, d })), updated: Date.now() }, Player.skey);
    } else if (m.t === 'ready') toast(this.game.name + ' is running. The lower screen is the touch screen.', 3000);
    else if (m.t === 'error') { alert('Kestrel could not run this 3DS game: ' + m.msg); this.quit(); }
    else if (m.t === 'stopped') { alert('The game stopped: ' + (m.reason || 'unknown reason')); }
  },
  // small speed readout in the corner (the 3DS runs at 60 frames a second on a real one)
  showFps(m) {
    const now = performance.now();
    if (now - (this.fpsShown || 0) < 1000) return;
    this.fpsShown = now;
    let el = document.getElementById('k3fps');
    if (!el) {
      el = document.createElement('div'); el.id = 'k3fps';
      el.style.cssText = 'position:fixed;top:calc(env(safe-area-inset-top) + 4px);left:8px;z-index:50;font:12px system-ui;color:#fff;background:#0008;padding:2px 6px;border-radius:6px;pointer-events:none';
      document.body.appendChild(el);
    }
    el.textContent = Math.round(m.fps || 0) + ' fps' + (m.threads > 1 ? ' · ' + m.threads + ' cores' : '') + (m.skip ? ' · skip ' + m.skip : '') +
      (SpeedLog.rows ? ' · ● log ' + Math.floor(SpeedLog.rows.length / 60) + ':' + String(SpeedLog.rows.length % 60).padStart(2, '0') : '');
  },
  loop() {
    const step = () => {
      if (!this.on) return;
      this.raf = requestAnimationFrame(step);
      const k = Pad.poll();
      const key = k | (this.touch << 20) | (this.tx << 21);
      if (key !== this.sentKeys || this.ty !== this.sentY) { this.sentKeys = key; this.sentY = this.ty; this.w.postMessage({ t: 'input', k, touch: this.touch, x: this.tx, y: this.ty }); }
      if (this.fresh) { this.fresh = false; Player.blit(); SpeedLog.drew(); }
    };
    this.raf = requestAnimationFrame(step);
  },
  // the 3DS mixes at 32728 Hz stereo; the phone plays at its own rate (linear interpolation, phase kept across calls)
  rs: 0, rl: 0, rr: 0,
  resample(src) {
    const step = 32728 / Audio.rate(), n = src.length >> 1, out = [];
    let p = this.rs;
    while (p < n) {
      const i = Math.floor(p), f = p - i;
      const l0 = i > 0 ? src[2 * i - 2] : this.rl, r0 = i > 0 ? src[2 * i - 1] : this.rr;
      out.push(l0 + (src[2 * i] - l0) * f, r0 + (src[2 * i + 1] - r0) * f);
      p += step;
    }
    this.rs = p - n; if (n) { this.rl = src[2 * n - 2]; this.rr = src[2 * n - 1]; }
    return Int16Array.from(out);
  },
  pause() { if (this.w) this.w.postMessage({ t: 'pause' }); },
  resume() { if (this.w) this.w.postMessage({ t: 'resume' }); },
  async quit() {
    if (!this.on) return;
    this.on = false; cancelAnimationFrame(this.raf);
    SpeedLog.finish(false);
    const fe = document.getElementById('k3fps'); if (fe) fe.remove();
    if (this.w) {
      await new Promise((res) => { const w = this.w, t = setTimeout(res, 3000); w.onmessage = (e) => { this.msg(e.data); if (e.data.t === 'closed') { clearTimeout(t); res(); } }; w.postMessage({ t: 'quit' }); });
      this.w.terminate(); this.w = null;
    }
    Player.game = null; this.game = null;
    $('#player').classList.add('hidden'); $('#library').classList.remove('hidden');
    Library.render();
  },
};

// ------------------------------------------------------------------ 3DS speed log (Settings, off by default)
// Records one line a second for 10 minutes of 3DS play: speed, emulation time per frame, skip level, cores,
// memory, and how often the phone drew. Kept on this phone; "Share" sends the file to Files, Mail, etc.
const SpeedLog = {
  LEN: 600, rows: null, t0: 0, draws: 0, got: 0, info: null,
  async begin(game) {
    this.rows = null;
    if (!(await setting('k3log', false))) return;
    const n = navigator, sc = window.screen || {};
    let batt = '';
    try { if (n.getBattery) { const b = await n.getBattery(); batt = Math.round(b.level * 100) + '%' + (b.charging ? ' charging' : ''); } } catch (_) { /* none */ }
    this.info = {
      app: APP_VERSION, game: game.name, started: new Date().toISOString(), ua: n.userAgent, cpus: n.hardwareConcurrency || '?',
      ramGB: n.deviceMemory || '?', screen: (sc.width || '?') + 'x' + (sc.height || '?') + ' @' + (window.devicePixelRatio || 1),
      isolated: !!window.crossOriginIsolated, frameSkip: await setting('frameSkip', true), battery: batt || '?',
    };
    this.rows = []; this.t0 = performance.now(); this.draws = 0; this.got = 0;
    toast('Speed log: recording 10 minutes of play', 2500);
  },
  frame(m) {
    if (!this.rows) return;
    this.got++;
    if (!m.st) return;
    const st = m.st, mem = performance.memory ? Math.round(performance.memory.usedJSHeapSize / 1048576) : '';
    this.rows.push([((performance.now() - this.t0) / 1000).toFixed(1), st.fps.toFixed(1), st.emuAvg.toFixed(2), st.emuMax.toFixed(1),
      st.skip, st.threads, st.mt ? 1 : 0, Math.round(st.heapMB), mem, this.got, this.draws, document.hidden ? 1 : 0]);
    this.got = 0; this.draws = 0;
    if (this.rows.length >= this.LEN) this.finish(true);
  },
  drew() { if (this.rows) this.draws++; },
  text() {
    const r = this.rows, f = r.map((x) => +x[1]).sort((a, b) => a - b), q = (p) => f.length ? f[Math.min(f.length - 1, Math.floor(p * f.length))] : 0;
    const skips = [0, 1, 2].map((k) => r.length ? Math.round(100 * r.filter((x) => x[4] === k).length / r.length) : 0);
    const head = Object.entries(this.info).map(([k, v]) => '# ' + k + ': ' + v);
    head.push('# seconds logged: ' + r.length, '# fps median ' + q(0.5) + ', low 10% ' + q(0.1) + ', high ' + q(0.99) + ' (a real 3DS = 60)',
      '# time at skip 0/1/2: ' + skips.join('% / ') + '%',
      '# columns: t s | fps (game frames/s) | emu ms avg | emu ms max | skip | cores | threaded core | wasm MB | js MB | pictures got | pictures drawn | app hidden');
    return head.join('\n') + '\nt,fps,emu_ms,emu_ms_max,skip,cores,mt,wasm_mb,js_mb,got,drawn,hidden\n' + r.map((x) => x.join(',')).join('\n') + '\n';
  },
  async finish(full) {
    if (!this.rows) return;
    const r = this.rows; this.rows = null;
    if (r.length < 10) return;
    this.rows = r; const txt = this.text(); this.rows = null;
    const name = 'kestrel-3ds-speed-' + new Date().toISOString().slice(0, 16).replace(/[:T]/g, '-') + '.txt';
    await setSetting('k3log-last', { name, txt });
    $('#k3log-status').textContent = 'Last log: ' + name;
    this.offer(name, txt, 'Speed log ready (' + Math.max(1, Math.round(r.length / 60)) + ' min)');
  },
  // sharing needs a tap, so it is a button in a small box
  offer(name, txt, msg) {
    const bg = document.createElement('div');
    bg.style.cssText = 'position:fixed;left:50%;bottom:calc(env(safe-area-inset-bottom) + 16px);transform:translateX(-50%);z-index:9998;background:#1c1f28;color:#e8eaf0;border-radius:12px;padding:10px 12px;font:15px system-ui;display:flex;gap:10px;align-items:center;box-shadow:0 4px 18px #0008';
    bg.innerHTML = '<span style="white-space:nowrap"></span><button style="background:#3a6fd8;color:#fff;border:0;border-radius:8px;padding:6px 12px;font-weight:700">Share</button><button style="background:none;border:0;color:#9aa3b5;font-size:18px">✕</button>';
    bg.querySelector('span').textContent = msg;
    const [sh, x] = bg.querySelectorAll('button');
    sh.onclick = () => { this.share(name, txt); bg.remove(); };
    x.onclick = () => bg.remove();
    document.body.appendChild(bg);
    setTimeout(() => bg.remove(), 30000);
  },
  async share(name, txt) {
    const file = new File([txt], name, { type: 'text/plain' });
    try { if (navigator.canShare && navigator.canShare({ files: [file] })) { await navigator.share({ files: [file], title: name }); return; } } catch (e) { if (e && e.name === 'AbortError') return; }
    const a = document.createElement('a'); a.href = URL.createObjectURL(file); a.download = name; document.body.appendChild(a); a.click();
    setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 5000);
  },
};

// ------------------------------------------------------------------ DS touch screen (lower screen = stylus)
// The finger is the stylus: press, drag and lift on the lower screen. Taps on the upper screen go to
// tap-to-walk (Pokémon) instead.
const DsTouch = {
  id: null,
  init() {
    const cv = $('#screen');
    // canvas pixel -> DS coordinates (y 0..383, lower screen from 192)
    const pos = (e) => {
      const r = cv.getBoundingClientRect(), x = Math.floor((e.clientX - r.left) / r.width * 256);
      if (Player.dsSingle) return [x, Math.floor((e.clientY - r.top) / r.height * 192) + 192 * Player.dsShow];
      return [x, Math.floor((e.clientY - r.top) / r.height * 384)];
    };
    // 3DS: canvas 400x480 (touch screen 320x240 at x 40, y 240), or in landscape the touch screen alone (320x240)
    const pos3 = (e) => {
      const r = cv.getBoundingClientRect();
      if (Player.dsSingle) return Player.dsShow ? [Math.floor((e.clientX - r.left) / r.width * 320), Math.floor((e.clientY - r.top) / r.height * 240)] : null;
      const x = Math.floor((e.clientX - r.left) / r.width * 400) - 40, y = Math.floor((e.clientY - r.top) / r.height * 480) - 240;
      return y >= 0 && x >= 0 && x < 320 ? [x, y] : null;
    };
    const set3 = (p) => { P3.touch = 1; P3.tx = Math.max(0, Math.min(319, p[0])); P3.ty = Math.max(0, Math.min(239, p[1])); };
    cv.addEventListener('pointerdown', (e) => {
      if (P3.on) {
        const p = pos3(e); if (!p) return;
        e.preventDefault(); e.stopImmediatePropagation();
        this.id = e.pointerId; try { cv.setPointerCapture(e.pointerId); } catch (_) {}
        set3(p); if (Pad.click) Pad.tick(); return;
      }
      if (!Player.game || Player.game.system !== 'nds' || !Core) return;
      const [x, y] = pos(e);
      if (y < 192) return; // upper screen: tap to walk handles it
      e.preventDefault(); e.stopImmediatePropagation();
      this.id = e.pointerId; try { cv.setPointerCapture(e.pointerId); } catch (_) {}
      if (Core.m._k_walk_cancel) Core.m._k_walk_cancel();
      Core.m._k_touch(1, Math.max(0, Math.min(255, x)), Math.max(0, Math.min(191, y - 192)));
      if (Pad.click) Pad.tick();
    }, { capture: true });
    cv.addEventListener('pointermove', (e) => {
      if (P3.on) { if (e.pointerId === this.id) { const p = pos3(e); if (p) set3(p); } return; }
      if (e.pointerId !== this.id || !Core) return;
      const [x, y] = pos(e); Core.m._k_touch(1, Math.max(0, Math.min(255, x)), Math.max(0, Math.min(191, y - 192)));
    });
    const up = (e) => { if (e.pointerId !== this.id) return; this.id = null; if (P3.on) { P3.touch = 0; return; } if (Core) Core.m._k_touch(0, 0, 0); };
    cv.addEventListener('pointerup', up); cv.addEventListener('pointercancel', up);
    const swap = (e) => { e.preventDefault(); e.stopPropagation(); Player.dsSwap(); };
    $('#pip').addEventListener('pointerdown', swap); $('#btn-swap').addEventListener('pointerdown', swap);
    for (const el of [$('#pip'), $('#btn-swap')]) el.addEventListener('touchstart', (e) => e.stopPropagation(), { passive: true });
  },
};

// ------------------------------------------------------------------ boot
(async function boot() {
  await DB.open();
  Pad.init();
  Pad.click = await setting('click', false);
  Pad.setMode(await setting('padMode', 'dpad'));
  DsTouch.init(); TapWalk.init(); TapWalk.set(!!(await setting('tapWalk', true)));
  document.body.classList.toggle('land-big', !!(await setting('landBig', false)));
  const relayDefault = window.KESTREL_RELAY || '';
  if (relayDefault && !(await setting('relay', ''))) await setSetting('relay', relayDefault);
  const standalone = window.matchMedia('(display-mode: standalone)').matches || navigator.standalone;
  if (!standalone && /iPhone|iPad|iPod/.test(navigator.userAgent)) $('#install-hint').classList.remove('hidden');
  await Library.render();
  await ProfileUI.startup();
  BackupNudge.check().catch(() => {});
  if (!(await setting('setupShown', false)) && !(await DB.all('games')).length) { await setSetting('setupShown', true); Setup.open(); }
  if ('serviceWorker' in navigator && location.protocol !== 'file:') {
    navigator.serviceWorker.register('sw.js').then((r) => r.update()).catch(() => {});
    // the app's own service worker adds the headers that let the 3DS use every core; a page opened before it was
    // in charge doesn't have them yet, so reload once (only while nothing is running)
    const iso = () => {
      if (window.crossOriginIsolated || !navigator.serviceWorker.controller || Player.game) return;
      if (sessionStorage.getItem('coi-reload')) return;
      sessionStorage.setItem('coi-reload', '1'); location.reload();
    };
    iso(); navigator.serviceWorker.addEventListener('controllerchange', iso);
  }
  document.addEventListener('touchstart', () => Audio.ctx && Audio.ctx.state !== 'running' && Audio.ctx.resume(), { passive: true });
})();
