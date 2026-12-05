// Kestrel web app: library, player, touch controls, saves (IndexedDB), link cable relay.
'use strict';

const $ = (s) => document.querySelector(s);
const KEY = { A: 1, B: 2, SELECT: 4, START: 8, RIGHT: 16, LEFT: 32, UP: 64, DOWN: 128, R: 256, L: 512 };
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

// ------------------------------------------------------------------ helpers
async function sha1hex(buf) {
  const h = await crypto.subtle.digest('SHA-1', buf);
  return [...new Uint8Array(h)].map((b) => b.toString(16).padStart(2, '0')).join('');
}
function detectSystem(name, u8) {
  if (/\.gba$/i.test(name)) return 'gba';
  if (u8.length > 0xC0 && u8[0xB2] === 0x96 && u8.length >= 0x100000 && !(u8[0x104] === 0xCE && u8[0x105] === 0xED)) return 'gba';
  if (u8.length > 0x150) return (u8[0x143] & 0x80) ? 'gbc' : 'gb';
  return null;
}
function romTitle(sys, u8) {
  let t = '';
  const [a, b] = sys === 'gba' ? [0xA0, 0xAC] : [0x134, 0x144];
  for (let i = a; i < b; i++) { const c = u8[i]; if (!c) break; if (c >= 32 && c < 127) t += String.fromCharCode(c); }
  return t.trim();
}
function gbRomKey(u8) {
  let t = '';
  for (let i = 0x134; i < 0x144; i++) { const c = u8[i]; if (!c) break; if (c >= 32 && c < 127) t += String.fromCharCode(c); }
  t = t.replace(/ +$/, '');
  return t + '-' + u8[0x14E].toString(16).padStart(2, '0') + u8[0x14F].toString(16).padStart(2, '0');
}
function niceName(file) { return file.replace(/\.(gba|gbc|gb|zip)$/i, '').replace(/[_]+/g, ' ').trim(); }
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
  Core = {
    m,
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
  init() {
    const pad = $('#pad');
    const update = (e) => {
      e.preventDefault();
      let k = 0; let ff = false;
      for (const t of e.touches) {
        const el = document.elementFromPoint(t.clientX, t.clientY);
        if (!el) continue;
        const dp = el.closest('#dpad');
        if (dp) {
          const r = dp.getBoundingClientRect();
          const dx = t.clientX - (r.left + r.width / 2), dy = t.clientY - (r.top + r.height / 2);
          const dead = r.width * 0.12;
          if (Math.hypot(dx, dy) > dead) {
            const ang = Math.atan2(dy, dx) * 180 / Math.PI; // -180..180, 0 = right
            if (ang > -67.5 && ang < 67.5) k |= KEY.RIGHT;
            if (ang > 112.5 || ang < -112.5) k |= KEY.LEFT;
            if (ang > 22.5 && ang < 157.5) k |= KEY.DOWN;
            if (ang < -22.5 && ang > -157.5) k |= KEY.UP;
          }
          continue;
        }
        const b = el.closest('[data-key]');
        if (b) k |= +b.dataset.key;
        if (el.closest('#btn-ff')) ff = true;
      }
      if (k & ~this.touchKeys && this.click) this.tick();
      this.touchKeys = k; this.ff = ff;
      this.render();
    };
    for (const ev of ['touchstart', 'touchmove', 'touchend', 'touchcancel']) pad.addEventListener(ev, update, { passive: false });
    // mouse (desktop testing)
    let mouseDown = false;
    const mouse = (e) => {
      if (e.type === 'mousedown') mouseDown = true;
      if (e.type === 'mouseup') mouseDown = false;
      update({ preventDefault() {}, touches: mouseDown ? [{ clientX: e.clientX, clientY: e.clientY }] : [] });
    };
    pad.addEventListener('mousedown', mouse); window.addEventListener('mouseup', mouse); pad.addEventListener('mousemove', (e) => mouseDown && mouse(e));
    // keyboard
    const map = { ArrowRight: KEY.RIGHT, ArrowLeft: KEY.LEFT, ArrowUp: KEY.UP, ArrowDown: KEY.DOWN, x: KEY.A, z: KEY.B,
      a: KEY.L, s: KEY.R, Enter: KEY.START, Backspace: KEY.SELECT, Shift: KEY.SELECT };
    window.addEventListener('keydown', (e) => { if (!Player.game) return;
      if (Player.naming && !e.key.startsWith('Arrow') && e.key !== 'Enter') { // typing a name: keys are letters, not buttons
        if (e.target.id === 'type-input' || e.ctrlKey || e.metaKey) return;
        if (e.key.length === 1) { Core.m._k_name_type(e.key.charCodeAt(0)); e.preventDefault(); return; }
        if (e.key === 'Backspace') { Core.m._k_name_back(); e.preventDefault(); return; }
        return;
      } if (map[e.key]) { this.kbKeys |= map[e.key]; e.preventDefault(); } if (e.key === 'Tab') { this.ff = true; e.preventDefault(); } this.render(); });
    window.addEventListener('keyup', (e) => { if (map[e.key]) this.kbKeys &= ~map[e.key]; if (e.key === 'Tab') this.ff = false; this.render(); });
    // gamepads
    window.addEventListener('gamepadconnected', () => toast('Controller connected'));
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
      if (b(1) || b(3)) gk |= KEY.A; if (b(0) || b(2)) gk |= KEY.B;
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
    $('#btn-ff').classList.toggle('on', this.ff);
  },
};

// ------------------------------------------------------------------ link cable
const Link = {
  ws: null, host: false, up: false, code: '',
  status(msg) { $('#link-status').textContent = msg; },
  async relayUrl() { return (await setting('relay', '')) || ''; },
  async connect(host, code) {
    this.close();
    let base = await this.relayUrl();
    if (!base) { this.status('Set the link relay address in Settings first.'); return; }
    base = base.replace(/\/+$/, '');
    if (!code) code = Array.from(crypto.getRandomValues(new Uint8Array(4)), (b) => 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'[b % 32]).join('');
    code = code.toUpperCase().trim();
    this.code = code; this.host = host;
    const ws = new WebSocket(`${base}/room/${encodeURIComponent(code)}?role=${host ? 'host' : 'join'}`);
    ws.binaryType = 'arraybuffer';
    this.ws = ws;
    this.status(host ? `Room ${code}: waiting for your partner to join…` : `Joining room ${code}…`);
    ws.onmessage = (e) => {
      if (typeof e.data === 'string') {
        let msg; try { msg = JSON.parse(e.data); } catch { return; }
        if (msg.type === 'peer' && msg.state === 'joined') { this.setUp(true); }
        else if (msg.type === 'peer' && msg.state === 'left') { this.setUp(false); this.status(`Room ${code}: partner left. Waiting…`); }
        else if (msg.type === 'error') { this.status(msg.message || 'Relay error'); }
        return;
      }
      const u8 = new Uint8Array(e.data);
      if (!Core) return;
      for (let i = 0; i + 1 < u8.length; i += 2) Core.m._k_link_in(u8[i], u8[i + 1]);
    };
    ws.onclose = () => { if (this.ws === ws) { this.setUp(false); this.ws = null; this.status('Disconnected'); } };
    ws.onerror = () => this.status('Could not reach the relay.');
  },
  setUp(up) {
    this.up = up;
    if (Core) Core.m._k_link_state(up ? 1 : 0, this.host ? 1 : 0);
    $('#link-badge').classList.toggle('hidden', !up);
    if (up) { this.status(`Connected (room ${this.code}). Talk to the Cable Club attendant.`); toast('Link cable connected'); }
  },
  pump() {
    if (!this.ws || !Core) return;
    const p = Core.m._k_link_out(), n = Core.m._k_out_len();
    if (n && this.up && this.ws.readyState === 1) this.ws.send(Core.m.HEAPU8.slice(p, p + n));
  },
  close() { if (this.ws) { const w = this.ws; this.ws = null; w.close(); } this.setUp(false); },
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
    if (game.system === 'gba') return;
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
    this.enabled = await setting('cheats:' + game.id, []);
    this.apply();
  },
  apply() {
    if (!Core) return;
    Core.m._k_cheat_clear();
    if (!this.list) return 0;
    let n = 0;
    for (const c of this.list.cheats) if (this.enabled.includes(c.name)) {
      for (const code of c.codes) { const p = Core.m.stringToNewUTF8(code); Core.m._k_cheat_add(p); Core.m._free(p); }
      n++;
    }
    return n;
  },
  render(filter = '') {
    const box = $('#cheat-list'); box.innerHTML = '';
    if (!this.list) { box.innerHTML = '<p class="small">No cheat list for this game yet.</p>'; return; }
    for (const c of this.list.cheats) {
      if (filter && !(c.name + ' ' + c.cat).toLowerCase().includes(filter.toLowerCase())) continue;
      const l = document.createElement('label');
      const cb = document.createElement('input'); cb.type = 'checkbox'; cb.checked = this.enabled.includes(c.name);
      cb.onchange = async () => {
        this.enabled = cb.checked ? [...this.enabled, c.name] : this.enabled.filter((x) => x !== c.name);
        await setSetting('cheats:' + Player.game.id, this.enabled);
        const n = this.apply(); toast(n ? `${n} cheat(s) on` : 'Cheats off');
      };
      const nm = document.createElement('span'); nm.textContent = c.name;
      const cat = document.createElement('span'); cat.className = 'cat'; cat.textContent = c.cat;
      l.append(cb, nm, cat); box.appendChild(l);
    }
  },
};

// ------------------------------------------------------------------ player
const Player = {
  game: null, running: false, raf: 0, last: 0, acc: 0, ctx2d: null, img: null, w: 160, h: 144,
  saveTimer: 0, slot: 1, naming: false, nameTick: 0,
  async start(game) {
    await Audio.init();
    await loadCore();
    const rom = await DB.get('roms', game.id);
    if (!rom) { alert('This game file is missing. Remove it and add it again.'); return; }
    let bios = null;
    if (game.system === 'gba') { const b = await setting('gba-bios', null); if (b) bios = new Uint8Array(b); }
    if (!Core.load(new Uint8Array(rom), game.system, bios)) { alert('Kestrel could not start this file.'); return; }
    Core.m._k_set_rate(Audio.rate());
    const sav = await DB.get('saves', game.id);
    if (sav && Core.m._k_has_save()) Core.setSave(new Uint8Array(sav.data));
    this.game = game;
    game.played = Date.now(); await DB.put('games', game);
    this.w = Core.m._k_width(); this.h = Core.m._k_height();
    const cv = $('#screen'); cv.width = this.w; cv.height = this.h;
    this.ctx2d = cv.getContext('2d'); this.img = this.ctx2d.createImageData(this.w, this.h);
    document.body.classList.toggle('gba', game.system === 'gba');
    document.querySelectorAll('.shoulder').forEach((b) => b.style.visibility = game.system === 'gba' ? 'visible' : 'hidden');
    $('#library').classList.add('hidden'); $('#player').classList.remove('hidden');
    $('#menu-title').textContent = game.name;
    this.layout();
    await Cheats.forGame(game);
    if (Link.up) Core.m._k_link_state(1, Link.host ? 1 : 0);
    Audio.clear();
    this.resume();
    clearInterval(this.saveTimer);
    this.saveTimer = setInterval(() => this.flushSave(), 3000);
  },
  layout() {
    const wrap = $('#screen-wrap'), cv = $('#screen');
    const land = window.matchMedia('(orientation: landscape) and (max-height: 600px)').matches;
    const W = window.innerWidth, H = window.innerHeight;
    let maxW = W, maxH = land ? H : H * 0.48;
    let s = Math.min(maxW / this.w, maxH / this.h);
    if (s >= 2) s = Math.floor(s * 2) / 2; // crisp-ish
    cv.style.width = Math.floor(this.w * s) + 'px'; cv.style.height = Math.floor(this.h * s) + 'px';
    wrap.style.height = land ? '' : Math.floor(this.h * s + 8) + 'px';
  },
  resume() {
    if (!this.game || this.running) return;
    this.running = true; this.last = performance.now(); this.acc = 0;
    if (Audio.ctx && Audio.ctx.state !== 'running') Audio.ctx.resume();
    const loop = (t) => {
      if (!this.running) return;
      this.raf = requestAnimationFrame(loop);
      let dt = Math.min(0.1, (t - this.last) / 1000); this.last = t;
      const ff = Pad.ff || Pad.ffPad;
      this.acc += dt * FPS * (ff ? 3 : 1);
      // keep audio fed: nudge the frame count by the device buffer level
      if (!ff && Audio.ready && Audio.enabled) {
        const frames = Audio.level / (Audio.rate() / FPS);
        if (frames < 2) this.acc += 0.5; else if (frames > 7) this.acc -= 0.5;
      }
      let n = Math.min(Math.floor(this.acc), ff ? 8 : 3);
      this.acc -= Math.floor(this.acc);
      if (n > 0) {
        Core.m._k_set_keys(Pad.poll());
        for (let i = 0; i < n; i++) {
          Core.m._k_run_frame();
          Link.pump();
        }
        const len = Core.m._k_audio_len();
        if (len) {
          if (!ff) { const p = Core.m._k_audio() >> 1; Audio.push(Core.m.HEAP16.subarray(p, p + len)); }
          Core.m._k_audio_clear();
        }
        if (++this.nameTick % 10 === 0) {
          const n = !!Core.m._k_name_active();
          if (n !== this.naming) { this.naming = n; $('#btn-type').classList.toggle('hidden', !n); if (!n) $('#type-input').blur(); }
        }
        const fp = Core.m._k_frame();
        this.img.data.set(Core.m.HEAPU8.subarray(fp, fp + this.w * this.h * 4));
        this.ctx2d.putImageData(this.img, 0, 0);
      }
    };
    this.raf = requestAnimationFrame(loop);
  },
  pause() { this.running = false; cancelAnimationFrame(this.raf); this.flushSave(); },
  async flushSave(force) {
    if (!this.game || !Core || !Core.m._k_has_save()) return;
    if (!force && !Core.m._k_save_dirty()) return;
    const data = Core.save();
    await DB.put('saves', { data: data.buffer, updated: Date.now() }, this.game.id);
  },
  async quit() {
    this.pause();
    await this.flushSave(true);
    clearInterval(this.saveTimer);
    this.game = null;
    $('#player').classList.add('hidden'); $('#library').classList.remove('hidden');
    Library.render();
  },
  async saveState() {
    const st = Core.state();
    if (!st.length) { toast('Save states are not available for this system yet'); return; }
    await DB.put('states', { data: st.buffer, updated: Date.now() }, this.game.id + ':' + this.slot);
    toast('Saved state ' + this.slot);
  },
  async loadState() {
    const st = await DB.get('states', this.game.id + ':' + this.slot);
    if (!st) { toast('No state in slot ' + this.slot); return; }
    toast(Core.setState(new Uint8Array(st.data)) ? 'Loaded state ' + this.slot : 'That state could not be loaded');
    Audio.clear();
  },
};
window.addEventListener('resize', () => Player.game && Player.layout());
document.addEventListener('visibilitychange', () => {
  if (document.hidden) { if (Player.game) Player.pause(); }
  else if (Player.game && $('#menu-sheet').classList.contains('hidden') && $('#link-sheet').classList.contains('hidden') && $('#cheat-sheet').classList.contains('hidden')) Player.resume();
});
window.addEventListener('pagehide', () => Player.flushSave());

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
$('#type-input').addEventListener('keydown', (e) => { if (e.key === 'Enter') { Core.m._k_name_done(); e.target.blur(); e.preventDefault(); } });

// ------------------------------------------------------------------ library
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
      c.append(top, meta);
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
    let name = file.name, buf = await file.arrayBuffer();
    if (/\.zip$/i.test(name)) { const r = await unzipFirstRom(buf); name = r.name; buf = r.data; }
    const u8 = new Uint8Array(buf);
    const system = detectSystem(name, u8);
    if (!system) { alert('That does not look like a Game Boy or Game Boy Advance game file.'); return; }
    const id = await sha1hex(buf);
    const existing = await DB.get('games', id);
    const g = existing || { id, name: niceName(name) || romTitle(system, u8), system, size: u8.length, added: Date.now(), played: 0 };
    g.romKey = system === 'gba' ? romTitle(system, u8) : gbRomKey(u8);
    await DB.put('roms', buf, id);
    await DB.put('games', g);
    if (navigator.storage && navigator.storage.persist) navigator.storage.persist();
    this.render();
  },
};

// ------------------------------------------------------------------ wiring
async function exportSave(g) {
  if (Player.game && Player.game.id === g.id) await Player.flushSave(true);
  const s = await DB.get('saves', g.id);
  if (!s) { alert('No save for this game yet.'); return; }
  await shareOrDownload(new Uint8Array(s.data), g.name.replace(/[\\/:*?"<>|]/g, '') + '.sav');
}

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
  else if (act === 'export-save') exportSave(g);
  else if (act === 'import-save') {
    const f = await pickFile($('#file-save')); if (!f) return;
    const old = await DB.get('saves', g.id);
    if (old && !confirm('Replace the current save for ' + g.name + '? (Export it first if you want to keep it.)')) return;
    await DB.put('saves', { data: await f.arrayBuffer(), updated: Date.now() }, g.id);
    alert('Save imported.');
  } else if (act === 'rename') {
    const n = prompt('Name', g.name); if (n && n.trim()) { g.name = n.trim(); await DB.put('games', g); Library.render(); closeSheets(); }
  } else if (act === 'delete') {
    if (!confirm('Remove ' + g.name + ' and its save from Kestrel on this device? Export the save first if you want to keep it.')) return;
    await DB.del('games', g.id); await DB.del('roms', g.id); await DB.del('saves', g.id);
    for (let s = 1; s <= 5; s++) await DB.del('states', g.id + ':' + s);
    closeSheets(); Library.render();
  }
});

$('#btn-menu').addEventListener('click', () => { Player.pause(); openSheet('#menu-sheet'); $('#menu-sheet [data-act=sound]').textContent = 'Sound: ' + (Audio.enabled ? 'on' : 'off'); });
$('#btn-menu').addEventListener('touchstart', (e) => e.stopPropagation(), { passive: true });
$('#state-slot').addEventListener('change', (e) => { Player.slot = +e.target.value; });
$('#menu-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  if (act === 'resume') { closeSheets(); Player.resume(); }
  else if (act === 'state-save') { await Player.saveState(); closeSheets(); Player.resume(); }
  else if (act === 'state-load') { await Player.loadState(); closeSheets(); Player.resume(); }
  else if (act === 'link') { openSheet('#link-sheet'); if (!Link.ws) Link.status((await Link.relayUrl()) ? 'Not connected' : 'Set the link relay address in Settings first.'); }
  else if (act === 'cheats') { Cheats.render(); openSheet('#cheat-sheet'); }
  else if (act === 'sound') { Audio.enabled = !Audio.enabled; Audio.clear(); e.target.textContent = 'Sound: ' + (Audio.enabled ? 'on' : 'off'); }
  else if (act === 'export-save') exportSave(Player.game);
  else if (act === 'reset') { if (confirm('Restart the game? Unsaved progress is lost.')) { await Player.flushSave(true); closeSheets(); const g = Player.game; Player.pause(); Player.game = null; Player.start(g); } }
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
$('#cheat-sheet').addEventListener('click', (e) => { if (e.target.dataset && e.target.dataset.act === 'close') { closeSheets(); Player.resume(); } });
$('#file-cht').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  const text = await f.text();
  await setSetting('cht:' + Player.game.id, text);
  await Cheats.forGame(Player.game); Cheats.render();
});

$('#btn-settings').addEventListener('click', async () => {
  $('#set-relay').value = await setting('relay', '');
  $('#set-haptic').checked = await setting('click', false);
  $('#bios-status').textContent = (await setting('gba-bios', null)) ? 'Your BIOS is set.' : 'Not set: the built-in replacement is used.';
  if (navigator.storage && navigator.storage.estimate) {
    const est = await navigator.storage.estimate();
    const persisted = navigator.storage.persisted ? await navigator.storage.persisted() : false;
    $('#storage-info').textContent = `Using ${(est.usage / 1048576).toFixed(1)} MB on this device${persisted ? ' (protected storage)' : ''}.`;
  }
  openSheet('#settings-sheet');
});
$('#set-relay').addEventListener('change', (e) => setSetting('relay', e.target.value.trim()));
$('#set-haptic').addEventListener('change', (e) => { setSetting('click', e.target.checked); Pad.click = e.target.checked; });
$('#file-bios').addEventListener('change', async (e) => {
  const f = e.target.files[0]; e.target.value = ''; if (!f) return;
  const b = await f.arrayBuffer();
  if (b.byteLength !== 16384) { alert('A GBA BIOS file is exactly 16 KB.'); return; }
  await setSetting('gba-bios', b); $('#bios-status').textContent = 'Your BIOS is set.';
});
$('#settings-sheet').addEventListener('click', async (e) => {
  const act = e.target.dataset && e.target.dataset.act; if (!act) return;
  if (act === 'close') closeSheets();
  else if (act === 'clear-bios') { await DB.del('settings', 'gba-bios'); $('#bios-status').textContent = 'Not set: the built-in replacement is used.'; }
  else if (act === 'backup') {
    const games = await DB.all('games'); let n = 0;
    for (const g of games) { const s = await DB.get('saves', g.id); if (s) { await shareOrDownload(new Uint8Array(s.data), g.name.replace(/[\\/:*?"<>|]/g, '') + '.sav'); n++; } }
    if (!n) alert('No saves yet.');
  }
});

// ------------------------------------------------------------------ boot
(async function boot() {
  await DB.open();
  Pad.init();
  Pad.click = await setting('click', false);
  const relayDefault = window.KESTREL_RELAY || '';
  if (relayDefault && !(await setting('relay', ''))) await setSetting('relay', relayDefault);
  const standalone = window.matchMedia('(display-mode: standalone)').matches || navigator.standalone;
  if (!standalone && /iPhone|iPad|iPod/.test(navigator.userAgent)) $('#install-hint').classList.remove('hidden');
  Library.render();
  if ('serviceWorker' in navigator && location.protocol !== 'file:') navigator.serviceWorker.register('sw.js').catch(() => {});
  document.addEventListener('touchstart', () => Audio.ctx && Audio.ctx.state !== 'running' && Audio.ctx.resume(), { passive: true });
})();
