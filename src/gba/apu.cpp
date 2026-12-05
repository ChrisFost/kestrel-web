// GBA sound: the four Game Boy-style tone/wave/noise channels plus the two Direct Sound
// FIFOs (8-bit PCM fed by timers and DMA). Written from GBATEK's sound controller sections.
#include "gba.h"
#include <algorithm>
#include <cstring>

namespace gba {

static constexpr int64_t kClock = 16777216;
static const uint8_t kDuty[4][8] = {{0,0,0,0,0,0,0,1},{1,0,0,0,0,0,0,1},{1,0,0,0,0,1,1,1},{0,1,1,1,1,1,1,0}};

void GBA::apu_reset() {
    for (auto& s : sq_) s = Sq{};
    wv_ = Wv{}; ns_ = Ns{};
    for (auto& f : fifo_) f = Fifo{};
    fs_cycles_ = 0; fs_step_ = 0; sample_phase_ = 0;
    acc_l_ = acc_r_ = 0; acc_n_ = 0; hp_l_ = hp_r_ = 0;
    apu_pending_ = 0;
}

static int sq_period(int f) { return (2048 - f) * 16; }

uint8_t GBA::apu_read(uint32_t off) {
    if (off >= 0x90 && off < 0xA0) {
        int bank = wv_.bank ^ 1; // the CPU sees the bank that is not playing
        return wv_.ram[bank * 16 + (off - 0x90)];
    }
    if (off >= 0xA0) return 0;
    if (off == 0x84) {
        uint8_t v = io_[0x84] & 0x80;
        if (sq_[0].on) v |= 1; if (sq_[1].on) v |= 2; if (wv_.on) v |= 4; if (ns_.on) v |= 8;
        return v;
    }
    static const uint8_t mask[0x30] = {
        0x7F,0x00, 0xC0,0xFF, 0x00,0x40, 0x00,0x00, // 60..67
        0xC0,0xFF, 0x00,0x00, 0x00,0x40, 0x00,0x00, // 68..6F
        0xE0,0x00, 0x00,0xE0, 0x00,0x40, 0x00,0x00, // 70..77
        0x00,0xFF, 0x00,0x00, 0xFF,0x40, 0x00,0x00, // 78..7F
        0x77,0xFF, 0x0F,0x77, 0x80,0x00, 0x00,0x00, // 80..87
        0xFF,0xC3, 0x00,0x00, 0x00,0x00, 0x00,0x00, // 88..8F
    };
    return io_[off] & mask[off - 0x60];
}

void GBA::apu_write(uint32_t off, uint8_t v) {
    if (off >= 0xA0 && off < 0xA8) {
        Fifo& f = fifo_[off >= 0xA4];
        if (f.count < 32) { f.buf[f.wr] = (int8_t)v; f.wr = (f.wr + 1) & 31; f.count++; }
        return;
    }
    if (off >= 0x90 && off < 0xA0) { wv_.ram[(wv_.bank ^ 1) * 16 + (off - 0x90)] = v; return; }
    bool master = io_[0x84] & 0x80;
    if (!master && off < 0x80) return; // PSG registers are locked while sound is off
    io_[off] = v;
    switch (off) {
    case 0x60: sq_[0].sw_shift = v & 7; sq_[0].sw_neg = (v >> 3) & 1; sq_[0].sw_per = (v >> 4) & 7; break;
    case 0x62: case 0x68: { Sq& s = sq_[off == 0x68]; s.len = 64 - (v & 63); s.duty = v >> 6; break; }
    case 0x63: case 0x69: { Sq& s = sq_[off == 0x69]; s.env_per = v & 7; s.env_dir = (v >> 3) & 1; s.env_init = v >> 4; if (!(v & 0xF8)) s.on = false; break; }
    case 0x64: case 0x6C: { Sq& s = sq_[off == 0x6C]; s.freq = (s.freq & 0x700) | v; break; }
    case 0x65: case 0x6D: {
        int i = off == 0x6D; Sq& s = sq_[i];
        s.freq = (s.freq & 0xFF) | ((v & 7) << 8); s.len_en = v & 0x40;
        if (v & 0x80) {
            s.on = (io_[i ? 0x69 : 0x63] & 0xF8) != 0;
            if (!s.len) s.len = 64;
            s.timer = sq_period(s.freq); s.vol = s.env_init; s.env_t = s.env_per ? s.env_per : 8;
            if (i == 0) {
                s.sw_shadow = s.freq; s.sw_t = s.sw_per ? s.sw_per : 8; s.sw_en = s.sw_per || s.sw_shift;
                if (s.sw_shift) { int d = s.sw_shadow >> s.sw_shift; if (!s.sw_neg && s.sw_shadow + d > 2047) s.on = false; }
            }
        }
        break;
    }
    case 0x70: wv_.dim = (v >> 5) & 1; wv_.bank = (v >> 6) & 1; wv_.dac = v & 0x80; if (!wv_.dac) wv_.on = false; break;
    case 0x72: wv_.len = 256 - v; break;
    case 0x73: wv_.vol = (v >> 5) & 3; wv_.force75 = v & 0x80; break;
    case 0x74: wv_.freq = (wv_.freq & 0x700) | v; break;
    case 0x75:
        wv_.freq = (wv_.freq & 0xFF) | ((v & 7) << 8); wv_.len_en = v & 0x40;
        if (v & 0x80) { wv_.on = wv_.dac; if (!wv_.len) wv_.len = 256; wv_.timer = (2048 - wv_.freq) * 8; wv_.pos = 0; }
        break;
    case 0x78: ns_.len = 64 - (v & 63); break;
    case 0x79: ns_.env_per = v & 7; ns_.env_dir = (v >> 3) & 1; ns_.env_init = v >> 4; if (!(v & 0xF8)) ns_.on = false; break;
    case 0x7C: { int r = v & 7, s = v >> 4; ns_.div = (r ? r * 64 : 32) << s; ns_.w7 = v & 8; break; }
    case 0x7D:
        ns_.len_en = v & 0x40;
        if (v & 0x80) { ns_.on = (io_[0x79] & 0xF8) != 0; if (!ns_.len) ns_.len = 64; ns_.timer = ns_.div; ns_.lfsr = 0x7FFF; ns_.vol = ns_.env_init; ns_.env_t = ns_.env_per ? ns_.env_per : 8; }
        break;
    case 0x83:
        if (v & 0x08) fifo_[0] = Fifo{};
        if (v & 0x80) fifo_[1] = Fifo{};
        io_[0x83] &= 0x77;
        break;
    case 0x84:
        if (!(v & 0x80)) { // power off: clear the PSG side
            for (int o = 0x60; o < 0x82; o++) io_[o] = 0;
            for (auto& s : sq_) s = Sq{};
            wv_.on = false; ns_.on = false;
        }
        break;
    }
}

void GBA::fifo_push(int f, uint32_t v) {
    for (int i = 0; i < 4; i++) apu_write(0xA0 + f * 4 + i, (v >> (8 * i)) & 0xFF);
}

void GBA::fifo_timer(int timer) {
    uint16_t cnth = io16(0x82);
    for (int f = 0; f < 2; f++) {
        int sel = (cnth >> (f ? 14 : 10)) & 1;
        if (sel != timer) continue;
        apu_flush();
        Fifo& q = fifo_[f];
        if (q.count) { q.cur = q.buf[q.rd]; q.rd = (q.rd + 1) & 31; q.count--; }
        if (q.count <= 16) {
            uint32_t addr = 0x040000A0 + f * 4;
            for (int ch = 1; ch <= 2; ch++) if ((dma_[ch].dst & 0x0FFFFFFF) == addr) { dma_fifo(ch); break; }
        }
    }
}

void GBA::apu_frame_seq() {
    int st = fs_step_;
    fs_step_ = (fs_step_ + 1) & 7;
    if (!(st & 1)) { // length
        for (auto& s : sq_) if (s.len_en && s.len > 0 && --s.len == 0) s.on = false;
        if (wv_.len_en && wv_.len > 0 && --wv_.len == 0) wv_.on = false;
        if (ns_.len_en && ns_.len > 0 && --ns_.len == 0) ns_.on = false;
    }
    if (st == 2 || st == 6) { // sweep
        Sq& s = sq_[0];
        if (--s.sw_t <= 0) {
            s.sw_t = s.sw_per ? s.sw_per : 8;
            if (s.sw_en && s.sw_per) {
                int d = s.sw_shadow >> s.sw_shift;
                int nf = s.sw_neg ? s.sw_shadow - d : s.sw_shadow + d;
                if (nf > 2047) s.on = false;
                else if (s.sw_shift) { s.sw_shadow = nf; s.freq = nf; }
            }
        }
    }
    if (st == 7) { // envelope
        auto env = [](int per, int dir, int& t, int& vol) {
            if (!per) return;
            if (--t <= 0) { t = per; if (dir && vol < 15) vol++; else if (!dir && vol > 0) vol--; }
        };
        for (auto& s : sq_) env(s.env_per, s.env_dir, s.env_t, s.vol);
        env(ns_.env_per, ns_.env_dir, ns_.env_t, ns_.vol);
    }
}

void GBA::apu_run(int cycles) {
    const int64_t per_sample = kClock; // compare sample_phase_ (cycles * rate) against clock
    while (cycles > 0) {
        // chunk up to the next output sample
        int64_t need = (per_sample - sample_phase_ + sample_rate_ - 1) / sample_rate_;
        int chunk = (int)std::min<int64_t>(cycles, std::max<int64_t>(1, need));
        cycles -= chunk;
        bool master = io_[0x84] & 0x80;
        int l = 0, r = 0;
        if (master) {
            fs_cycles_ += chunk;
            while (fs_cycles_ >= 32768) { fs_cycles_ -= 32768; apu_frame_seq(); }
            for (auto& s : sq_) {
                if (!s.on) continue;
                s.timer -= chunk;
                while (s.timer <= 0) { s.timer += sq_period(s.freq); s.pos = (s.pos + 1) & 7; }
            }
            if (wv_.on) {
                wv_.timer -= chunk;
                while (wv_.timer <= 0) { wv_.timer += (2048 - wv_.freq) * 8; wv_.pos = (wv_.pos + 1) & (wv_.dim ? 63 : 31); }
            }
            if (ns_.on) {
                ns_.timer -= chunk;
                while (ns_.timer <= 0) {
                    ns_.timer += ns_.div;
                    int bit = (ns_.lfsr ^ (ns_.lfsr >> 1)) & 1;
                    ns_.lfsr = (uint16_t)((ns_.lfsr >> 1) | (bit << 14));
                    if (ns_.w7) ns_.lfsr = (uint16_t)((ns_.lfsr & ~0x40) | (bit << 6));
                }
            }
            int amp[4];
            for (int i = 0; i < 2; i++) amp[i] = sq_[i].on ? (kDuty[sq_[i].duty][sq_[i].pos] ? sq_[i].vol : 0) * 2 - sq_[i].vol : 0;
            if (wv_.on && wv_.vol | wv_.force75) {
                int idx = wv_.pos; int bank = wv_.dim ? (wv_.bank ^ (idx >> 5)) : wv_.bank;
                uint8_t b = wv_.ram[bank * 16 + ((idx & 31) >> 1)];
                int smp = (idx & 1) ? (b & 15) : (b >> 4);
                if (wv_.force75) smp = smp * 3 / 4; else smp >>= (wv_.vol - 1);
                amp[2] = smp * 2 - 15;
            } else amp[2] = 0;
            amp[3] = ns_.on ? ((ns_.lfsr & 1) ? -ns_.vol : ns_.vol) : 0;
            uint16_t cl = io16(0x80), ch = io16(0x82);
            int pl = 0, pr = 0;
            for (int i = 0; i < 4; i++) { if (cl & (0x1000 << i)) pl += amp[i]; if (cl & (0x100 << i)) pr += amp[i]; }
            pl *= ((cl >> 4) & 7) + 1; pr *= (cl & 7) + 1;
            int psh = 2 - (ch & 3); if (psh < 0) psh = 0;
            pl = (pl >> psh) / 2; pr = (pr >> psh) / 2;
            int a = fifo_[0].cur * ((ch & 4) ? 2 : 1), b = fifo_[1].cur * ((ch & 8) ? 2 : 1);
            l = pl + ((ch & 0x200) ? a : 0) + ((ch & 0x2000) ? b : 0);
            r = pr + ((ch & 0x100) ? a : 0) + ((ch & 0x1000) ? b : 0);
        }
        acc_l_ += (double)l * chunk; acc_r_ += (double)r * chunk; acc_n_ += chunk;
        sample_phase_ += (int64_t)chunk * sample_rate_;
        if (sample_phase_ >= per_sample) {
            sample_phase_ -= per_sample;
            double ol = acc_l_ / acc_n_, orr = acc_r_ / acc_n_;
            acc_l_ = acc_r_ = 0; acc_n_ = 0;
            // remove DC (PSG channels are unipolar on hardware)
            hp_l_ += (ol - hp_l_) * 0.0015; hp_r_ += (orr - hp_r_) * 0.0015;
            double sl = (ol - hp_l_) * 40.0, sr = (orr - hp_r_) * 40.0;
            if (sl > 32767) sl = 32767; if (sl < -32768) sl = -32768;
            if (sr > 32767) sr = 32767; if (sr < -32768) sr = -32768;
            audio_out_.push_back((int16_t)sl); audio_out_.push_back((int16_t)sr);
            if (audio_out_.size() > 48000 * 2) audio_out_.erase(audio_out_.begin(), audio_out_.begin() + 24000);
        }
    }
}

} // namespace gba
