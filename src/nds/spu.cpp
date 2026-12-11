// DS sound: 16 channels (PCM8, PCM16, IMA-ADPCM, square waves on 8-13, noise on 14-15), panning, master
// volume. Mixed straight to the host sample rate. From GBATEK "DS Sound".
#include <cstdlib>
#include "nds.h"
#include <algorithm>
#include <cstring>

namespace nds {

static const int kIndexTab[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
static const uint16_t kStepTab[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411,
    1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
    10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

void Spu::reset() {
    for (auto& c : ch) c = Ch();
    soundcnt = 0; bias = 0x200; capcnt[0] = capcnt[1] = 0; capdad[0] = capdad[1] = 0; caplen[0] = caplen[1] = 0;
    phase = 0; acc_n = 0; acc_l = acc_r = 0; out.clear();
}

uint8_t Spu::read8(uint32_t a) {
    uint32_t o = a & 0xFFF;
    if (o >= 0x400 && o < 0x500) {
        int i = (o - 0x400) >> 4, r = o & 15;
        const Ch& c = ch[i];
        if (r < 4) { uint32_t v = c.cnt & ~0x80000000u; if (c.on) v |= 0x80000000u; return (v >> (r * 8)) & 0xFF; }
        return 0; // other channel registers are write-only
    }
    switch (o) {
    case 0x500: return soundcnt & 0xFF; case 0x501: return soundcnt >> 8;
    case 0x504: return bias & 0xFF; case 0x505: return bias >> 8;
    case 0x508: return capcnt[0]; case 0x509: return capcnt[1];
    default: return 0;
    }
}

void Spu::write8(uint32_t a, uint8_t v) {
    uint32_t o = a & 0xFFF;
    if (o >= 0x400 && o < 0x500) {
        int i = (o - 0x400) >> 4, r = o & 15;
        Ch& c = ch[i];
        auto set32 = [&](uint32_t& x, int byte) { x = (x & ~(0xFFu << (byte * 8))) | ((uint32_t)v << (byte * 8)); };
        auto set16 = [&](uint16_t& x, int byte) { x = byte ? (uint16_t)((x & 0xFF) | v << 8) : (uint16_t)((x & 0xFF00) | v); };
        if (r < 4) {
            bool was = c.cnt & 0x80000000u;
            set32(c.cnt, r);
            if (r == 3) {
                if (!was && (v & 0x80)) start(i);
                else if (!(v & 0x80)) c.on = false;
            }
        } else if (r < 8) { set32(c.src, r - 4); c.src &= 0x07FFFFFC; }
        else if (r < 10) set16(c.tmr, r - 8);
        else if (r < 12) set16(c.pnt, r - 10);
        else { set32(c.len, r - 12); c.len &= 0x3FFFFF; }
        return;
    }
    switch (o) {
    case 0x500: soundcnt = (uint16_t)((soundcnt & 0xFF00) | v); break;
    case 0x501: soundcnt = (uint16_t)((soundcnt & 0x00FF) | v << 8); break;
    case 0x504: bias = (uint16_t)((bias & 0x300) | v); break;
    case 0x505: bias = (uint16_t)((bias & 0xFF) | (v & 3) << 8); break;
    case 0x508: case 0x509: capcnt[o - 0x508] = v & 0x8F; break;
    default:
        if (o >= 0x510 && o < 0x520) {
            int k = (o - 0x510) >> 3, r = o & 7;
            if (r < 4) capdad[k] = (capdad[k] & ~(0xFFu << (r * 8))) | ((uint32_t)v << (r * 8));
            else if (r < 6) caplen[k] = (uint16_t)(r == 4 ? (caplen[k] & 0xFF00) | v : (caplen[k] & 0xFF) | v << 8);
        }
        break;
    }
}

void Spu::start(int i) {
    Ch& c = ch[i];
    c.on = true; c.pos = 0; c.timer = 0; c.psg_pos = 0; c.lfsr = 0x7FFF; c.sample = 0;
    int fmt = (c.cnt >> 29) & 3;
    if (fmt == 2) {
        uint32_t h = sys->a7_read32(c.src);
        c.adpcm_val = (int16_t)(h & 0xFFFF); c.adpcm_idx = std::min<int>((h >> 16) & 0x7F, 88);
        c.adpcm_val_l = c.adpcm_val; c.adpcm_idx_l = c.adpcm_idx;
        c.pos = 4 * 2; // in nibbles, after the header
        c.sample = (int16_t)c.adpcm_val;
    }
}

int16_t Spu::next_sample(int i) {
    Ch& c = ch[i];
    int fmt = (c.cnt >> 29) & 3;
    if (fmt == 3) {
        if (i >= 8 && i <= 13) { int duty = (c.cnt >> 24) & 7; c.psg_pos = (c.psg_pos + 1) & 7; return c.psg_pos <= duty ? -0x7FFF : 0x7FFF; }
        if (i >= 14) { bool b = c.lfsr & 1; c.lfsr >>= 1; if (b) c.lfsr ^= 0x6000; return b ? -0x7FFF : 0x7FFF; }
        return 0;
    }
    uint32_t loop_bytes = (uint32_t)c.pnt * 4, total = loop_bytes + c.len * 4;
    int rep = (c.cnt >> 27) & 3;
    auto at_end = [&](uint32_t bytepos) -> bool {
        if (bytepos < total) return false;
        if (rep == 1) return false; // handled by caller (loop)
        c.on = false; c.cnt &= ~0x80000000u; return true;
    };
    if (fmt == 0) {
        if (c.pos >= total) { if (rep == 1 && c.len) c.pos = loop_bytes; else { at_end(c.pos); return 0; } }
        int16_t s = (int16_t)((int8_t)sys->a7_read8(c.src + c.pos) << 8); c.pos++; return s;
    }
    if (fmt == 1) {
        if (c.pos >= total) { if (rep == 1 && c.len) c.pos = loop_bytes; else { at_end(c.pos); return 0; } }
        int16_t s = (int16_t)sys->a7_read16(c.src + c.pos); c.pos += 2; return s;
    }
    // ADPCM: pos counts nibbles
    if (c.pos >= total * 2) {
        if (rep == 1 && c.len) { c.pos = loop_bytes * 2; c.adpcm_val = c.adpcm_val_l; c.adpcm_idx = c.adpcm_idx_l; }
        else { c.on = false; c.cnt &= ~0x80000000u; return 0; }
    }
    if (c.pos == loop_bytes * 2 && loop_bytes >= 4) { c.adpcm_val_l = c.adpcm_val; c.adpcm_idx_l = c.adpcm_idx; }
    uint8_t b = sys->a7_read8(c.src + (c.pos >> 1));
    int n = (c.pos & 1) ? b >> 4 : b & 15;
    int step = kStepTab[c.adpcm_idx];
    int diff = step >> 3;
    if (n & 1) diff += step >> 2; if (n & 2) diff += step >> 1; if (n & 4) diff += step;
    if (n & 8) c.adpcm_val = std::max(-0x7FFF, c.adpcm_val - diff); else c.adpcm_val = std::min(0x7FFF, c.adpcm_val + diff);
    c.adpcm_idx = std::clamp(c.adpcm_idx + kIndexTab[n & 7], 0, 88);
    c.pos++;
    return (int16_t)c.adpcm_val;
}

void Spu::run(int cycles) {
    // advance channels and resample to the host rate (system clock 33513982 Hz)
    const int64_t kClock = 33513982;
    phase += (int64_t)cycles * sample_rate;
    // channel timers: one sample every 2*(0x10000 - tmr) system cycles
    for (int i = 0; i < 16; i++) {
        Ch& c = ch[i];
        if (!c.on) continue;
        int period = 2 * (0x10000 - c.tmr);
        if (period <= 0) period = 2;
        c.timer += cycles;
        while (c.timer >= period && c.on) { c.timer -= period; c.sample = next_sample(i); }
    }
    while (phase >= kClock) {
        phase -= kClock;
        int64_t l = 0, r = 0;
        if (soundcnt & 0x8000) {
            for (int i = 0; i < 16; i++) {
                Ch& c = ch[i];
                if (!c.on) continue;
                int vol = c.cnt & 0x7F; static const int sh[4] = {0, 1, 2, 4};
                int64_t s = ((int64_t)c.sample * vol) >> (7 + sh[(c.cnt >> 8) & 3]);
                int pan = (c.cnt >> 16) & 0x7F;
                l += s * (128 - pan) >> 7; r += s * pan >> 7;
            }
            int mv = soundcnt & 0x7F;
            l = (l * mv) >> 8; r = (r * mv) >> 8;
        }
        out.push_back((int16_t)std::clamp<int64_t>(l, -32768, 32767));
        out.push_back((int16_t)std::clamp<int64_t>(r, -32768, 32767));
        if (out.size() > 48000 * 2) out.erase(out.begin(), out.begin() + 24000);
    }
}

} // namespace nds
