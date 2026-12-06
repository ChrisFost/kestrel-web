// Gen 1 Pokémon picture decompressor (port of the game's UncompressSpriteData, PureRGB build).
// Reads sprites from the player's OWN ROM at runtime; no artwork is bundled with Kestrel.
'use strict';
const Gen1Pic = (() => {
  const T0 = [0x01, 0x32, 0x76, 0x45, 0xfe, 0xcd, 0x89, 0xba];
  const T1 = [0xfe, 0xcd, 0x89, 0xba, 0x01, 0x32, 0x76, 0x45];
  class Done extends Error {}

  // returns {w, h, px: Uint8Array(w*h) of color indexes 0 (white) .. 3 (black)} or null
  function decompress(rom, offset) {
    let ip = offset, cur = 0, left = 0, steps = 0;
    const bit = () => {
      if (!left) { if (ip >= rom.length) throw new Error('eof'); cur = rom[ip++]; left = 8; }
      left--; return (cur >> left) & 1;
    };
    const head = rom[ip++];
    const H = ((head & 7) || 1) * 8, W = (head >> 4) * 8; // rows, pixels
    if (!W || W > 56 || H > 56) return null;
    const size = (W / 8) * H;
    const bufs = [new Uint8Array(size), new Uint8Array(size)];
    let flags = bit(); // bit0: second buffer first, bit1: last chunk
    let mode = 0;
    for (;;) {
      const out = bufs[flags & 1];
      let ptr = 0, cached = 0, posX = 0, posY = 0, boff = 3;
      const write = (v) => { out[ptr] |= v << (boff * 2); };
      const advance = () => {
        if (++steps > 200000) throw new Error('runaway');
        posY++;
        if (posY !== H) { ptr++; return; }
        posY = 0;
        if (boff) { boff--; ptr = cached; return; }
        boff = 3; posX += 8;
        if (posX === W) throw new Done();
        ptr = ptr + 1; cached = ptr;
      };
      if (flags & 2) { mode = bit() ? bit() + 1 : 0; }
      try {
        let rle = !bit();
        for (;;) {
          if (rle) {
            let c = 0; while (bit()) c++;
            if (c > 15) throw new Error('bad rle');
            let n = 0; for (let i = 0; i <= c; i++) n = (n << 1) | bit();
            n += (2 << c) - 1;
            for (let i = 0; i < n; i++) advance();
            rle = false;
          }
          const v = (bit() << 1) | bit();
          if (!v) { rle = true; continue; }
          write(v); advance();
        }
      } catch (e) { if (!(e instanceof Done)) throw e; }
      if (flags & 2) break;
      flags = (flags ^ 1) | 2;
    }
    // unpack
    const second = bufs[flags & 1], first = bufs[(flags & 1) ^ 1];
    const decode = (b) => {
      for (let y = 0; y < H; y++) {
        let e = 0;
        for (let c = 0; c < W / 8; c++) {
          const i = c * H + y, v = b[i];
          const nib = (n) => { const t = (e & 1) ? T1 : T0; const x = t[n >> 1]; const r = (n & 1) ? (x & 15) : (x >> 4); e = r; return r; };
          const hi = nib(v >> 4), lo = nib(v & 15);
          b[i] = (hi << 4) | lo;
        }
      }
    };
    if (mode === 0) { decode(bufs[0]); decode(bufs[1]); }
    else if (mode === 1) { decode(first); for (let i = 0; i < size; i++) second[i] ^= first[i]; }
    else { decode(second); decode(first); for (let i = 0; i < size; i++) second[i] ^= first[i]; }
    // buffer 1 is the low bit plane, buffer 2 the high one (as InterlaceMergeSpriteBuffers lays them out)
    const px = new Uint8Array(W * H);
    for (let c = 0; c < W / 8; c++) for (let y = 0; y < H; y++) {
      const lo = bufs[0][c * H + y], hi = bufs[1][c * H + y];
      for (let k = 0; k < 8; k++) px[y * W + c * 8 + k] = (((hi >> (7 - k)) & 1) << 1) | ((lo >> (7 - k)) & 1);
    }
    return { w: W, h: H, px };
  }

  // PureRGB 2.7.8 / Kestrel Blue base stats table (35-byte entries with picture banks)
  const ENTRY = 35; let BASE_STATS = 0x2C6445;
  // find the table: entries numbered 1, 2, 3... every 35 bytes (known spot first, then a scan of the whole file)
  function findBase(rom) {
    if (!rom || rom.length < 0x8000) return -1;
    const ok = (i) => { if (i < 0 || i + 151 * ENTRY > rom.length) return false; for (let k = 0; k < 151; k++) if (rom[i + k * ENTRY] !== k + 1) return false; return true; };
    if (ok(0x2C6445)) return 0x2C6445;
    for (let i = 0; i + 151 * ENTRY < rom.length; i++) if (rom[i] === 1 && rom[i + ENTRY] === 2 && rom[i + 2 * ENTRY] === 3 && ok(i)) return i;
    return -1;
  }
  function useRom(rom) { const b = findBase(rom); if (b >= 0 && b !== BASE_STATS) { BASE_STATS = b; cache.clear(); } return b; }
  const romAddr = (bank, ptr) => bank * 0x4000 + (ptr - 0x4000);
  function picOf(rom, dex, back) {
    const b = BASE_STATS + (dex - 1) * ENTRY;
    if (!rom || b + ENTRY > rom.length || rom[b] !== dex) return null;
    const bank = back ? rom[b + 29] : rom[b + 27];
    const ptr = back ? rom[b + 33] | (rom[b + 34] << 8) : rom[b + 11] | (rom[b + 12] << 8);
    if (ptr < 0x4000 || ptr >= 0x8000) return null;
    try { return decompress(rom, romAddr(bank, ptr)); } catch (e) { return null; }
  }
  const PAL = [[248, 248, 248], [168, 168, 168], [96, 96, 96], [24, 24, 24]];
  // canvas data URL (transparent white background), cached per dex+side
  const cache = new Map();
  function dataUrl(rom, dex, back) {
    const k = dex + (back ? 'b' : 'f');
    if (cache.has(k)) return cache.get(k);
    const p = picOf(rom, dex, back); let url = null;
    if (p) {
      const S = back ? Math.max(p.w, p.h) : 56;
      const cv = document.createElement('canvas'); cv.width = S; cv.height = S;
      const x = cv.getContext('2d'), img = x.createImageData(S, S);
      // front: centred in the 7x7-tile box and sitting on its bottom, like the game; back: as is
      const ox = back ? 0 : Math.floor((8 - p.w / 8) / 2) * 8, oy = S - p.h;
      for (let y = 0; y < p.h; y++) for (let xx = 0; xx < p.w; xx++) {
        if (ox + xx >= S) continue;
        const c = p.px[y * p.w + xx], o = ((oy + y) * S + ox + xx) * 4;
        img.data[o] = PAL[c][0]; img.data[o + 1] = PAL[c][1]; img.data[o + 2] = PAL[c][2]; img.data[o + 3] = c ? 255 : 0;
      }
      x.putImageData(img, 0, 0); url = cv.toDataURL();
    }
    cache.set(k, url); return url;
  }
  return { decompress, picOf, dataUrl, findBase, useRom, clear: () => cache.clear() };
})();
if (typeof module !== 'undefined') module.exports = Gen1Pic;
