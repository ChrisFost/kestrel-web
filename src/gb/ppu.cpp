// PPU: mode timing, STAT interrupts and a scanline renderer for DMG and CGB modes.
#include "gb.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>

namespace gb {

static const int kM2Delay = 4; // lines 1-143: STAT reads mode 2 from dot 4, the OAM interrupt fires at dot 0

void GameBoy::update_stat_irq() {
    if (!(lcdc_ & 0x80)) return;
    bool coinc = ly_ == lyc_;
    stat_ = (stat_ & ~4) | (coinc ? 4 : 0);
    bool line = (coinc && (stat_ & 0x40)) ||
                (mode_ == 0 && (stat_ & 0x08)) ||
                (mode_ == 1 && (stat_ & 0x10)) ||
                ((mode_ == 2 || oam_irq_early_) && (stat_ & 0x20)) ||
                (mode_ == 1 && line_ == 144 && dot_ == 0 && (stat_ & 0x20)); // OAM-int fires at vblank start too
    if (line && !stat_line_) if_ |= 0x02;
    stat_line_ = line;
}

void GameBoy::ppu_set_mode(int m) {
    mode_ = m;
    if (m == 0 && hdma_active_ && line_ < 144) hdma_pending_ = true;
    update_stat_irq();
}

void GameBoy::compute_mode3_len() {
    const int extra = -4; // tuned so HBlank starts at dot 252 (SCX=0, no sprites), per mooneye timing tests
    int len = 172 + extra + (scx_ & 7);
    if (lcdc_ & 2) {
        int h = (lcdc_ & 4) ? 16 : 8, n = 0;
        for (int i = 0; i < 40 && n < 10; i++) {
            int y = oam_[i * 4] - 16;
            if (ly_ >= y && ly_ < y + h) n++;
        }
        len += n * 6;
    }
    if ((lcdc_ & 0x20) && wy_hit_ && wx_ < 167) len += 6;
    if (len > 289) len = 289;
    mode3_len_ = len;
}

void GameBoy::ppu_tick(int dots) {
    if (!(lcdc_ & 0x80)) return;
    for (int i = 0; i < dots; i++) {
        dot_++;
        if (line_ < 144) {
            if (dot_ == 4 && oam_irq_early_) {
                oam_irq_early_ = false;
                ppu_set_mode(2);
            } else if (dot_ == 80 + kM2Delay) {
                compute_mode3_len();
                render_line();
                ppu_set_mode(3);
            } else if (dot_ == 80 + kM2Delay + mode3_len_) {
                ppu_set_mode(0);
            }
        } else if (line_ == 153 && dot_ == 4) {
            ly_ = 0;
            update_stat_irq();
        }
        if (dot_ >= 456) {
            dot_ = 0;
            lcd_first_line_ = false;
            line_++;
            if (line_ == 154) { line_ = 0; wy_hit_ = false; win_line_ = 0; }
            ly_ = (uint8_t)line_;
            if (line_ == 144) {
                if_ |= 0x01;
                front_.swap(back_);
                frame_done_ = true;
                ppu_set_mode(1);
            } else if (line_ < 144) {
                if (ly_ == wy_) wy_hit_ = true;
                if (line_ == 0 || !kM2Delay) ppu_set_mode(2);
                else { oam_irq_early_ = true; update_stat_irq(); }
            } else {
                update_stat_irq();
            }
        }
    }
}

uint32_t GameBoy::cgb_color(const uint8_t* pal, int idx) const {
    uint16_t c = (uint16_t)(pal[idx * 2] | (pal[idx * 2 + 1] << 8));
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    int R, G, B;
    if (color_correction) {
        // Approximate the washed-out GBC LCD
        R = (r * 26 + g * 4 + b * 2) * 255 / (32 * 31);
        G = (g * 24 + b * 8) * 255 / (32 * 31);
        B = (r * 6 + g * 4 + b * 22) * 255 / (32 * 31);
    } else {
        R = (r << 3) | (r >> 2); G = (g << 3) | (g >> 2); B = (b << 3) | (b >> 2);
    }
    return 0xFF000000u | (R << 16) | (G << 8) | B;
}

void GameBoy::render_line() {
    const int ly = ly_;
    if (ly >= kHeight) return;
    uint32_t* out = &back_[ly * kWidth];
    const bool cgbm = cgb_ && !compat_;
    const uint8_t* vr = vram_.data();

    // ---- background + window ----
    bool win_enabled = (lcdc_ & 0x20) && wy_hit_ && wx_ < 167;
    bool bg_on = cgbm || (lcdc_ & 1);
    if (!cgbm && !(lcdc_ & 1)) win_enabled = false;
    int win_x0 = wx_ - 7;
    bool win_drawn = false;
    for (int x = 0; x < kWidth; x++) {
        int ci = 0; uint8_t attr = 0;
        if (bg_on) {
            uint16_t map; int px, py;
            if (win_enabled && x >= win_x0) {
                map = (lcdc_ & 0x40) ? 0x1C00 : 0x1800;
                px = x - win_x0; py = win_line_;
                win_drawn = true;
            } else {
                map = (lcdc_ & 0x08) ? 0x1C00 : 0x1800;
                px = (x + scx_) & 255; py = (ly + scy_) & 255;
            }
            int mi = map + (py >> 3) * 32 + (px >> 3);
            uint8_t tile = vr[mi];
            if (cgbm) attr = vr[0x2000 + mi];
            int base = (lcdc_ & 0x10) ? tile * 16 : 0x1000 + (int8_t)tile * 16;
            int row = py & 7; if (attr & 0x40) row = 7 - row;
            int col = px & 7; if (attr & 0x20) col = 7 - col;
            int bank = (attr & 0x08) ? 0x2000 : 0;
            uint8_t lo = vr[bank + base + row * 2], hi = vr[bank + base + row * 2 + 1];
            int bit = 7 - col;
            ci = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
        }
        line_bg_[x] = (uint8_t)ci;
        line_bgpri_[x] = attr & 0x80;
        if (cgbm) out[x] = cgb_color(bg_pal_ + (attr & 7) * 8, ci);
        else if (compat_) out[x] = cgb_color(bg_pal_, (bgp_ >> (ci * 2)) & 3);
        else out[x] = dmg_pal_[(bgp_ >> (ci * 2)) & 3];
    }
    if (win_drawn) win_line_++;

    // ---- sprites ----
    if (!(lcdc_ & 2)) return;
    int h = (lcdc_ & 4) ? 16 : 8;
    int sel[10], n = 0;
    for (int i = 0; i < 40 && n < 10; i++) {
        int y = oam_[i * 4] - 16;
        if (ly >= y && ly < y + h) sel[n++] = i;
    }
    bool xprio = !cgbm || (opri_ & 1);
    if (xprio) std::stable_sort(sel, sel + n, [&](int a, int b) { return oam_[a * 4 + 1] < oam_[b * 4 + 1]; });

    uint8_t sci[kWidth]; uint8_t sattr[kWidth];
    memset(sci, 0, sizeof sci);
    for (int k = 0; k < n; k++) {
        int i = sel[k];
        int y = oam_[i * 4] - 16, sx = oam_[i * 4 + 1] - 8;
        uint8_t tile = oam_[i * 4 + 2], attr = oam_[i * 4 + 3];
        if (h == 16) tile &= 0xFE;
        int row = ly - y; if (attr & 0x40) row = h - 1 - row;
        int bank = (cgbm && (attr & 0x08)) ? 0x2000 : 0;
        uint8_t lo = vr[bank + tile * 16 + row * 2], hi = vr[bank + tile * 16 + row * 2 + 1];
        for (int c = 0; c < 8; c++) {
            int x = sx + c;
            if (x < 0 || x >= kWidth || sci[x]) continue;
            int bit = (attr & 0x20) ? c : 7 - c;
            int ci = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
            if (!ci) continue;
            sci[x] = (uint8_t)ci; sattr[x] = attr;
        }
    }
    for (int x = 0; x < kWidth; x++) {
        int ci = sci[x];
        if (!ci) continue;
        uint8_t attr = sattr[x];
        bool bg_wins;
        if (cgbm) bg_wins = (lcdc_ & 1) && line_bg_[x] && (line_bgpri_[x] || (attr & 0x80));
        else bg_wins = (attr & 0x80) && line_bg_[x];
        if (bg_wins) continue;
        if (cgbm) out[x] = cgb_color(ob_pal_ + (attr & 7) * 8, ci);
        else {
            uint8_t pal = (attr & 0x10) ? obp1_ : obp0_;
            int shade = (pal >> (ci * 2)) & 3;
            if (compat_) out[x] = cgb_color(ob_pal_ + ((attr & 0x10) ? 8 : 0), shade);
            else out[x] = dmg_pal_[shade];
        }
    }
}

} // namespace gb
