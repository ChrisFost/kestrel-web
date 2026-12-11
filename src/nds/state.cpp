// DS save states and Action Replay DS cheat codes (code types from GBATEK "DS Cheat Codes").
#include <cstdlib>
#include "nds.h"
#include <cctype>
#include <cstring>

namespace nds {

template <class T> static void put(std::vector<uint8_t>& o, const T& v) { const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T)); }
template <class T> static bool get(const uint8_t*& p, const uint8_t* e, T& v) { if (e - p < (long)sizeof(T)) return false; std::memcpy(&v, p, sizeof(T)); p += sizeof(T); return true; }
static void putv(std::vector<uint8_t>& o, const std::vector<uint8_t>& v) { put(o, (uint32_t)v.size()); o.insert(o.end(), v.begin(), v.end()); }
static bool getv(const uint8_t*& p, const uint8_t* e, std::vector<uint8_t>& v) {
    uint32_t n; if (!get(p, e, n) || (size_t)(e - p) < n) return false;
    v.assign(p, p + n); p += n; return true;
}
static void putw(std::vector<uint8_t>& o, const std::vector<uint32_t>& v) { put(o, (uint32_t)v.size()); for (auto x : v) put(o, x); }
static bool getw(const uint8_t*& p, const uint8_t* e, std::vector<uint32_t>& v) {
    uint32_t n; if (!get(p, e, n) || n > 64) return false; v.resize(n);
    for (auto& x : v) if (!get(p, e, x)) return false; return true;
}

static const uint32_t kMagic = 0x5344534B; // "KSDS"
static const uint32_t kVersion = 1;

std::vector<uint8_t> NDS::save_state() const {
    std::vector<uint8_t> o; o.reserve(8 << 20);
    put(o, kMagic); put(o, kVersion);
    c9_.save(o); c7_.save(o);
    putv(o, main_); putv(o, wram_); putv(o, wram7_); putv(o, itcm_); putv(o, dtcm_);
    for (auto& v : vram_) putv(o, v);
    putv(o, pal_); putv(o, oam_);
    put(o, vramcnt_); put(o, wramcnt_);
    put(o, cp15_ctrl_); put(o, dtcm_reg_); put(o, itcm_reg_); put(o, cp15_misc_);
    put(o, irq9_); put(o, irq7_);
    put(o, dispstat_); put(o, powcnt1_); put(o, powcnt2_); put(o, exmemcnt_); put(o, exmem7_); put(o, keycnt_);
    put(o, postflg9_); put(o, postflg7_); put(o, haltcnt_); put(o, rcnt_);
    put(o, divcnt_); put(o, div_num_); put(o, div_den_); put(o, div_res_); put(o, div_rem_);
    put(o, sqrtcnt_); put(o, sqrt_param_); put(o, sqrt_res_);
    put(o, ipcsync9_); put(o, ipcsync7_); put(o, fifocnt9_); put(o, fifocnt7_);
    putw(o, fifo9to7_); putw(o, fifo7to9_); put(o, fifo_last9_); put(o, fifo_last7_);
    put(o, tm_); put(o, dma_); put(o, dmafill_);
    put(o, romctrl_); put(o, auxspicnt_); put(o, cart_cmd_); put(o, cart_addr_); put(o, cart_left_); put(o, cart_cmd_type_);
    put(o, aux_data_); put(o, aux_state_); put(o, aux_cmd_); put(o, aux_addr_); put(o, aux_count_); put(o, aux_wel_);
    putv(o, save_);
    put(o, spicnt_); put(o, spi_data_); put(o, spi_dev_); putv(o, firmware_);
    put(o, fw_state_); put(o, fw_cmd_); put(o, fw_addr_); put(o, fw_wel_); put(o, tsc_ctrl_); put(o, tsc_val_); put(o, tsc_byte_);
    put(o, pm_state_); put(o, pm_reg_); put(o, pm_regs_);
    put(o, rtc_reg_); put(o, rtc_bit_); put(o, rtc_byte_); put(o, rtc_state_); put(o, rtc_cmd_); put(o, rtc_idx_); put(o, rtc_buf_);
    put(o, rtc_stat1_); put(o, rtc_stat2_); put(o, rtc_offset_); put(o, rtc_out_);
    put(o, line_); put(o, now_); put(o, dispcapcnt_); put(o, capturing_);
    for (auto& e : eng_) { put(o, e.io); put(o, e.bgx); put(o, e.bgy); }
    gpu3d_.save(o);
    put(o, spu_.ch); put(o, spu_.soundcnt); put(o, spu_.bias); put(o, spu_.capcnt); put(o, spu_.capdad); put(o, spu_.caplen);
    put(o, frames);
    wifi_.save(o);
    return o;
}

bool NDS::load_state(const std::vector<uint8_t>& s) {
    const uint8_t* p = s.data(); const uint8_t* e = p + s.size();
    uint32_t magic, ver;
    if (!get(p, e, magic) || magic != kMagic || !get(p, e, ver) || ver != kVersion) return false;
    auto backup = save_state(); // restore this if the state turns out to be damaged
    bool ok = c9_.load(p, e) && c7_.load(p, e) &&
        getv(p, e, main_) && getv(p, e, wram_) && getv(p, e, wram7_) && getv(p, e, itcm_) && getv(p, e, dtcm_);
    for (auto& v : vram_) ok = ok && getv(p, e, v);
    ok = ok && getv(p, e, pal_) && getv(p, e, oam_) && get(p, e, vramcnt_) && get(p, e, wramcnt_) &&
        get(p, e, cp15_ctrl_) && get(p, e, dtcm_reg_) && get(p, e, itcm_reg_) && get(p, e, cp15_misc_) &&
        get(p, e, irq9_) && get(p, e, irq7_) &&
        get(p, e, dispstat_) && get(p, e, powcnt1_) && get(p, e, powcnt2_) && get(p, e, exmemcnt_) && get(p, e, exmem7_) && get(p, e, keycnt_) &&
        get(p, e, postflg9_) && get(p, e, postflg7_) && get(p, e, haltcnt_) && get(p, e, rcnt_) &&
        get(p, e, divcnt_) && get(p, e, div_num_) && get(p, e, div_den_) && get(p, e, div_res_) && get(p, e, div_rem_) &&
        get(p, e, sqrtcnt_) && get(p, e, sqrt_param_) && get(p, e, sqrt_res_) &&
        get(p, e, ipcsync9_) && get(p, e, ipcsync7_) && get(p, e, fifocnt9_) && get(p, e, fifocnt7_) &&
        getw(p, e, fifo9to7_) && getw(p, e, fifo7to9_) && get(p, e, fifo_last9_) && get(p, e, fifo_last7_) &&
        get(p, e, tm_) && get(p, e, dma_) && get(p, e, dmafill_) &&
        get(p, e, romctrl_) && get(p, e, auxspicnt_) && get(p, e, cart_cmd_) && get(p, e, cart_addr_) && get(p, e, cart_left_) && get(p, e, cart_cmd_type_) &&
        get(p, e, aux_data_) && get(p, e, aux_state_) && get(p, e, aux_cmd_) && get(p, e, aux_addr_) && get(p, e, aux_count_) && get(p, e, aux_wel_) &&
        getv(p, e, save_) &&
        get(p, e, spicnt_) && get(p, e, spi_data_) && get(p, e, spi_dev_) && getv(p, e, firmware_) &&
        get(p, e, fw_state_) && get(p, e, fw_cmd_) && get(p, e, fw_addr_) && get(p, e, fw_wel_) && get(p, e, tsc_ctrl_) && get(p, e, tsc_val_) && get(p, e, tsc_byte_) &&
        get(p, e, pm_state_) && get(p, e, pm_reg_) && get(p, e, pm_regs_) &&
        get(p, e, rtc_reg_) && get(p, e, rtc_bit_) && get(p, e, rtc_byte_) && get(p, e, rtc_state_) && get(p, e, rtc_cmd_) && get(p, e, rtc_idx_) && get(p, e, rtc_buf_) &&
        get(p, e, rtc_stat1_) && get(p, e, rtc_stat2_) && get(p, e, rtc_offset_) && get(p, e, rtc_out_) &&
        get(p, e, line_) && get(p, e, now_) && get(p, e, dispcapcnt_) && get(p, e, capturing_);
    for (auto& g : eng_) ok = ok && get(p, e, g.io) && get(p, e, g.bgx) && get(p, e, g.bgy);
    ok = ok && gpu3d_.load(p, e) &&
        get(p, e, spu_.ch) && get(p, e, spu_.soundcnt) && get(p, e, spu_.bias) && get(p, e, spu_.capcnt) && get(p, e, spu_.capdad) && get(p, e, spu_.caplen) &&
        get(p, e, frames);
    if (ok && p < e) ok = wifi_.load(p, e); // states from before wireless have no wifi block
    bool sizes_ok = ok && main_.size() == (4u << 20) && wram_.size() == (32u << 10) && wram7_.size() == (64u << 10) && pal_.size() == 2048 && oam_.size() == 2048;
    for (int i = 0; i < 9 && sizes_ok; i++) sizes_ok = vram_[i].size() == kVramSize[i];
    if (!sizes_ok) { const uint8_t* q = backup.data(); (void)q; load_state(backup); return false; }
    cp15_update(); vram_remap();
    ev_ = 0; ev_time_ = now_; frame_start_ = now_;  // states are taken between frames
    save_dirty = true;
    return true;
}

// ---------------------------------------------------------------- Action Replay DS

bool NDS::add_cheat_code(const std::string& code, std::string* err) {
    std::vector<uint32_t> w;
    std::string hex;
    for (char ch : code) if (isxdigit((unsigned char)ch)) hex += ch;
    // raw "AAAAAAAA:VVVVVVVV" (32-bit write)
    if (code.find(':') != std::string::npos && hex.size() <= 16) {
        auto colon = code.find(':');
        uint32_t a = (uint32_t)strtoul(code.substr(0, colon).c_str(), nullptr, 16);
        std::string vs = code.substr(colon + 1);
        uint32_t v = (uint32_t)strtoul(vs.c_str(), nullptr, 16);
        size_t digits = 0; for (char ch : vs) if (isxdigit((unsigned char)ch)) digits++;
        uint32_t type = digits <= 2 ? 0x20000000 : digits <= 4 ? 0x10000000 : 0;
        w = {type | (a & 0x0FFFFFFF), v};
        cheats_.push_back({w});
        return true;
    }
    if (hex.empty() || hex.size() % 16) { if (err) *err = "Action Replay DS codes are pairs of 8-digit numbers"; return false; }
    for (size_t i = 0; i < hex.size(); i += 8) w.push_back((uint32_t)strtoul(hex.substr(i, 8).c_str(), nullptr, 16));
    cheats_.push_back({w});
    return true;
}

void NDS::run_cheats() {
    for (auto& ch : cheats_) {
        const std::vector<uint32_t>& c = ch.words;
        uint32_t offset = 0, data = 0;
        int skip_depth = 0, depth = 0;            // nested conditions; skip while a false one is open
        size_t loop_start = 0; uint32_t loop_count = 0; bool in_loop = false;
        for (size_t i = 0; i + 1 < c.size(); i += 2) {
            uint32_t a = c[i], v = c[i + 1];
            uint32_t t = a >> 28;
            uint32_t addr = a & 0x0FFFFFFF;
            if (skip_depth) {
                if (t >= 3 && t <= 0xA) { depth++; skip_depth++; }
                else if (a >> 24 == 0xD0) { skip_depth--; depth--; }
                else if (a >> 24 == 0xD1 || a >> 24 == 0xD2) { skip_depth = 0; depth = 0; }
                else if (t == 0xE) i += ((v + 7) / 8) * 2;
                continue;
            }
            switch (t) {
            case 0x0: a9_write32(addr + offset, v); break;
            case 0x1: a9_write16(addr + offset, (uint16_t)v); break;
            case 0x2: a9_write8(addr + offset, (uint8_t)v); break;
            case 0x3: case 0x4: case 0x5: case 0x6: {
                uint32_t m = a9_read32((addr ? addr : offset));
                bool ok = t == 3 ? v > m : t == 4 ? v < m : t == 5 ? v == m : v != m;
                depth++; if (!ok) skip_depth = 1;
                break;
            }
            case 0x7: case 0x8: case 0x9: case 0xA: {
                uint16_t m = (uint16_t)(a9_read16((addr ? addr : offset)) & ~(v >> 16)); uint16_t y = v & 0xFFFF;
                bool ok = t == 7 ? y > m : t == 8 ? y < m : t == 9 ? y == m : y != m;
                depth++; if (!ok) skip_depth = 1;
                break;
            }
            case 0xB: offset = a9_read32(addr + offset); break;
            case 0xC: if ((a >> 24) == 0xC0) { loop_start = i; loop_count = v; in_loop = true; } break;
            case 0xD:
                switch (a >> 24) {
                case 0xD0: if (depth) depth--; break;
                case 0xD1: if (in_loop && loop_count) { loop_count--; i = loop_start; } else in_loop = false; break;
                case 0xD2: if (in_loop && loop_count) { loop_count--; i = loop_start; } else { in_loop = false; offset = 0; data = 0; depth = 0; } break;
                case 0xD3: offset = v; break;
                case 0xD4: data += v; break;
                case 0xD5: data = v; break;
                case 0xD6: a9_write32(v + offset, data); offset += 4; break;
                case 0xD7: a9_write16(v + offset, (uint16_t)data); offset += 2; break;
                case 0xD8: a9_write8(v + offset, (uint8_t)data); offset += 1; break;
                case 0xD9: data = a9_read32(v + offset); break;
                case 0xDA: data = a9_read16(v + offset); break;
                case 0xDB: data = a9_read8(v + offset); break;
                case 0xDC: offset += v; break;
                default: break;
                }
                break;
            case 0xE: { // patch: v bytes follow
                uint32_t n = v; size_t j = i + 2;
                for (uint32_t k = 0; k < n; k++) {
                    size_t wi = j + k / 4; if (wi >= c.size()) break;
                    a9_write8(addr + offset + k, (uint8_t)(c[wi] >> ((k & 3) * 8)));
                }
                i += ((n + 7) / 8) * 2;
                break;
            }
            case 0xF: for (uint32_t k = 0; k < v; k++) a9_write8(addr + k, a9_read8(offset + k)); break;
            default: break;
            }
        }
    }
}

} // namespace nds
