// GBA video: scanline renderer for tile modes 0-2, bitmap modes 3-5, sprites (regular and
// affine), windows, mosaic and color special effects. Written from GBATEK's LCD sections.
#include "gba.h"
#include <algorithm>
#include <cstring>

namespace gba {

static constexpr int kCyclesPerLine = 1232;

void GBA::ppu_run(int c) {
    while (c > 0) {
        if (line_cycle_ < 960 && line_cycle_ + c >= 960) {
            c -= 960 - line_cycle_; line_cycle_ = 960;
            hblank_start();
            continue;
        }
        if (line_cycle_ + c >= kCyclesPerLine) {
            c -= kCyclesPerLine - line_cycle_; line_cycle_ = 0;
            if (line_ < 160) { // advance the affine reference points
                bgx_[0] += (int16_t)io16(0x22); bgy_[0] += (int16_t)io16(0x26);
                bgx_[1] += (int16_t)io16(0x32); bgy_[1] += (int16_t)io16(0x36);
            }
            line_++;
            if (line_ == 228) line_ = 0;
            if (line_ == 160) vblank_start();
            if (line_ == io_[5] && (io_[4] & 0x20)) raise_irq(2);
            continue;
        }
        line_cycle_ += c; c = 0;
    }
}

void GBA::hblank_start() {
    if (line_ < 160) { render_line(); dma_trigger(2); }
    if (io_[4] & 0x10) raise_irq(1);
}

void GBA::latch_affine() {
    auto rd28 = [&](int o) { uint32_t x = io_[o] | io_[o + 1] << 8 | io_[o + 2] << 16 | (io_[o + 3] & 0x0F) << 24; return (int32_t)(x << 4) >> 4; };
    bgx_[0] = rd28(0x28); bgy_[0] = rd28(0x2C); bgx_[1] = rd28(0x38); bgy_[1] = rd28(0x3C);
}

void GBA::vblank_start() {
    latch_affine();
    if (io_[4] & 0x08) raise_irq(0);
    dma_trigger(1);
    front_.swap(back_);
    frame_done_ = true;
}

static inline uint32_t to_rgb(uint16_t c) {
    uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
}

void GBA::render_bg_text(int bg, uint16_t* col, uint8_t* ok) {
    uint16_t cnt = io16(0x08 + bg * 2);
    uint32_t charbase = ((cnt >> 2) & 3) * 0x4000, screenbase = ((cnt >> 8) & 31) * 0x800;
    bool c256 = cnt & 0x80; int size = cnt >> 14;
    int w = (size & 1) ? 512 : 256, h = (size & 2) ? 512 : 256;
    int hofs = io16(0x10 + bg * 4) & 0x1FF, vofs = io16(0x12 + bg * 4) & 0x1FF;
    int mh = 1, mv = 1;
    if (cnt & 0x40) { mh = (io_[0x4C] & 15) + 1; mv = (io_[0x4C] >> 4) + 1; }
    int ly = line_ - line_ % mv;
    int py = (ly + vofs) & (h - 1);
    int sy = py >> 3, ty0 = py & 7;
    for (int x = 0; x < kWidth; x++) {
        int lx = x - x % mh;
        int px = (lx + hofs) & (w - 1);
        int sx = px >> 3;
        int sb = 0;
        if (sx >= 32) sb += 1;
        if (sy >= 32) sb += (w == 512) ? 2 : 1;
        uint32_t ea = screenbase + sb * 0x800 + ((sy & 31) * 32 + (sx & 31)) * 2;
        if (ea >= 0x10000) { ok[x] = 0; continue; }
        uint16_t e = vram_[ea] | (vram_[ea + 1] << 8);
        int tile = e & 0x3FF;
        int tx = px & 7, ty = ty0;
        if (e & 0x400) tx = 7 - tx;
        if (e & 0x800) ty = 7 - ty;
        uint8_t ci;
        if (c256) {
            uint32_t a = charbase + tile * 64 + ty * 8 + tx;
            if (a >= 0x10000) { ok[x] = 0; continue; }
            ci = vram_[a];
            if (!ci) { ok[x] = 0; continue; }
            col[x] = pal_[ci * 2] | (pal_[ci * 2 + 1] << 8);
        } else {
            uint32_t a = charbase + tile * 32 + ty * 4 + (tx >> 1);
            if (a >= 0x10000) { ok[x] = 0; continue; }
            ci = (vram_[a] >> ((tx & 1) * 4)) & 15;
            if (!ci) { ok[x] = 0; continue; }
            int pi = ((e >> 12) * 16 + ci) * 2;
            col[x] = pal_[pi] | (pal_[pi + 1] << 8);
        }
        ok[x] = 1;
    }
}

void GBA::render_bg_affine(int bg, uint16_t* col, uint8_t* ok) {
    uint16_t cnt = io16(0x08 + bg * 2);
    uint32_t charbase = ((cnt >> 2) & 3) * 0x4000, screenbase = ((cnt >> 8) & 31) * 0x800;
    int size = 128 << (cnt >> 14);
    bool wrap = cnt & 0x2000;
    int i = bg - 2;
    int32_t pa = (int16_t)io16(0x20 + i * 16), pc = (int16_t)io16(0x24 + i * 16);
    int32_t rx = bgx_[i], ry = bgy_[i];
    int mh = (cnt & 0x40) ? (io_[0x4C] & 15) + 1 : 1;
    int tiles = size / 8;
    for (int x = 0; x < kWidth; x++) {
        int lx = x - x % mh;
        int32_t tx = (rx + pa * lx) >> 8, ty = (ry + pc * lx) >> 8;
        if (wrap) { tx &= size - 1; ty &= size - 1; }
        else if (tx < 0 || ty < 0 || tx >= size || ty >= size) { ok[x] = 0; continue; }
        uint32_t ea = screenbase + (ty >> 3) * tiles + (tx >> 3);
        if (ea >= 0x10000) { ok[x] = 0; continue; }
        int tile = vram_[ea];
        uint32_t a = charbase + tile * 64 + (ty & 7) * 8 + (tx & 7);
        if (a >= 0x10000) { ok[x] = 0; continue; }
        uint8_t ci = vram_[a];
        if (!ci) { ok[x] = 0; continue; }
        col[x] = pal_[ci * 2] | (pal_[ci * 2 + 1] << 8);
        ok[x] = 1;
    }
}

void GBA::render_bg_bitmap(int mode, uint16_t* col, uint8_t* ok) {
    uint16_t cnt = io16(0x08 + 4);
    int32_t pa = (int16_t)io16(0x20), pc = (int16_t)io16(0x24);
    int32_t rx = bgx_[0], ry = bgy_[0];
    int mh = (cnt & 0x40) ? (io_[0x4C] & 15) + 1 : 1;
    uint32_t page = (io16(0) & 0x10) ? 0xA000 : 0;
    int w = mode == 5 ? 160 : 240, h = mode == 5 ? 128 : 160;
    for (int x = 0; x < kWidth; x++) {
        int lx = x - x % mh;
        int32_t tx = (rx + pa * lx) >> 8, ty = (ry + pc * lx) >> 8;
        if (tx < 0 || ty < 0 || tx >= w || ty >= h) { ok[x] = 0; continue; }
        if (mode == 4) {
            uint8_t ci = vram_[page + ty * 240 + tx];
            if (!ci) { ok[x] = 0; continue; }
            col[x] = pal_[ci * 2] | (pal_[ci * 2 + 1] << 8);
        } else {
            uint32_t a = (mode == 5 ? page : 0) + (ty * w + tx) * 2;
            col[x] = (vram_[a] | (vram_[a + 1] << 8)) & 0x7FFF;
        }
        ok[x] = 1;
    }
}

void GBA::render_sprites(uint16_t* col, uint8_t* prio, uint8_t* semi, uint8_t* winmask, uint8_t* ok) {
    static const uint8_t sizes[3][4][2] = {
        {{8, 8}, {16, 16}, {32, 32}, {64, 64}},
        {{16, 8}, {32, 8}, {32, 16}, {64, 32}},
        {{8, 16}, {8, 32}, {16, 32}, {32, 64}},
    };
    uint16_t dispcnt = io16(0);
    bool map1d = dispcnt & 0x40;
    bool bitmap = (dispcnt & 7) >= 3;
    int mh = (io_[0x4D] & 15) + 1, mv = (io_[0x4D] >> 4) + 1;
    for (int n = 0; n < 128; n++) {
        uint16_t a0 = oam_[n * 8] | oam_[n * 8 + 1] << 8;
        uint16_t a1 = oam_[n * 8 + 2] | oam_[n * 8 + 3] << 8;
        uint16_t a2 = oam_[n * 8 + 4] | oam_[n * 8 + 5] << 8;
        bool affine = a0 & 0x100;
        if (!affine && (a0 & 0x200)) continue; // disabled
        int shape = a0 >> 14; if (shape == 3) continue;
        int mode = (a0 >> 10) & 3; if (mode == 3) continue;
        int w = sizes[shape][a1 >> 14][0], h = sizes[shape][a1 >> 14][1];
        int bw = w, bh = h;
        if (affine && (a0 & 0x200)) { bw *= 2; bh *= 2; }
        int y = a0 & 0xFF;
        int ly = line_;
        bool mosaic = a0 & 0x1000;
        int rel = (ly - y) & 0xFF;
        if (rel >= bh) continue;
        if (mosaic) { int my = ly - ly % mv; int r2 = (my - y) & 0xFF; if (r2 < bh) rel = r2; }
        int x0 = a1 & 0x1FF; if (x0 >= 240) x0 -= 512;
        bool c256 = a0 & 0x2000;
        int tile = a2 & 0x3FF, pr = (a2 >> 10) & 3, palb = (a2 >> 12) * 16;
        if (bitmap && tile < 512) continue;
        int32_t pa = 256, pb = 0, pc = 0, pd = 256;
        if (affine) {
            int g = (a1 >> 9) & 31;
            pa = (int16_t)(oam_[g * 32 + 6] | oam_[g * 32 + 7] << 8);
            pb = (int16_t)(oam_[g * 32 + 14] | oam_[g * 32 + 15] << 8);
            pc = (int16_t)(oam_[g * 32 + 22] | oam_[g * 32 + 23] << 8);
            pd = (int16_t)(oam_[g * 32 + 30] | oam_[g * 32 + 31] << 8);
        }
        bool hf = !affine && (a1 & 0x1000), vf = !affine && (a1 & 0x2000);
        int row_tiles = map1d ? (w / 8) * (c256 ? 2 : 1) : 32;
        for (int sx = 0; sx < bw; sx++) {
            int x = x0 + sx;
            if (x < 0 || x >= kWidth) continue;
            int lsx = sx;
            if (mosaic) { int mx = x - x % mh; lsx = mx - x0; if (lsx < 0) lsx = sx; }
            int tx, ty;
            if (affine) {
                int ix = lsx - bw / 2, iy = rel - bh / 2;
                tx = ((pa * ix + pb * iy) >> 8) + w / 2;
                ty = ((pc * ix + pd * iy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else {
                tx = hf ? w - 1 - lsx : lsx;
                ty = vf ? h - 1 - rel : rel;
            }
            uint8_t ci; uint16_t c;
            if (c256) {
                int t = (tile & ~1) + (ty >> 3) * row_tiles + (tx >> 3) * 2;
                uint32_t addr = 0x10000 + (t & 0x3FF) * 32 + (ty & 7) * 8 + (tx & 7);
                ci = vram_[addr];
                if (!ci) continue;
                c = pal_[0x200 + ci * 2] | pal_[0x201 + ci * 2] << 8;
            } else {
                int t = tile + (ty >> 3) * row_tiles + (tx >> 3);
                uint32_t addr = 0x10000 + (t & 0x3FF) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1);
                ci = (vram_[addr] >> ((tx & 1) * 4)) & 15;
                if (!ci) continue;
                int pi = 0x200 + (palb + ci) * 2;
                c = pal_[pi] | pal_[pi + 1] << 8;
            }
            if (mode == 2) { winmask[x] = 1; continue; }
            if (!ok[x] || pr < prio[x]) { col[x] = c; prio[x] = (uint8_t)pr; semi[x] = mode == 1; ok[x] = 1; }
        }
    }
}

void GBA::render_line() {
    uint32_t* out = &back_[line_ * kWidth];
    uint16_t dispcnt = io16(0);
    if (dispcnt & 0x80) { for (int x = 0; x < kWidth; x++) out[x] = 0xFFFFFFFF; return; }
    int mode = dispcnt & 7;
    static uint16_t bgc[4][kWidth]; static uint8_t bgok[4][kWidth];
    static uint16_t oc[kWidth]; static uint8_t op[kWidth], osemi[kWidth], owin[kWidth], ook[kWidth];
    bool bg_on[4] = {};
    for (int i = 0; i < 4; i++) {
        if (!(dispcnt & (0x100 << i))) continue;
        switch (mode) {
        case 0: bg_on[i] = true; render_bg_text(i, bgc[i], bgok[i]); break;
        case 1: if (i < 2) { bg_on[i] = true; render_bg_text(i, bgc[i], bgok[i]); } else if (i == 2) { bg_on[i] = true; render_bg_affine(i, bgc[i], bgok[i]); } break;
        case 2: if (i >= 2) { bg_on[i] = true; render_bg_affine(i, bgc[i], bgok[i]); } break;
        case 3: case 4: case 5: if (i == 2) { bg_on[i] = true; render_bg_bitmap(mode, bgc[i], bgok[i]); } break;
        }
    }
    memset(ook, 0, sizeof ook); memset(owin, 0, sizeof owin);
    if (dispcnt & 0x1000) render_sprites(oc, op, osemi, owin, ook);
    int bgprio[4];
    for (int i = 0; i < 4; i++) bgprio[i] = io16(0x08 + i * 2) & 3;

    bool win0 = dispcnt & 0x2000, win1 = dispcnt & 0x4000, winobj = dispcnt & 0x8000;
    bool anywin = win0 || win1 || winobj;
    auto in_v = [&](int base) {
        int bottom = io_[base], top = io_[base + 1];
        if (top <= bottom) return line_ >= top && line_ < bottom;
        return line_ >= top || line_ < bottom;
    };
    bool w0v = win0 && in_v(0x44), w1v = win1 && in_v(0x46);
    uint16_t bldcnt = io16(0x50);
    int bmode = (bldcnt >> 6) & 3;
    int eva = io_[0x52] & 31, evb = io_[0x53] & 31, evy = io_[0x54] & 31;
    if (eva > 16) eva = 16; if (evb > 16) evb = 16; if (evy > 16) evy = 16;
    uint16_t backdrop = pal_[0] | pal_[1] << 8;

    for (int x = 0; x < kWidth; x++) {
        uint8_t mask = 0x3F;
        if (anywin) {
            auto in_h = [&](int base) {
                int right = io_[base], left = io_[base + 1];
                if (left <= right) return x >= left && x < right;
                return x >= left || x < right;
            };
            if (w0v && in_h(0x40)) mask = io_[0x48];
            else if (w1v && in_h(0x42)) mask = io_[0x49];
            else if (winobj && owin[x]) mask = io_[0x4B];
            else mask = io_[0x4A];
        }
        // find the two topmost layers
        int layer[2] = {5, 5}; uint16_t color[2] = {backdrop, backdrop}; int found = 0;
        for (int p = 0; p < 4 && found < 2; p++) {
            if (ook[x] && op[x] == p && (mask & 0x10)) { layer[found] = 4; color[found] = oc[x]; found++; if (found == 2) break; }
            for (int i = 0; i < 4 && found < 2; i++)
                if (bg_on[i] && bgprio[i] == p && bgok[i][x] && (mask & (1 << i))) { layer[found] = i; color[found] = bgc[i][x]; found++; }
        }
        uint16_t c = color[0];
        bool top1 = bldcnt & (1 << layer[0]), bot2 = bldcnt & (0x100 << layer[1]);
        auto alpha = [&](uint16_t a, uint16_t b) {
            int r = ((a & 31) * eva + (b & 31) * evb) >> 4;
            int g = (((a >> 5) & 31) * eva + ((b >> 5) & 31) * evb) >> 4;
            int bl = (((a >> 10) & 31) * eva + ((b >> 10) & 31) * evb) >> 4;
            if (r > 31) r = 31; if (g > 31) g = 31; if (bl > 31) bl = 31;
            return (uint16_t)(r | g << 5 | bl << 10);
        };
        if (layer[0] == 4 && osemi[x] && bot2) c = alpha(color[0], color[1]);
        else if ((mask & 0x20) && top1) {
            if (bmode == 1 && bot2) c = alpha(color[0], color[1]);
            else if (bmode == 2 || bmode == 3) {
                int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                if (bmode == 2) { r += ((31 - r) * evy) >> 4; g += ((31 - g) * evy) >> 4; b += ((31 - b) * evy) >> 4; }
                else { r -= (r * evy) >> 4; g -= (g * evy) >> 4; b -= (b * evy) >> 4; }
                c = (uint16_t)(r | g << 5 | b << 10);
            }
        }
        out[x] = to_rgb(c);
    }
}

} // namespace gba
