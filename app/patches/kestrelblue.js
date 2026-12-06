// Kestrel Blue builder. Runs only in your browser: your ROM never leaves your device.
// Kestrel Blue = official PureBlue 2.7.8 (PureRGB by Vortyne) + Kestrel's physical/special split + Ultra Ball fix.
// Kestrel ships only its own small IPS patches. The PureBlue patch comes from the official PureRGB release.
'use strict';
const KestrelBlue = (() => {
  const BLUE = 'd7037c83e1ae5b39bde3c30787637ba1d4c48ce2';     // Pokémon Blue (USA, Europe)
  const PURE = '2bda54862e47baa913ec270e7e73ac6e4143c0e8';     // PureBlue 2.7.8, official build
  const OUT = {
    split:   { ips: 'patches/kestrel-blue.ips',         sha1: '9a759ebe7d29794b6b050524cfc8c8eef49b945d', name: 'Kestrel Blue' },
    classic: { ips: 'patches/kestrel-blue-classic.ips', sha1: '04e1406ea14a723e40d1d4cf12d5833d4009aaf5', name: 'Kestrel Blue Classic' },
    pure:    { ips: null, sha1: PURE, name: 'PureBlue 2.7.8' },
  };
  const RELEASE = 'https://github.com/Vortyne/pureRGB/releases/tag/v2.7.8';
  const BPS_SHA1 = 'd8771a8409b130611f8e74098827c13b8e12ce0f';   // official Pokemon_PureBlue_v2.7.8.bps
  const BPS_URL = 'https://github.com/Vortyne/pureRGB/releases/download/v2.7.8/Pokemon_PureBlue_v2.7.8.bps';
  // Download the official patch on this device: straight from GitHub if allowed, else through the link relay's pass-through.
  async function fetchBps(relayBase) {
    const urls = [BPS_URL];
    if (relayBase) urls.push(relayBase.replace(/^ws/, 'http').replace(/\/+$/, '') + '/pureblue-2.7.8.bps');
    for (const u of urls) {
      try { const r = await fetch(u); if (!r.ok) continue; const b = new Uint8Array(await r.arrayBuffer()); if (await sha1(b) === BPS_SHA1) return b; } catch {}
    }
    return null;
  }

  let T = null;
  function crc32(u8) {
    if (!T) { T = new Uint32Array(256); for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; T[n] = c >>> 0; } }
    let c = 0xFFFFFFFF; for (let i = 0; i < u8.length; i++) c = T[(c ^ u8[i]) & 0xFF] ^ (c >>> 8);
    return (c ^ 0xFFFFFFFF) >>> 0;
  }
  async function sha1(u8) {
    const h = await crypto.subtle.digest('SHA-1', u8);
    return [...new Uint8Array(h)].map((b) => b.toString(16).padStart(2, '0')).join('');
  }
  function bps(src, p) {
    if (String.fromCharCode(p[0], p[1], p[2], p[3]) !== 'BPS1') throw new Error('That file is not a BPS patch.');
    let pos = 4;
    const num = () => { let d = 0, s = 1; for (;;) { const x = p[pos++]; d += (x & 0x7f) * s; if (x & 0x80) break; s *= 128; d += s; } return d; };
    const ss = num(), ts = num(), meta = num(); pos += meta;
    const dv = new DataView(p.buffer, p.byteOffset, p.byteLength);
    const sCrc = dv.getUint32(p.length - 12, true), tCrc = dv.getUint32(p.length - 8, true), pCrc = dv.getUint32(p.length - 4, true);
    if (crc32(p.subarray(0, p.length - 4)) !== pCrc) throw new Error('The PureBlue patch file is damaged. Download it again.');
    if (src.length !== ss || crc32(src) !== sCrc) throw new Error('That patch does not fit this game file.');
    const out = new Uint8Array(ts); let o = 0, sr = 0, tr = 0; const end = p.length - 12;
    while (pos < end) {
      const d = num(), act = d & 3, len = Math.floor(d / 4) + 1;
      if (act === 0) { out.set(src.subarray(o, o + len), o); o += len; }
      else if (act === 1) { out.set(p.subarray(pos, pos + len), o); pos += len; o += len; }
      else if (act === 2) { const e = num(); sr += (e & 1 ? -1 : 1) * Math.floor(e / 2); out.set(src.subarray(sr, sr + len), o); sr += len; o += len; }
      else { const e = num(); tr += (e & 1 ? -1 : 1) * Math.floor(e / 2); for (let i = 0; i < len; i++) out[o++] = out[tr++]; }
    }
    if (crc32(out) !== tCrc) throw new Error('Patching failed its check.');
    return out;
  }
  function ips(src, p) {
    if (String.fromCharCode(...p.subarray(0, 5)) !== 'PATCH') throw new Error('Bad IPS patch.');
    let out = new Uint8Array(src), pos = 5;
    const grow = (n) => { if (n > out.length) { const b = new Uint8Array(n); b.set(out); out = b; } };
    while (!(p[pos] === 0x45 && p[pos + 1] === 0x4f && p[pos + 2] === 0x46)) {
      const off = (p[pos] << 16) | (p[pos + 1] << 8) | p[pos + 2], n = (p[pos + 3] << 8) | p[pos + 4]; pos += 5;
      if (n === 0) { const rl = (p[pos] << 8) | p[pos + 1]; grow(off + rl); out.fill(p[pos + 2], off, off + rl); pos += 3; }
      else { grow(off + n); out.set(p.subarray(pos, pos + n), off); pos += n; }
    }
    return out;
  }
  // What did the person give us?  'blue' | 'pure' | 'kestrel' | null
  async function identify(u8) {
    const h = await sha1(u8);
    if (h === BLUE) return 'blue';
    if (h === PURE) return 'pure';
    if (h === OUT.split.sha1 || h === OUT.classic.sha1) return 'kestrel';
    return null;
  }
  // base: Uint8Array of Pokémon Blue or PureBlue 2.7.8; bpsPatch: the official PureBlue 2.7.8 .bps (needed for Blue)
  async function build(base, kind, bpsPatch) {
    const what = await identify(base);
    if (what === 'kestrel') throw new Error('That file is already Kestrel Blue. Add it with Add game.');
    if (!what) throw new Error('This needs Pokémon Blue (USA/Europe) or the official PureBlue 2.7.8 file. This file is neither.');
    let pure = base;
    if (what === 'blue') {
      if (!bpsPatch) throw new Error('need-bps');
      pure = bps(base, bpsPatch);
      if (await sha1(pure) !== PURE) throw new Error('That is not the PureBlue 2.7.8 patch. Kestrel Blue needs exactly version 2.7.8.');
    }
    const o = OUT[kind];
    let rom = pure;
    if (o.ips) {
      const r = await fetch(o.ips); if (!r.ok) throw new Error('Could not load the Kestrel patch (are you offline?).');
      rom = ips(pure, new Uint8Array(await r.arrayBuffer()));
    }
    if (await sha1(rom) !== o.sha1) throw new Error('The finished game did not match its check. Nothing was added.');
    return { rom, name: o.name, file: o.name.replace(/ /g, '') + '.gbc' };
  }
  return { identify, build, bps, ips, crc32, sha1, fetchBps, RELEASE, OUT };
})();
if (typeof module !== 'undefined') module.exports = KestrelBlue;
