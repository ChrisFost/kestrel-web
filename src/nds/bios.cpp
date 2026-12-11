// BIOS call replacements (high-level) for both DS CPUs, written from GBATEK's "BIOS Functions" lists.
// No BIOS dump is needed.
#include <cstdlib>
#include "nds.h"
#include <cmath>
#include <vector>

namespace nds {

uint16_t crc16(uint16_t crc, const uint8_t* p, size_t n);

void NDS::swi(Cpu& c, uint32_t n) {
    bool a9 = c.v5;
    auto R8 = [&](uint32_t a) -> uint8_t { return a9 ? a9_read8(a) : a7_read8(a); };
    auto R16 = [&](uint32_t a) -> uint16_t { return a9 ? a9_read16(a) : a7_read16(a); };
    auto R32 = [&](uint32_t a) -> uint32_t { return a9 ? a9_read32(a) : a7_read32(a); };
    auto W8 = [&](uint32_t a, uint8_t v) { if (a9) a9_write8(a, v); else a7_write8(a, v); };
    auto W16 = [&](uint32_t a, uint16_t v) { if (a9) a9_write16(a, v); else a7_write16(a, v); };
    auto W32 = [&](uint32_t a, uint32_t v) { if (a9) a9_write32(a, v); else a7_write32(a, v); };
    uint32_t* r = c.r;
    c.cycles += 20;
    switch (n) {
    case 0x00: // SoftReset: not used by games in practice
        break;
    case 0x03: c.cycles += (int)std::min<uint32_t>(r[0], 1u << 24) * 4; break; // WaitByLoop
    case 0x04: case 0x05: { // IntrWait / VBlankIntrWait
        if (n == 5) { r[0] = 1; r[1] = 1; }
        uint32_t flag_addr = a9 ? dtcm_base_ + 0x3FF8 : 0x0380FFF8;
        uint32_t mask = r[1];
        uint32_t flags = R32(flag_addr);
        if (!c.intrwait && r[0]) { flags &= ~mask; W32(flag_addr, flags); }
        (a9 ? irq9_ : irq7_).ime = 1;
        if (flags & mask) { W32(flag_addr, flags & ~mask); c.intrwait = false; break; }
        c.intrwait = true;
        c.halted = true;
        c.branch_to(c.cur_pc()); // run this call again after the interrupt handler returns
        break;
    }
    case 0x06: c.halted = true; break; // Halt
    case 0x07: if (!a9) c.halted = true; break; // Sleep (ARM7)
    case 0x08: // ARM7 SoundBias / ARM9 nothing
        if (!a9) spu_.bias = r[0] ? 0x200 : 0;
        break;
    case 0x09: { // Div
        int32_t num = (int32_t)r[0], den = (int32_t)r[1];
        if (den == 0) { r[0] = num < 0 ? (uint32_t)-1 : 1; r[1] = (uint32_t)num; r[3] = 1; break; }
        if (num == INT32_MIN && den == -1) { r[0] = (uint32_t)INT32_MIN; r[1] = 0; r[3] = (uint32_t)INT32_MIN; break; }
        int32_t q = num / den, rm = num % den;
        r[0] = (uint32_t)q; r[1] = (uint32_t)rm; r[3] = (uint32_t)(q < 0 ? -q : q);
        break;
    }
    case 0x0B: { // CpuSet
        uint32_t src = r[0], dst = r[1], ctl = r[2];
        uint32_t cnt = ctl & 0x1FFFFF; bool fill = ctl & (1 << 24), w32 = ctl & (1 << 26);
        if (w32) {
            src &= ~3u; dst &= ~3u; uint32_t v = R32(src);
            for (uint32_t i = 0; i < cnt; i++) { if (!fill) v = R32(src + i * 4); W32(dst + i * 4, v); }
        } else {
            src &= ~1u; dst &= ~1u; uint16_t v = R16(src);
            for (uint32_t i = 0; i < cnt; i++) { if (!fill) v = R16(src + i * 2); W16(dst + i * 2, v); }
        }
        c.cycles += cnt * 2;
        break;
    }
    case 0x0C: { // CpuFastSet
        uint32_t src = r[0] & ~3u, dst = r[1] & ~3u, ctl = r[2];
        uint32_t cnt = ((ctl & 0x1FFFFF) + 7) & ~7u; bool fill = ctl & (1 << 24);
        uint32_t v = R32(src);
        for (uint32_t i = 0; i < cnt; i++) { if (!fill) v = R32(src + i * 4); W32(dst + i * 4, v); }
        c.cycles += cnt;
        break;
    }
    case 0x0D: { // Sqrt
        uint32_t v = r[0], res = 0, bit = 1u << 30;
        while (bit > v) bit >>= 2;
        while (bit) { if (v >= res + bit) { v -= res + bit; res = (res >> 1) + bit; } else res >>= 1; bit >>= 2; }
        r[0] = res;
        break;
    }
    case 0x0E: { // GetCRC16
        uint16_t crc = (uint16_t)r[0]; uint32_t a = r[1], len = r[2];
        std::vector<uint8_t> buf(len);
        for (uint32_t i = 0; i < len; i++) buf[i] = R8(a + i);
        r[0] = crc16(crc, buf.data(), len);
        r[3] = 0;
        break;
    }
    case 0x0F: r[0] = 0; break; // IsDebugger
    case 0x10: { // BitUnPack
        uint32_t s = r[0], d = r[1], info = r[2];
        uint32_t len = R16(info); int sw = R8(info + 2), dw = R8(info + 3);
        uint32_t ofs = R32(info + 4); bool zero = ofs >> 31; ofs &= 0x7FFFFFFF;
        if (!sw || !dw || sw > 8 || dw > 32) break;
        uint32_t out = 0; int outbits = 0;
        for (uint32_t i = 0; i < len; i++) {
            uint8_t b = R8(s + i);
            for (int bit = 0; bit < 8; bit += sw) {
                uint32_t v = (b >> bit) & ((1u << sw) - 1);
                if (v || zero) v += ofs;
                out |= (dw == 32 ? v : (v & ((1u << dw) - 1))) << outbits;
                outbits += dw;
                if (outbits >= 32) { W32(d, out); d += 4; out = 0; outbits = 0; }
            }
        }
        break;
    }
    case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x18: {
        // decompressors. The "callback" variants (12h, 13h, 15h) read the source through game callbacks;
        // here they read the source from memory directly, which is what the common callbacks do.
        uint32_t s = r[0], d = r[1];
        uint32_t hdr = R32(s);
        uint32_t size = hdr >> 8;
        if (size > 0x400000) break;
        std::vector<uint8_t> out; out.reserve(size + 4);
        bool vram = (n == 0x12 || n == 0x15);
        if (n == 0x11 || n == 0x12) {
            uint32_t p = s + 4;
            while (out.size() < size) {
                uint8_t flags = R8(p++);
                for (int i = 0; i < 8 && out.size() < size; i++, flags <<= 1) {
                    if (flags & 0x80) {
                        uint8_t b1 = R8(p++), b2 = R8(p++);
                        int len = (b1 >> 4) + 3, disp = ((b1 & 15) << 8 | b2) + 1;
                        for (int k = 0; k < len && out.size() < size; k++) out.push_back(disp <= (int)out.size() ? out[out.size() - disp] : 0);
                    } else out.push_back(R8(p++));
                }
            }
        } else if (n == 0x13) {
            int bits = hdr & 15; if (bits != 4 && bits != 8) bits = 8;
            uint32_t tree = s + 4, root = tree + 1;
            uint32_t stream = tree + (R8(tree) + 1) * 2;
            uint32_t word = 0; int wbits = 0; uint32_t outw = 0; int outbits = 0;
            uint32_t node = root; uint8_t nv = R8(node);
            while (out.size() < size) {
                if (!wbits) { word = R32(stream); stream += 4; wbits = 32; }
                int bit = (word >> 31) & 1; word <<= 1; wbits--;
                uint32_t next = (node & ~1u) + (nv & 0x3F) * 2 + 2 + bit;
                bool leaf = bit ? (nv & 0x40) : (nv & 0x80);
                if (leaf) {
                    uint32_t val = R8(next) & ((1u << bits) - 1);
                    outw |= val << outbits; outbits += bits;
                    if (outbits == 32) { for (int k = 0; k < 4; k++) out.push_back((outw >> (8 * k)) & 0xFF); outw = 0; outbits = 0; }
                    node = root; nv = R8(node);
                } else { node = next; nv = R8(node); }
            }
            for (size_t i = 0; i + 3 < out.size(); i += 4) W32(d + i, out[i] | out[i + 1] << 8 | out[i + 2] << 16 | (uint32_t)out[i + 3] << 24);
            break;
        } else if (n == 0x14 || n == 0x15) {
            uint32_t p = s + 4;
            while (out.size() < size) {
                uint8_t f = R8(p++);
                if (f & 0x80) { int len = (f & 0x7F) + 3; uint8_t b = R8(p++); for (int k = 0; k < len && out.size() < size; k++) out.push_back(b); }
                else { int len = (f & 0x7F) + 1; for (int k = 0; k < len && out.size() < size; k++) out.push_back(R8(p++)); }
            }
        } else if (n == 0x16) {
            uint8_t acc = 0; for (uint32_t i = 0; i < size; i++) { acc += R8(s + 4 + i); out.push_back(acc); }
        } else {
            uint16_t acc = 0; for (uint32_t i = 0; i + 1 < size; i += 2) { acc += R16(s + 4 + i); out.push_back(acc & 0xFF); out.push_back(acc >> 8); }
            for (size_t i = 0; i + 1 < out.size(); i += 2) W16(d + i, out[i] | out[i + 1] << 8);
            break;
        }
        if (vram) { if (out.size() & 1) out.push_back(0); for (size_t i = 0; i < out.size(); i += 2) W16(d + i, out[i] | out[i + 1] << 8); }
        else for (size_t i = 0; i < out.size(); i++) W8(d + i, out[i]);
        c.cycles += (int)out.size();
        break;
    }
    case 0x1A: if (!a9) r[0] = (uint32_t)(int32_t)std::lround(std::sin((r[0] & 63) * M_PI / 128.0) * 32768.0); break; // GetSineTable
    case 0x1B: if (!a9) r[0] = (uint32_t)std::lround((std::pow(2.0, (r[0] % 768) / 768.0) - 1.0) * 65536.0) & 0xFFFF; break; // GetPitchTable
    case 0x1C: if (!a9) { int i = (int)std::min<uint32_t>(r[0], 723); int db = i - 723; double m = db < -480 ? 16 : db < -240 ? 4 : db < -120 ? 2 : 1;
                 r[0] = (uint32_t)std::min(127L, std::lround(127.0 * m * std::pow(10.0, db / 200.0))); } break; // GetVolumeTable
    case 0x1F: if (!a9) postflg7_ = r[0] & 1; break;
    default: break;
    }
}

} // namespace nds
