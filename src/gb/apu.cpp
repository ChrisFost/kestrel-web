#include "apu.h"
#include <cstring>
#include <algorithm>

namespace gb {

static const uint8_t kDuty[4][8] = {
    {0,0,0,0,0,0,0,1}, {1,0,0,0,0,0,0,1}, {1,0,0,0,0,1,1,1}, {0,1,1,1,1,1,1,0}};
static const uint8_t kReadMask[0x30] = {
    0x80,0x3F,0x00,0xFF,0xBF, 0xFF,0x3F,0x00,0xFF,0xBF,
    0x7F,0xFF,0x9F,0xFF,0xBF, 0xFF,0xFF,0x00,0x00,0xBF,
    0x00,0x00,0x70, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};

void APU::reset(bool cgb) {
    cgb_ = cgb;
    power_ = true;
    fs_step_ = 0;
    memset(regs_, 0, sizeof regs_);
    sq_[0] = Square(); sq_[1] = Square(); wave_ = Wave(); noise_ = Noise();
    // wave RAM power-up pattern differs per model; any value is fine for software
    static const uint8_t dmg_wave[16] = {0x84,0x40,0x43,0xAA,0x2D,0x78,0x92,0x3C,0x60,0x59,0x59,0xB0,0x34,0xB8,0x2E,0xDA};
    static const uint8_t cgb_wave[16] = {0x00,0xFF,0x00,0xFF,0x00,0xFF,0x00,0xFF,0x00,0xFF,0x00,0xFF,0x00,0xFF,0x00,0xFF};
    memcpy(wave_ram_, cgb ? cgb_wave : dmg_wave, 16);
    // Post-boot register state (Pan Docs "Power Up Sequence")
    write(0xFF26, 0x80);
    write(0xFF10, 0x80); write(0xFF11, 0xBF); write(0xFF12, 0xF3); write(0xFF13, 0xFF);
    write(0xFF16, 0x3F); write(0xFF17, 0x00); write(0xFF18, 0xFF);
    write(0xFF1A, 0x7F); write(0xFF1B, 0xFF); write(0xFF1C, 0x9F); write(0xFF1D, 0xFF);
    write(0xFF20, 0xFF); write(0xFF21, 0x00); write(0xFF22, 0x00);
    write(0xFF24, 0x77); write(0xFF25, 0xF3);
    // Boot ROM leaves channel 1 on after its chime (length/env finished, volume 0 is fine)
    sq_[0].on = false;
    out_.clear();
    hp_l_ = hp_r_ = 0;
}

int APU::sweep_calc(bool update) {
    Square& c = sq_[0];
    int delta = c.sw_shadow >> c.sw_shift;
    int nf;
    if (c.sw_neg) { nf = c.sw_shadow - delta; c.sw_neg_used = true; }
    else nf = c.sw_shadow + delta;
    if (nf > 2047) c.on = false;
    (void)update;
    return nf;
}

void APU::clock_length() {
    for (auto& c : sq_) if (c.len_en && c.length > 0 && --c.length == 0) c.on = false;
    if (wave_.len_en && wave_.length > 0 && --wave_.length == 0) wave_.on = false;
    if (noise_.len_en && noise_.length > 0 && --noise_.length == 0) noise_.on = false;
}

void APU::clock_envelope() {
    auto env = [](int& period, int& timer, int dir, int& vol) {
        if (period == 0) return;
        if (timer > 0) timer--;
        if (timer == 0) {
            timer = period;
            if (dir && vol < 15) vol++;
            else if (!dir && vol > 0) vol--;
        }
    };
    for (auto& c : sq_) env(c.env_period, c.env_timer, c.env_dir, c.volume);
    env(noise_.env_period, noise_.env_timer, noise_.env_dir, noise_.volume);
}

void APU::clock_sweep() {
    Square& c = sq_[0];
    if (c.sw_timer > 0) c.sw_timer--;
    if (c.sw_timer == 0) {
        c.sw_timer = c.sw_period ? c.sw_period : 8;
        if (c.sw_en && c.sw_period) {
            int nf = sweep_calc(true);
            if (nf <= 2047 && c.sw_shift) {
                c.sw_shadow = nf; c.freq = nf;
                regs_[3] = nf & 0xFF; regs_[4] = (regs_[4] & ~7) | ((nf >> 8) & 7);
                sweep_calc(false);
            }
        }
    }
}

void APU::frame_sequencer() {
    if (!power_) return;
    int s = fs_step_;
    if ((s & 1) == 0) clock_length();
    if (s == 2 || s == 6) clock_sweep();
    if (s == 7) clock_envelope();
    fs_step_ = (s + 1) & 7;
}

void APU::trigger(int ch) {
    bool extra = (fs_step_ & 1) == 1; // next step won't clock length
    if (ch < 2) {
        Square& c = sq_[ch];
        c.on = c.dac;
        if (c.length == 0) { c.length = 64; if (c.len_en && extra) c.length--; }
        c.timer = (2048 - c.freq) * 4;
        c.env_timer = c.env_period; c.volume = c.env_init;
        if (ch == 0) {
            c.sw_shadow = c.freq;
            c.sw_timer = c.sw_period ? c.sw_period : 8;
            c.sw_en = c.sw_period || c.sw_shift;
            c.sw_neg_used = false;
            if (c.sw_shift) sweep_calc(false);
        }
    } else if (ch == 2) {
        wave_.on = wave_.dac;
        if (wave_.length == 0) { wave_.length = 256; if (wave_.len_en && extra) wave_.length--; }
        wave_.timer = (2048 - wave_.freq) * 2 + 6;
        wave_.pos = 0;
    } else {
        noise_.on = noise_.dac;
        if (noise_.length == 0) { noise_.length = 64; if (noise_.len_en && extra) noise_.length--; }
        noise_.timer = noise_.divisor;
        noise_.env_timer = noise_.env_period; noise_.volume = noise_.env_init;
        noise_.lfsr = 0x7FFF;
    }
}

uint8_t APU::read(uint16_t a) const {
    if (a >= 0xFF30 && a <= 0xFF3F) {
        if (wave_.on) return wave_ram_[wave_.pos >> 1];
        return wave_ram_[a - 0xFF30];
    }
    if (a < 0xFF10 || a > 0xFF2F) return 0xFF;
    int i = a - 0xFF10;
    if (a == 0xFF26) {
        return (power_ ? 0x80 : 0) | 0x70 | (sq_[0].on ? 1 : 0) | (sq_[1].on ? 2 : 0) |
               (wave_.on ? 4 : 0) | (noise_.on ? 8 : 0);
    }
    return regs_[i] | kReadMask[i];
}

void APU::write(uint16_t a, uint8_t v) {
    if (a >= 0xFF30 && a <= 0xFF3F) {
        if (wave_.on) wave_ram_[wave_.pos >> 1] = v;
        else wave_ram_[a - 0xFF30] = v;
        return;
    }
    if (a < 0xFF10 || a > 0xFF2F) return;
    if (a == 0xFF26) {
        bool p = (v & 0x80) != 0;
        if (power_ && !p) {
            // Power off: clear all registers
            for (uint16_t r = 0xFF10; r <= 0xFF25; r++) {
                if (!cgb_ && (r == 0xFF11 || r == 0xFF16 || r == 0xFF1B || r == 0xFF20)) {
                    // DMG keeps length counters; write zero duty only
                    if (r == 0xFF11 || r == 0xFF16) { regs_[r - 0xFF10] = 0; }
                    continue;
                }
                write(r, 0);
            }
            int l0 = sq_[0].length, l1 = sq_[1].length, l2 = wave_.length, l3 = noise_.length;
            sq_[0] = Square(); sq_[1] = Square(); wave_ = Wave(); noise_ = Noise();
            if (!cgb_) { sq_[0].length = l0; sq_[1].length = l1; wave_.length = l2; noise_.length = l3; }
            memset(regs_, 0, 0x16);
            power_ = false;
        } else if (!power_ && p) {
            power_ = true;
            fs_step_ = 0;
            sq_[0].duty_pos = sq_[1].duty_pos = 0;
        }
        return;
    }
    int i = a - 0xFF10;
    if (!power_) {
        // Only length counters are writable while off (DMG)
        if (!cgb_) {
            if (a == 0xFF11) sq_[0].length = 64 - (v & 63);
            else if (a == 0xFF16) sq_[1].length = 64 - (v & 63);
            else if (a == 0xFF1B) wave_.length = 256 - v;
            else if (a == 0xFF20) noise_.length = 64 - (v & 63);
        }
        return;
    }
    regs_[i] = v;
    switch (a) {
    case 0xFF10: {
        Square& c = sq_[0];
        c.sw_period = (v >> 4) & 7; int neg = (v >> 3) & 1; c.sw_shift = v & 7;
        if (c.sw_neg && !neg && c.sw_neg_used) c.on = false;
        c.sw_neg = neg;
        break;
    }
    case 0xFF11: case 0xFF16: {
        Square& c = sq_[a == 0xFF11 ? 0 : 1];
        c.duty = v >> 6; c.length = 64 - (v & 63);
        break;
    }
    case 0xFF12: case 0xFF17: {
        Square& c = sq_[a == 0xFF12 ? 0 : 1];
        c.env_init = v >> 4; c.env_dir = (v >> 3) & 1; c.env_period = v & 7;
        c.dac = (v & 0xF8) != 0; if (!c.dac) c.on = false;
        break;
    }
    case 0xFF13: case 0xFF18: {
        Square& c = sq_[a == 0xFF13 ? 0 : 1];
        c.freq = (c.freq & 0x700) | v;
        break;
    }
    case 0xFF14: case 0xFF19: {
        int ch = a == 0xFF14 ? 0 : 1;
        Square& c = sq_[ch];
        c.freq = (c.freq & 0xFF) | ((v & 7) << 8);
        bool was = c.len_en; c.len_en = (v & 0x40) != 0;
        if (!was && c.len_en && (fs_step_ & 1) && c.length > 0) { if (--c.length == 0 && !(v & 0x80)) c.on = false; }
        if (v & 0x80) trigger(ch);
        break;
    }
    case 0xFF1A: wave_.dac = (v & 0x80) != 0; if (!wave_.dac) wave_.on = false; break;
    case 0xFF1B: wave_.length = 256 - v; break;
    case 0xFF1C: wave_.vol_code = (v >> 5) & 3; break;
    case 0xFF1D: wave_.freq = (wave_.freq & 0x700) | v; break;
    case 0xFF1E: {
        wave_.freq = (wave_.freq & 0xFF) | ((v & 7) << 8);
        bool was = wave_.len_en; wave_.len_en = (v & 0x40) != 0;
        if (!was && wave_.len_en && (fs_step_ & 1) && wave_.length > 0) { if (--wave_.length == 0 && !(v & 0x80)) wave_.on = false; }
        if (v & 0x80) trigger(2);
        break;
    }
    case 0xFF20: noise_.length = 64 - (v & 63); break;
    case 0xFF21:
        noise_.env_init = v >> 4; noise_.env_dir = (v >> 3) & 1; noise_.env_period = v & 7;
        noise_.dac = (v & 0xF8) != 0; if (!noise_.dac) noise_.on = false;
        break;
    case 0xFF22: {
        static const int div[8] = {8, 16, 32, 48, 64, 80, 96, 112};
        noise_.shift = v >> 4; noise_.width7 = (v >> 3) & 1;
        noise_.divisor = div[v & 7] << noise_.shift;
        break;
    }
    case 0xFF23: {
        bool was = noise_.len_en; noise_.len_en = (v & 0x40) != 0;
        if (!was && noise_.len_en && (fs_step_ & 1) && noise_.length > 0) { if (--noise_.length == 0 && !(v & 0x80)) noise_.on = false; }
        if (v & 0x80) trigger(3);
        break;
    }
    case 0xFF24: nr50_ = v; break;
    case 0xFF25: nr51_ = v; break;
    default: break;
    }
}

int APU::out_digital(int ch) const {
    switch (ch) {
    case 0: case 1: {
        const Square& c = sq_[ch];
        if (!c.on) return 0;
        return kDuty[c.duty][c.duty_pos] ? c.volume : 0;
    }
    case 2: {
        if (!wave_.on || wave_.vol_code == 0) return 0;
        return wave_.sample >> (wave_.vol_code - 1);
    }
    default:
        if (!noise_.on) return 0;
        return (~noise_.lfsr & 1) ? noise_.volume : 0;
    }
}

uint8_t APU::pcm12() const { return (uint8_t)(out_digital(0) | (out_digital(1) << 4)); }
uint8_t APU::pcm34() const { return (uint8_t)(out_digital(2) | (out_digital(3) << 4)); }

void APU::tick(int n) {
    if (power_) {
        for (int ch = 0; ch < 2; ch++) {
            Square& c = sq_[ch];
            c.timer -= n;
            while (c.timer <= 0) { c.timer += (2048 - c.freq) * 4; c.duty_pos = (c.duty_pos + 1) & 7; }
        }
        if (wave_.on) {
            wave_.timer -= n;
            while (wave_.timer <= 0) {
                wave_.timer += (2048 - wave_.freq) * 2;
                wave_.pos = (wave_.pos + 1) & 31;
                uint8_t b = wave_ram_[wave_.pos >> 1];
                wave_.sample = (wave_.pos & 1) ? (b & 0x0F) : (b >> 4);
            }
        }
        if (noise_.on) {
            noise_.timer -= n;
            while (noise_.timer <= 0) {
                noise_.timer += noise_.divisor;
                int x = (noise_.lfsr ^ (noise_.lfsr >> 1)) & 1;
                noise_.lfsr = (uint16_t)((noise_.lfsr >> 1) | (x << 14));
                if (noise_.width7) noise_.lfsr = (uint16_t)((noise_.lfsr & ~0x40) | (x << 6));
            }
        }
    }
    // Mix (analog DAC model: digital 0..15 -> +1..-1; disabled DAC -> 0)
    double l = 0, r = 0;
    if (power_) {
        bool dac[4] = {sq_[0].dac, sq_[1].dac, wave_.dac, noise_.dac};
        for (int ch = 0; ch < 4; ch++) {
            if (!dac[ch] || channel_mute[ch]) continue;
            double s = 1.0 - out_digital(ch) / 7.5;
            if (nr51_ & (0x10 << ch)) l += s;
            if (nr51_ & (0x01 << ch)) r += s;
        }
        l *= (((nr50_ >> 4) & 7) + 1) / 8.0;
        r *= ((nr50_ & 7) + 1) / 8.0;
    }
    acc_l_ += l * n; acc_r_ += r * n; acc_n_ += n;
    phase_ += (int64_t)n * sample_rate_;
    if (phase_ >= 4194304) {
        phase_ -= 4194304;
        double sl = acc_l_ / acc_n_, sr = acc_r_ / acc_n_;
        acc_l_ = acc_r_ = 0; acc_n_ = 0;
        // DC-blocking high-pass (like the hardware's output capacitor)
        const double k = 0.999;
        double ol = sl - hp_l_, orr = sr - hp_r_;
        hp_l_ = sl - ol * k; hp_r_ = sr - orr * k;
        auto clamp16 = [](double x) { x *= 4096; return (int16_t)std::max(-32768.0, std::min(32767.0, x)); };
        out_.push_back(clamp16(ol)); out_.push_back(clamp16(orr));
    }
}

template <class T> static void put(std::vector<uint8_t>& o, const T& v) {
    const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T));
}
template <class T> static bool get(const uint8_t*& p, const uint8_t* e, T& v) {
    if ((size_t)(e - p) < sizeof(T)) return false; memcpy(&v, p, sizeof(T)); p += sizeof(T); return true;
}

void APU::serialize(std::vector<uint8_t>& o) const {
    put(o, cgb_); put(o, power_); put(o, fs_step_); put(o, regs_); put(o, sq_); put(o, wave_); put(o, noise_);
    put(o, wave_ram_); put(o, nr50_); put(o, nr51_);
}
bool APU::deserialize(const uint8_t*& p, const uint8_t* e) {
    return get(p, e, cgb_) && get(p, e, power_) && get(p, e, fs_step_) && get(p, e, regs_) && get(p, e, sq_) &&
           get(p, e, wave_) && get(p, e, noise_) && get(p, e, wave_ram_) && get(p, e, nr50_) && get(p, e, nr51_);
}

} // namespace gb
