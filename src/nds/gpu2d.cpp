// DS 2D engines A and B: text / affine / extended / bitmap backgrounds, tile and bitmap sprites, extended
// palettes, windows, blending, master brightness, VRAM display mode and display capture. From GBATEK.
#include <cstdlib>
#include "nds.h"
#include <algorithm>
#include <cstring>

namespace nds {

static inline uint32_t to_rgb(uint16_t c) {
    uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
}

void Gpu2D::latch_affine() {
    auto rd28 = [&](int o) { uint32_t x = io[o] | io[o + 1] << 8 | io[o + 2] << 16 | (io[o + 3] & 0x0F) << 24; return (int32_t)(x << 4) >> 4; };
    bgx[0] = rd28(0x28); bgy[0] = rd28(0x2C); bgx[1] = rd28(0x38); bgy[1] = rd28(0x3C);
}

void Gpu2D::write8(uint32_t off, uint8_t v) {
    if (off >= 0x70) return;
    if (!is_a && (off == 0x60 || off == 0x61 || off == 0x64 || off == 0x65 || off == 0x66 || off == 0x67)) return;
    io[off] = v;
    auto rd28 = [&](int o) { uint32_t x = io[o] | io[o + 1] << 8 | io[o + 2] << 16 | (io[o + 3] & 0x0F) << 24; return (int32_t)(x << 4) >> 4; };
    if (off >= 0x28 && off < 0x2C) bgx[0] = rd28(0x28);
    else if (off >= 0x2C && off < 0x30) bgy[0] = rd28(0x2C);
    else if (off >= 0x38 && off < 0x3C) bgx[1] = rd28(0x38);
    else if (off >= 0x3C && off < 0x40) bgy[1] = rd28(0x3C);
}

uint8_t Gpu2D::bg_byte(uint32_t a) { return sys->vram_read8(is_a ? 0 : 1, a); }
uint16_t Gpu2D::bg_half(uint32_t a) { return sys->vram_read16(is_a ? 0 : 1, a); }
uint8_t Gpu2D::obj_byte(uint32_t a) { return sys->vram_read8(is_a ? 2 : 3, a); }
uint16_t Gpu2D::obj_half(uint32_t a) { return sys->vram_read16(is_a ? 2 : 3, a); }
uint16_t Gpu2D::pal(int i) const { const uint8_t* p = &sys->pal_[(is_a ? 0 : 0x400) + i * 2]; return (uint16_t)(p[0] | p[1] << 8); }
uint16_t Gpu2D::obj_pal(int i) const { const uint8_t* p = &sys->pal_[(is_a ? 0x200 : 0x600) + i * 2]; return (uint16_t)(p[0] | p[1] << 8); }
uint16_t Gpu2D::ext_bg_pal(int slot, int i) const { return sys->vram_read16(is_a ? 6 : 7, (uint32_t)slot * 0x2000 + i * 2); }
uint16_t Gpu2D::ext_obj_pal(int i) const { return sys->vram_read16(is_a ? 8 : 9, (uint32_t)i * 2); }

void Gpu2D::render_text(int bg, int y, uint16_t* col, uint8_t* ok, uint8_t* /*alpha*/) {
    uint32_t dc = dispcnt();
    uint16_t cnt = r16(0x08 + bg * 2);
    uint32_t charbase = ((cnt >> 2) & 15) * 0x4000, screenbase = ((cnt >> 8) & 31) * 0x800;
    if (is_a) { charbase += ((dc >> 24) & 7) * 0x10000; screenbase += ((dc >> 27) & 7) * 0x10000; }
    bool c256 = cnt & 0x80; int size = cnt >> 14;
    int w = (size & 1) ? 512 : 256, h = (size & 2) ? 512 : 256;
    int hofs = r16(0x10 + bg * 4) & 0x1FF, vofs = r16(0x12 + bg * 4) & 0x1FF;
    int mh = 1, mv = 1;
    if (cnt & 0x40) { mh = (io[0x4C] & 15) + 1; mv = (io[0x4C] >> 4) + 1; }
    bool ext = c256 && (dc & 0x40000000);
    int slot = bg; if (bg < 2 && (cnt & 0x2000)) slot += 2;
    int ly = y - y % mv;
    int py = (ly + vofs) & (h - 1);
    int sy = py >> 3, ty0 = py & 7;
    uint32_t last_maddr = 0xFFFFFFFF; uint16_t last_e = 0;
    for (int x = 0; x < 256; x++) {
        int lx = x - x % mh;
        int px = (lx + hofs) & (w - 1);
        int sx = px >> 3;
        int sb = 0;
        if (sx >= 32) sb += 1;
        if (sy >= 32) sb += (w == 512) ? 2 : 1;
        uint32_t maddr = screenbase + sb * 0x800 + ((sy & 31) * 32 + (sx & 31)) * 2;
        if (maddr != last_maddr) { last_maddr = maddr; last_e = bg_half(maddr); }
        uint16_t e = last_e;
        int tile = e & 0x3FF;
        int tx = px & 7, ty = ty0;
        if (e & 0x400) tx = 7 - tx;
        if (e & 0x800) ty = 7 - ty;
        if (c256) {
            uint8_t ci = bg_byte(charbase + tile * 64 + ty * 8 + tx);
            if (!ci) { ok[x] = 0; continue; }
            col[x] = ext ? ext_bg_pal(slot, (e >> 12) * 256 + ci) : pal(ci);
        } else {
            uint8_t ci = (bg_byte(charbase + tile * 32 + ty * 4 + (tx >> 1)) >> ((tx & 1) * 4)) & 15;
            if (!ci) { ok[x] = 0; continue; }
            col[x] = pal((e >> 12) * 16 + ci);
        }
        ok[x] = 1;
    }
}

void Gpu2D::render_affine(int bg, int /*y*/, uint16_t* col, uint8_t* ok, bool ext) {
    uint32_t dc = dispcnt();
    uint16_t cnt = r16(0x08 + bg * 2);
    uint32_t charbase = ((cnt >> 2) & 15) * 0x4000, screenbase = ((cnt >> 8) & 31) * 0x800;
    if (is_a) { charbase += ((dc >> 24) & 7) * 0x10000; screenbase += ((dc >> 27) & 7) * 0x10000; }
    bool wrap = cnt & 0x2000;
    int i = bg - 2;
    int32_t pa = (int16_t)r16(0x20 + i * 16), pc = (int16_t)r16(0x24 + i * 16);
    int32_t rx = bgx[i], ry = bgy[i];
    int mh = (cnt & 0x40) ? (io[0x4C] & 15) + 1 : 1;
    int sizebits = cnt >> 14;
    if (!ext) {
        int size = 128 << sizebits, tiles = size / 8;
        for (int x = 0; x < 256; x++) {
            int lx = x - x % mh;
            int32_t tx = (rx + pa * lx) >> 8, ty = (ry + pc * lx) >> 8;
            if (wrap) { tx &= size - 1; ty &= size - 1; }
            else if (tx < 0 || ty < 0 || tx >= size || ty >= size) { ok[x] = 0; continue; }
            int tile = bg_byte(screenbase + (ty >> 3) * tiles + (tx >> 3));
            uint8_t ci = bg_byte(charbase + tile * 64 + (ty & 7) * 8 + (tx & 7));
            if (!ci) { ok[x] = 0; continue; }
            col[x] = pal(ci); ok[x] = 1;
        }
        return;
    }
    if (!(cnt & 0x80)) { // rot/scale with 16-bit map entries
        int size = 128 << sizebits, tiles = size / 8;
        bool expal = dc & 0x40000000;
        for (int x = 0; x < 256; x++) {
            int lx = x - x % mh;
            int32_t tx = (rx + pa * lx) >> 8, ty = (ry + pc * lx) >> 8;
            if (wrap) { tx &= size - 1; ty &= size - 1; }
            else if (tx < 0 || ty < 0 || tx >= size || ty >= size) { ok[x] = 0; continue; }
            uint16_t e = bg_half(screenbase + ((ty >> 3) * tiles + (tx >> 3)) * 2);
            int px = tx & 7, py = ty & 7;
            if (e & 0x400) px = 7 - px;
            if (e & 0x800) py = 7 - py;
            uint8_t ci = bg_byte(charbase + (e & 0x3FF) * 64 + py * 8 + px);
            if (!ci) { ok[x] = 0; continue; }
            col[x] = expal ? ext_bg_pal(bg, (e >> 12) * 256 + ci) : pal(ci); ok[x] = 1;
        }
        return;
    }
    // bitmaps
    static const int bw[4] = {128, 256, 512, 512}, bh[4] = {128, 256, 256, 512};
    int w = bw[sizebits], h = bh[sizebits];
    uint32_t base = ((cnt >> 8) & 31) * 0x4000;
    bool direct = cnt & 4;
    for (int x = 0; x < 256; x++) {
        int lx = x - x % mh;
        int32_t tx = (rx + pa * lx) >> 8, ty = (ry + pc * lx) >> 8;
        if (wrap) { tx &= w - 1; ty &= h - 1; }
        else if (tx < 0 || ty < 0 || tx >= w || ty >= h) { ok[x] = 0; continue; }
        if (direct) {
            uint16_t c = bg_half(base + (ty * w + tx) * 2);
            if (!(c & 0x8000)) { ok[x] = 0; continue; }
            col[x] = c & 0x7FFF;
        } else {
            uint8_t ci = bg_byte(base + ty * w + tx);
            if (!ci) { ok[x] = 0; continue; }
            col[x] = pal(ci);
        }
        ok[x] = 1;
    }
}

void Gpu2D::render_large(int bg, int /*y*/, uint16_t* col, uint8_t* ok) {
    uint16_t cnt = r16(0x08 + bg * 2);
    int w = (cnt & 0x4000) ? 1024 : 512, h = (cnt & 0x4000) ? 512 : 1024;
    bool wrap = cnt & 0x2000;
    int32_t pa = (int16_t)r16(0x20), pc = (int16_t)r16(0x24);
    int32_t rx = bgx[0], ry = bgy[0];
    for (int x = 0; x < 256; x++) {
        int32_t tx = (rx + pa * x) >> 8, ty = (ry + pc * x) >> 8;
        if (wrap) { tx &= w - 1; ty &= h - 1; }
        else if (tx < 0 || ty < 0 || tx >= w || ty >= h) { ok[x] = 0; continue; }
        uint8_t ci = bg_byte(ty * w + tx);
        if (!ci) { ok[x] = 0; continue; }
        col[x] = pal(ci); ok[x] = 1;
    }
}

void Gpu2D::render_sprites(int y, uint16_t* col, uint8_t* prio, uint8_t* semi, uint8_t* winmask, uint8_t* ok, uint8_t* oalpha) {
    static const uint8_t sizes[3][4][2] = {
        {{8, 8}, {16, 16}, {32, 32}, {64, 64}},
        {{16, 8}, {32, 8}, {32, 16}, {64, 32}},
        {{8, 16}, {8, 32}, {16, 32}, {32, 64}},
    };
    uint32_t dc = dispcnt();
    const uint8_t* oam = &sys->oam_[is_a ? 0 : 0x400];
    bool map1d = dc & 0x10;
    int tile_bound = 32 << ((dc >> 20) & 3);
    bool bmp1d = dc & 0x40;
    int bmp_bound = 128 << ((dc >> 22) & 1);
    bool bmp256 = dc & 0x20;
    bool expal = dc & 0x80000000;
    int mh = (io[0x4D] & 15) + 1, mv = (io[0x4D] >> 4) + 1;
    for (int n = 0; n < 128; n++) {
        uint16_t a0 = oam[n * 8] | oam[n * 8 + 1] << 8;
        uint16_t a1 = oam[n * 8 + 2] | oam[n * 8 + 3] << 8;
        uint16_t a2 = oam[n * 8 + 4] | oam[n * 8 + 5] << 8;
        bool affine = a0 & 0x100;
        if (!affine && (a0 & 0x200)) continue;
        int shape = a0 >> 14; if (shape == 3) continue;
        int mode = (a0 >> 10) & 3;
        int w = sizes[shape][a1 >> 14][0], h = sizes[shape][a1 >> 14][1];
        int bw = w, bh = h;
        if (affine && (a0 & 0x200)) { bw *= 2; bh *= 2; }
        int oy = a0 & 0xFF;
        bool mosaic = a0 & 0x1000;
        int rel = (y - oy) & 0xFF;
        if (rel >= bh) continue;
        if (mosaic) { int my = y - y % mv; int r2 = (my - oy) & 0xFF; if (r2 < bh) rel = r2; }
        int x0 = a1 & 0x1FF; if (x0 >= 256) x0 -= 512;
        bool c256 = a0 & 0x2000;
        int tile = a2 & 0x3FF, pr = (a2 >> 10) & 3, palnum = a2 >> 12;
        int32_t pa = 256, pb = 0, pc = 0, pd = 256;
        if (affine) {
            int g = (a1 >> 9) & 31;
            pa = (int16_t)(oam[g * 32 + 6] | oam[g * 32 + 7] << 8);
            pb = (int16_t)(oam[g * 32 + 14] | oam[g * 32 + 15] << 8);
            pc = (int16_t)(oam[g * 32 + 22] | oam[g * 32 + 23] << 8);
            pd = (int16_t)(oam[g * 32 + 30] | oam[g * 32 + 31] << 8);
        }
        bool hf = !affine && (a1 & 0x1000), vf = !affine && (a1 & 0x2000);
        uint32_t base; int stride = 0;
        if (mode == 3) {
            if (bmp1d) { base = (uint32_t)tile * bmp_bound; stride = w * 2; }
            else if (bmp256) { base = (tile & 0x1F) * 0x10 + (tile >> 5) * 0x1000; stride = 512; }
            else { base = (tile & 0x0F) * 0x10 + (tile >> 4) * 0x800; stride = 256; }
        } else base = map1d ? (uint32_t)tile * tile_bound : (uint32_t)tile * 32;
        for (int sx = 0; sx < bw; sx++) {
            int x = x0 + sx;
            if (x < 0 || x >= 256) continue;
            int lsx = sx;
            if (mosaic) { int mx = x - x % mh; lsx = mx - x0; if (lsx < 0) lsx = sx; }
            int tx, ty;
            if (affine) {
                int ix = lsx - bw / 2, iy = rel - bh / 2;
                tx = ((pa * ix + pb * iy) >> 8) + w / 2;
                ty = ((pc * ix + pd * iy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else { tx = hf ? w - 1 - lsx : lsx; ty = vf ? h - 1 - rel : rel; }
            uint16_t c; int alpha = 31;
            if (mode == 3) {
                uint16_t p = obj_half(base + ty * stride + tx * 2);
                if (!(p & 0x8000)) continue;
                c = p & 0x7FFF; alpha = palnum;
                if (!alpha) continue;
            } else if (c256) {
                uint32_t addr;
                if (map1d) addr = base + ((ty >> 3) * (w / 8) + (tx >> 3)) * 64 + (ty & 7) * 8 + (tx & 7);
                else addr = (uint32_t)(tile & ~1) * 32 + (ty >> 3) * 1024 + (tx >> 3) * 64 + (ty & 7) * 8 + (tx & 7);
                uint8_t ci = obj_byte(addr);
                if (!ci) continue;
                c = expal ? ext_obj_pal(palnum * 256 + ci) : obj_pal(ci);
            } else {
                uint32_t addr;
                if (map1d) addr = base + ((ty >> 3) * (w / 8) + (tx >> 3)) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1);
                else addr = base + (ty >> 3) * 1024 + (tx >> 3) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1);
                uint8_t ci = (obj_byte(addr) >> ((tx & 1) * 4)) & 15;
                if (!ci) continue;
                c = obj_pal(palnum * 16 + ci);
            }
            if (mode == 2) { winmask[x] = 1; continue; }
            if (!ok[x] || pr < prio[x]) { col[x] = c; prio[x] = (uint8_t)pr; semi[x] = mode == 1 || mode == 3; oalpha[x] = (uint8_t)alpha; ok[x] = 1; }
        }
    }
}

void Gpu2D::render_line(int y, uint32_t* out) {
    uint32_t dc = dispcnt();
    int dmode = (dc >> 16) & 3;
    if (!is_a) dmode &= 1;
    auto finish = [&](uint16_t* c15) {
        uint16_t mb = r16(0x6C);
        int f = std::min(16, mb & 31), m = (mb >> 14) & 3;
        for (int x = 0; x < 256; x++) {
            uint16_t c = c15[x];
            if (m == 1 || m == 2) {
                int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                if (m == 1) { r += ((31 - r) * f) >> 4; g += ((31 - g) * f) >> 4; b += ((31 - b) * f) >> 4; }
                else { r -= (r * f) >> 4; g -= (g * f) >> 4; b -= (b * f) >> 4; }
                c = (uint16_t)(r | g << 5 | b << 10);
            }
            out[x] = to_rgb(c);
        }
    };
    thread_local uint16_t line[256];
    if (dmode == 0) { for (int x = 0; x < 256; x++) line[x] = 0x7FFF; std::memcpy(line15, line, sizeof line); finish(line); return; }
    // VRAM display: the screen shows a VRAM bank, but the BG/OBJ/3D picture is still made (display capture uses it)
    thread_local uint16_t vline[256];
    bool vram_display = dmode == 2;
    if (vram_display) {
        int bank = (dc >> 18) & 3;
        for (int x = 0; x < 256; x++) vline[x] = sys->vram_read16(10, (uint32_t)bank * 0x20000 + (y * 256 + x) * 2) & 0x7FFF;
    }
    auto finish_or_vram = [&](uint16_t* l) { std::memcpy(line15, l, 256 * 2); finish(vram_display ? vline : l); };
    if (dmode == 3) { for (int x = 0; x < 256; x++) line[x] = 0; finish_or_vram(line); return; }

    // advance the affine reference points after this line
    struct Adv { Gpu2D* g; ~Adv() { g->bgx[0] += (int16_t)g->r16(0x22); g->bgy[0] += (int16_t)g->r16(0x26); g->bgx[1] += (int16_t)g->r16(0x32); g->bgy[1] += (int16_t)g->r16(0x36); } } adv{this};

    if (dc & 0x80) { for (int x = 0; x < 256; x++) line[x] = 0x7FFF; finish_or_vram(line); return; }
    int mode = dc & 7;
    thread_local uint16_t bgc[4][256]; thread_local uint8_t bgok[4][256], bga[256];
    thread_local uint16_t oc[256]; thread_local uint8_t op[256], osemi[256], owin[256], ook[256], oalpha[256];
    bool bg_on[4] = {};
    bool bg0_3d = is_a && (dc & 8);
    const std::vector<uint32_t>& o3d = sys->gpu3d_.out_color;
    for (int i = 0; i < 4; i++) {
        if (!(dc & (0x100 << i))) continue;
        if (i == 0 && bg0_3d) {
            bg_on[0] = true;
            sys->gpu3d_.wait_line(y);
            int hofs = (int)((int16_t)(r16(0x10) << 7) >> 7);
            for (int x = 0; x < 256; x++) {
                int sx = x + hofs;
                uint32_t p = (sx >= 0 && sx < 256 && !o3d.empty()) ? o3d[y * 256 + sx] : 0;
                int a = (p >> 24) & 31;
                if (!a) { bgok[0][x] = 0; continue; }
                bgc[0][x] = p & 0x7FFF; bga[x] = (uint8_t)a; bgok[0][x] = 1;
            }
            continue;
        }
        switch (mode) {
        case 0: bg_on[i] = true; render_text(i, y, bgc[i], bgok[i], nullptr); break;
        case 1: bg_on[i] = true; if (i < 3) render_text(i, y, bgc[i], bgok[i], nullptr); else render_affine(i, y, bgc[i], bgok[i], false); break;
        case 2: bg_on[i] = true; if (i < 2) render_text(i, y, bgc[i], bgok[i], nullptr); else render_affine(i, y, bgc[i], bgok[i], false); break;
        case 3: bg_on[i] = true; if (i < 3) render_text(i, y, bgc[i], bgok[i], nullptr); else render_affine(i, y, bgc[i], bgok[i], true); break;
        case 4: bg_on[i] = true; if (i < 2) render_text(i, y, bgc[i], bgok[i], nullptr); else render_affine(i, y, bgc[i], bgok[i], i == 3); break;
        case 5: bg_on[i] = true; if (i < 2) render_text(i, y, bgc[i], bgok[i], nullptr); else render_affine(i, y, bgc[i], bgok[i], true); break;
        case 6: if (i == 0) { bg_on[i] = true; render_text(0, y, bgc[0], bgok[0], nullptr); } else if (i == 2 && is_a) { bg_on[i] = true; render_large(2, y, bgc[2], bgok[2]); } break;
        default: break;
        }
    }
    std::memset(ook, 0, sizeof ook); std::memset(owin, 0, sizeof owin);
    if (dc & 0x1000) render_sprites(y, oc, op, osemi, owin, ook, oalpha);
    int bgprio[4];
    for (int i = 0; i < 4; i++) bgprio[i] = r16(0x08 + i * 2) & 3;

    bool win0 = dc & 0x2000, win1 = dc & 0x4000, winobj = dc & 0x8000;
    bool anywin = win0 || win1 || winobj;
    auto in_v = [&](int base) {
        int bottom = io[base], top = io[base + 1];
        if (top <= bottom) return y >= top && y < bottom;
        return y >= top || y < bottom;
    };
    bool w0v = win0 && in_v(0x44), w1v = win1 && in_v(0x46);
    uint16_t bldcnt = r16(0x50);
    int bmode = (bldcnt >> 6) & 3;
    int eva = std::min(16, io[0x52] & 31), evb = std::min(16, io[0x53] & 31), evy = std::min(16, io[0x54] & 31);
    uint16_t backdrop = pal(0);
    auto alpha = [&](uint16_t a, uint16_t b, int ea, int eb) {
        int r = ((a & 31) * ea + (b & 31) * eb) >> 4;
        int g = (((a >> 5) & 31) * ea + ((b >> 5) & 31) * eb) >> 4;
        int bl = (((a >> 10) & 31) * ea + ((b >> 10) & 31) * eb) >> 4;
        return (uint16_t)(std::min(r, 31) | std::min(g, 31) << 5 | std::min(bl, 31) << 10);
    };
    for (int x = 0; x < 256; x++) {
        uint8_t mask = 0x3F;
        if (anywin) {
            auto in_h = [&](int base) {
                int right = io[base], left = io[base + 1];
                if (left <= right) return x >= left && x < right;
                return x >= left || x < right;
            };
            if (w0v && in_h(0x40)) mask = io[0x48];
            else if (w1v && in_h(0x42)) mask = io[0x49];
            else if (winobj && owin[x]) mask = io[0x4B];
            else mask = io[0x4A];
        }
        int layer[2] = {5, 5}; uint16_t color[2] = {backdrop, backdrop}; int found = 0;
        for (int p = 0; p < 4 && found < 2; p++) {
            if (ook[x] && op[x] == p && (mask & 0x10)) { layer[found] = 4; color[found] = oc[x]; found++; if (found == 2) break; }
            for (int i = 0; i < 4 && found < 2; i++)
                if (bg_on[i] && bgprio[i] == p && bgok[i][x] && (mask & (1 << i))) { layer[found] = i; color[found] = bgc[i][x]; found++; }
        }
        uint16_t c = color[0];
        bool top1 = bldcnt & (1 << layer[0]), bot2 = bldcnt & (0x100 << layer[1]);
        if (layer[0] == 0 && bg0_3d && bot2 && (mask & 0x20)) {
            // a 3D pixel over a 2nd target always blends by its own alpha (EVA/EVB and the 1st-target bit are not used)
            if (bga[x] < 31) { int a = bga[x] + 1; c = alpha(color[0], color[1], a >> 1, 16 - (a >> 1)); }
        } else if (layer[0] == 4 && osemi[x] && bot2) {
            if (oalpha[x] < 31) { int a = oalpha[x] + 1; c = alpha(color[0], color[1], a >> 1, 16 - (a >> 1)); }
            else c = alpha(color[0], color[1], eva, evb);
        } else if ((mask & 0x20) && top1) {
            if (bmode == 1 && bot2) c = alpha(color[0], color[1], eva, evb);
            else if (bmode == 2 || bmode == 3) {
                int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                if (bmode == 2) { r += ((31 - r) * evy) >> 4; g += ((31 - g) * evy) >> 4; b += ((31 - b) * evy) >> 4; }
                else { r -= (r * evy) >> 4; g -= (g * evy) >> 4; b -= (b * evy) >> 4; }
                c = (uint16_t)(r | g << 5 | b << 10);
            }
        }
        line[x] = c;
    }
    finish_or_vram(line);
}

// ---------------------------------------------------------------- display capture (engine A)

void NDS::capture_line(int y, const uint32_t* /*engA_line*/) {
    if (y == 0 && (dispcapcnt_ & 0x80000000)) capturing_ = true;
    if (!capturing_) return;
    uint32_t cc = dispcapcnt_;
    static const int cw[4] = {128, 256, 256, 256}, ch[4] = {128, 64, 128, 192};
    int size = (cc >> 20) & 3;
    int w = cw[size], h = ch[size];
    if (y >= h) return;
    int bank = (cc >> 16) & 3;
    uint32_t wofs = ((cc >> 18) & 3) * 0x8000;
    int src = (cc >> 29) & 3;
    int eva = std::min<int>(16, cc & 31), evb = std::min<int>(16, (cc >> 8) & 31);
    uint32_t dcA = eng_[0].dispcnt();
    int rbank = (dcA >> 18) & 3;
    uint32_t rofs = ((cc >> 26) & 3) * 0x8000;
    const std::vector<uint32_t>& o3d = gpu3d_.out_color;
    if (cc & 0x01000000) gpu3d_.wait_line(y);
    for (int x = 0; x < w; x++) {
        uint16_t a, b = 0; bool aa = true, ba = true;
        if (cc & 0x01000000) { uint32_t p = o3d.empty() ? 0 : o3d[y * 256 + x]; a = p & 0x7FFF; aa = ((p >> 24) & 31) != 0; }
        else a = eng_[0].line15[x];
        if (src >= 1) {
            if (!(cc & 0x02000000)) {
                uint32_t off = (rofs + (y * 256 + x) * 2) & 0x1FFFF;
                b = (uint16_t)(vram_[rbank][off] | vram_[rbank][off + 1] << 8); ba = b & 0x8000; b &= 0x7FFF;
            } else { b = 0; ba = false; }
        }
        uint16_t outc;
        if (src == 0) outc = a | (aa ? 0x8000 : 0);
        else if (src == 1) outc = b | (ba ? 0x8000 : 0);
        else {
            int ea = aa ? eva : 0, eb = ba ? evb : 0;
            int r = ((a & 31) * ea + (b & 31) * eb + 8) >> 4, g = (((a >> 5) & 31) * ea + ((b >> 5) & 31) * eb + 8) >> 4, bl = (((a >> 10) & 31) * ea + ((b >> 10) & 31) * eb + 8) >> 4;
            outc = (uint16_t)(std::min(r, 31) | std::min(g, 31) << 5 | std::min(bl, 31) << 10 | ((ea || eb) ? 0x8000 : 0));
        }
        uint32_t off = (wofs + (y * w + x) * 2) & 0x1FFFF;
        vram_[bank][off] = outc & 0xFF; vram_[bank][off + 1] = outc >> 8;
    }
}

} // namespace nds
