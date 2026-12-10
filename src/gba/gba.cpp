// GBA system: memory map, I/O registers, timers, DMA, cartridge saves, GPIO RTC and the
// built-in BIOS replacement (high-level SWI emulation). Written from GBATEK descriptions.
#include "gba.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace gba {

enum { MODE_USR = 0x10, MODE_IRQ = 0x12, MODE_SVC = 0x13, MODE_SYS = 0x1F };

static constexpr int kCyclesPerLine = 1232, kLines = 228, kCyclesPerFrame = kCyclesPerLine * kLines;

GBA::GBA() {
    ewram_.assign(0x40000, 0); iwram_.assign(0x8000, 0); vram_.assign(0x18000, 0);
    pal_.assign(0x400, 0); oam_.assign(0x400, 0);
    back_.assign(kWidth * kHeight, 0xFF000000); front_ = back_;
}

static bool rom_has(const std::vector<uint8_t>& rom, const char* s) {
    size_t n = strlen(s);
    if (rom.size() < n) return false;
    for (size_t i = 0; i + n <= rom.size(); i += 4)  // library ID strings are word aligned
        if (memcmp(&rom[i], s, n) == 0) return true;
    return false;
}

// Small ARM program used when no BIOS dump is supplied: the IRQ dispatcher at 0x18 that
// calls the handler pointer stored at 0x03007FFC (as games expect), plus a reset branch.
static void build_hle_bios(std::vector<uint8_t>& b) {
    b.assign(0x4000, 0);
    auto put = [&](uint32_t a, uint32_t op) { for (int i = 0; i < 4; i++) b[a + i] = (op >> (8 * i)) & 0xFF; };
    put(0x00, 0xEA000000 | ((0x100 - 8) >> 2)); // b 0x100 (unused: HLE boots straight to ROM)
    put(0x18, 0xE92D500F); // stmfd sp!,{r0-r3,r12,lr}
    put(0x1C, 0xE3A00301); // mov r0,#0x04000000
    put(0x20, 0xE28FE000); // add lr,pc,#0
    put(0x24, 0xE510F004); // ldr pc,[r0,#-4]
    put(0x28, 0xE8BD500F); // ldmfd sp!,{r0-r3,r12,lr}
    put(0x2C, 0xE25EF004); // subs pc,lr,#4
    put(0x34, 0xE55EC002); // value real hardware leaves on the bus after an IRQ returns
    put(0x100, 0xEAFFFFFE); // b .
}

bool GBA::load(std::vector<uint8_t> rom, const std::vector<uint8_t>* bios, std::string* err) {
    if (rom.size() < 0xC0) { if (err) *err = "file too small to be a GBA ROM"; return false; }
    if (rom.size() > 0x2000000) rom.resize(0x2000000);
    rom_ = std::move(rom);
    if (bios && bios->size() == 0x4000) { bios_ = *bios; real_bios_ = true; }
    else { build_hle_bios(bios_); real_bios_ = false; }
    save_type_ = SaveType::None;
    if (rom_has(rom_, "EEPROM_V")) save_type_ = SaveType::Eeprom;
    else if (rom_has(rom_, "FLASH1M_V")) save_type_ = SaveType::Flash128;
    else if (rom_has(rom_, "FLASH_V") || rom_has(rom_, "FLASH512_V")) save_type_ = SaveType::Flash64;
    else if (rom_has(rom_, "SRAM_V") || rom_has(rom_, "SRAM_F_V")) save_type_ = SaveType::Sram;
    has_rtc_ = rom_has(rom_, "SIIRTC_V");
    if (!has_rtc_ && rom_.size() >= 0xB0) { // Pokémon Ruby/Sapphire/Emerald by game code, in case the string is absent
        std::string code((const char*)&rom_[0xAC], 3);
        if (code == "AXV" || code == "AXP" || code == "BPE") has_rtc_ = true;
    }
    switch (save_type_) {
    case SaveType::Sram: sram_.assign(0x8000, 0xFF); break;
    case SaveType::Flash64: sram_.assign(0x10000, 0xFF); break;
    case SaveType::Flash128: sram_.assign(0x20000, 0xFF); break;
    case SaveType::Eeprom: eeprom_.assign(0x2000, 0xFF); break;
    default: sram_.clear(); break;
    }
    reset();
    return true;
}

std::string GBA::title() const {
    std::string t;
    for (int i = 0xA0; i < 0xAC && i < (int)rom_.size(); i++) { if (!rom_[i]) break; t += (char)rom_[i]; }
    return t;
}

void GBA::reset() {
    memset(r_, 0, sizeof r_); memset(spsr_, 0, sizeof spsr_);
    memset(bank_r13_, 0, sizeof bank_r13_); memset(bank_r14_, 0, sizeof bank_r14_);
    std::fill(ewram_.begin(), ewram_.end(), 0); std::fill(iwram_.begin(), iwram_.end(), 0);
    std::fill(vram_.begin(), vram_.end(), 0); std::fill(pal_.begin(), pal_.end(), 0); std::fill(oam_.begin(), oam_.end(), 0);
    memset(io_, 0, sizeof io_);
    ie_ = if_ = ime_ = 0; halted_ = false; intrwait_active_ = false;
    for (auto& t : tm_) t = Timer{};
    for (auto& d : dma_) d = Dma{};
    line_ = 0; line_cycle_ = 0; bgx_[0] = bgx_[1] = bgy_[0] = bgy_[1] = 0;
    flash_state_ = 0; flash_id_mode_ = false; flash_bank_ = 0; flash_cmd_ = 0;
    ee_in_.clear(); ee_out_.clear(); ee_out_pos_ = 0;
    gpio_data_ = gpio_dir_ = gpio_ctrl_ = 0; rtc_state_ = 0;
    set_io16(0x130, 0x3FF);
    set_io16(0x20, 0x100); set_io16(0x26, 0x100); set_io16(0x30, 0x100); set_io16(0x36, 0x100);
    update_waitcnt();
    apu_reset();
    if (real_bios_) {
        cpsr_ = 0xD3; r_[15] = 0 + 8; postflg_ = 0;
    } else {
        // state the BIOS leaves behind when it hands over to the cartridge
        cpsr_ = MODE_SVC | 0xC0;
        r_[13] = 0x03007FE0;
        switch_mode(MODE_IRQ); r_[13] = 0x03007FA0;
        switch_mode(MODE_SYS); r_[13] = 0x03007F00;
        cpsr_ = MODE_SYS;
        r_[15] = 0x08000000 + 8;
        postflg_ = 1;
        set_io16(0x88, 0x200);
        last_bios_op_ = 0xE129F000;
    }
    flushed_ = false;
}

void GBA::set_keys(uint16_t pressed) { keys_ = pressed & 0x3FF; check_keypad_irq(); }

void GBA::check_keypad_irq() {
    uint16_t cnt = io16(0x132);
    if (!(cnt & 0x4000)) return;
    uint16_t sel = cnt & 0x3FF;
    bool hit = (cnt & 0x8000) ? ((keys_ & sel) == sel) : ((keys_ & sel) != 0);
    if (hit && sel) raise_irq(12);
}

// ---------------------------------------------------------------- wait states

void GBA::update_waitcnt() {
    uint16_t w = io16(0x204);
    static const int nt[4] = {4, 3, 2, 8};
    sram_ws_ = 1 + nt[w & 3];
    ws_n_[0] = 1 + nt[(w >> 2) & 3]; ws_s_[0] = 1 + ((w >> 4) & 1 ? 1 : 2);
    ws_n_[1] = 1 + nt[(w >> 5) & 3]; ws_s_[1] = 1 + ((w >> 7) & 1 ? 1 : 4);
    ws_n_[2] = 1 + nt[(w >> 8) & 3]; ws_s_[2] = 1 + ((w >> 10) & 1 ? 1 : 8);
    rom_prefetch_ = (w >> 14) & 1;
}

int GBA::access_cycles(uint32_t a, int width, bool seq) const {
    switch (a >> 24) {
    case 0x02: return width == 4 ? 6 : 3;
    case 0x05: case 0x06: return width == 4 ? 2 : 1;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        int r = ((a >> 24) - 8) >> 1;
        if (seq && rom_prefetch_) return width == 4 ? 2 : 1; // prefetch buffer hides most sequential waits
        int first = seq ? ws_s_[r] : ws_n_[r];
        return width == 4 ? first + ws_s_[r] : first;
    }
    case 0x0E: case 0x0F: return sram_ws_;
    default: return 1;
    }
}

// ---------------------------------------------------------------- memory

uint8_t GBA::read8(uint32_t a) {
    switch (a >> 24) {
    case 0x00:
        if (a < 0x4000) {
            if (cur_pc() < 0x4000) return bios_[a];
            return (last_bios_op_ >> ((a & 3) * 8)) & 0xFF;
        }
        break;
    case 0x02: return ewram_[a & 0x3FFFF];
    case 0x03: return iwram_[a & 0x7FFF];
    case 0x04: return io_read8(a);
    case 0x05: return pal_[a & 0x3FF];
    case 0x06: { uint32_t o = a & 0x1FFFF; if (o >= 0x18000) o -= 0x8000; return vram_[o]; }
    case 0x07: return oam_[a & 0x3FF];
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        if (save_type_ == SaveType::Eeprom && (a >> 24) == 0x0D && (rom_.size() <= 0x1000000 || (a & 0xFFFFFF) >= 0xFFFF00))
            return (uint8_t)eeprom_read();
        if (has_rtc_ && (a & 0x1FFFFFF) >= 0xC4 && (a & 0x1FFFFFF) < 0xCA && (gpio_ctrl_ & 1)) return gpio_read(a & 0x1FFFFFF);
        uint32_t o = a & 0x1FFFFFF;
        if (o < rom_.size()) return rom_[o];
        uint16_t v = (uint16_t)(o >> 1);
        return (o & 1) ? v >> 8 : v & 0xFF;
    }
    case 0x0E: case 0x0F:
        if (save_type_ == SaveType::Flash64 || save_type_ == SaveType::Flash128) return flash_read(a & 0xFFFF);
        if (save_type_ == SaveType::Sram) return sram_[a & 0x7FFF];
        return 0xFF;
    }
    return (open_bus_ >> ((a & 3) * 8)) & 0xFF;
}

uint16_t GBA::read16(uint32_t a) {
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: { uint32_t o = a & 0x3FFFF; return ewram_[o] | (ewram_[o + 1] << 8); }
    case 0x03: { uint32_t o = a & 0x7FFF; return iwram_[o] | (iwram_[o + 1] << 8); }
    case 0x05: { uint32_t o = a & 0x3FF; return pal_[o] | (pal_[o + 1] << 8); }
    case 0x06: { uint32_t o = a & 0x1FFFF; if (o >= 0x18000) o -= 0x8000; return vram_[o] | (vram_[o + 1] << 8); }
    case 0x07: { uint32_t o = a & 0x3FF; return oam_[o] | (oam_[o + 1] << 8); }
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: {
        uint32_t o = a & 0x1FFFFFF;
        if (o + 1 < rom_.size() && !(has_rtc_ && o >= 0xC4 && o < 0xCA)) return rom_[o] | (rom_[o + 1] << 8);
        break;
    }
    case 0x0E: case 0x0F: return read8(a) * 0x0101;
    }
    return read8(a) | (read8(a + 1) << 8);
}

uint32_t GBA::read32(uint32_t a) {
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: { uint32_t o = a & 0x3FFFF; uint32_t v; memcpy(&v, &ewram_[o], 4); return v; }
    case 0x03: { uint32_t o = a & 0x7FFF; uint32_t v; memcpy(&v, &iwram_[o], 4); return v; }
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: {
        uint32_t o = a & 0x1FFFFFF;
        if (o + 3 < rom_.size() && !(has_rtc_ && o >= 0xC0 && o < 0xCA)) { uint32_t v; memcpy(&v, &rom_[o], 4); return v; }
        break;
    }
    case 0x0E: case 0x0F: return read8(a) * 0x01010101u;
    }
    return read16(a) | ((uint32_t)read16(a + 2) << 16);
}

void GBA::write8(uint32_t a, uint8_t v) {
    switch (a >> 24) {
    case 0x02: ewram_[a & 0x3FFFF] = v; return;
    case 0x03: iwram_[a & 0x7FFF] = v; return;
    case 0x04: io_write8(a, v); return;
    case 0x05: { uint32_t o = a & 0x3FE; pal_[o] = v; pal_[o + 1] = v; return; }
    case 0x06: {
        uint32_t o = a & 0x1FFFF; if (o >= 0x18000) o -= 0x8000;
        uint32_t limit = (io16(0) & 7) >= 3 ? 0x14000 : 0x10000;
        if (o < limit) { o &= ~1u; vram_[o] = v; vram_[o + 1] = v; }
        return;
    }
    case 0x07: return; // byte writes to OAM are ignored
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
        if (has_rtc_) { uint32_t o = a & 0x1FFFFFF; if (o >= 0xC4 && o < 0xCA) gpio_write(o, v); }
        return;
    case 0x0E: case 0x0F:
        if (save_type_ == SaveType::Flash64 || save_type_ == SaveType::Flash128) flash_write(a & 0xFFFF, v);
        else if (save_type_ == SaveType::Sram) { sram_[a & 0x7FFF] = v; save_dirty = true; }
        return;
    }
}

void GBA::write16(uint32_t a, uint16_t v) {
    if ((a >> 25) == 7) { write8(a, (uint8_t)(v >> ((a & 1) * 8))); return; } // 8-bit save bus
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: { uint32_t o = a & 0x3FFFF; ewram_[o] = v & 0xFF; ewram_[o + 1] = v >> 8; return; }
    case 0x03: { uint32_t o = a & 0x7FFF; iwram_[o] = v & 0xFF; iwram_[o + 1] = v >> 8; return; }
    case 0x04: io_write8(a, v & 0xFF); io_write8(a + 1, v >> 8); return;
    case 0x05: { uint32_t o = a & 0x3FF; pal_[o] = v & 0xFF; pal_[o + 1] = v >> 8; return; }
    case 0x06: { uint32_t o = a & 0x1FFFF; if (o >= 0x18000) o -= 0x8000; vram_[o] = v & 0xFF; vram_[o + 1] = v >> 8; return; }
    case 0x07: { uint32_t o = a & 0x3FF; oam_[o] = v & 0xFF; oam_[o + 1] = v >> 8; return; }
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
        if (save_type_ == SaveType::Eeprom && (a >> 24) == 0x0D) { eeprom_write(v); return; }
        if (has_rtc_) { uint32_t o = a & 0x1FFFFFF; if (o >= 0xC4 && o < 0xCA) gpio_write(o, v & 0xFF); }
        return;
    case 0x0E: case 0x0F: write8(a | (a & 1), (uint8_t)(v >> ((a & 1) * 8))); return;
    }
}

void GBA::write32(uint32_t a, uint32_t v) {
    if ((a >> 25) == 7) { write8(a, (uint8_t)(v >> ((a & 3) * 8))); return; }
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: memcpy(&ewram_[a & 0x3FFFF], &v, 4); return;
    case 0x03: memcpy(&iwram_[a & 0x7FFF], &v, 4); return;
    case 0x0E: case 0x0F: write8(a, (uint8_t)v); return;
    }
    write16(a, v & 0xFFFF); write16(a + 2, v >> 16);
}

uint32_t GBA::ldr_rot(uint32_t a) {
    uint32_t v = read32(a);
    int r = (a & 3) * 8;
    return r ? (v >> r) | (v << (32 - r)) : v;
}

// ---------------------------------------------------------------- I/O registers

uint8_t GBA::io_read8(uint32_t a) {
    uint32_t off = a & 0xFFFFFF;
    if (off >= 0x400) {
        if ((off & 0xFFFF) < 4 && off >= 0x800) return io_[0x800 & 0x3FF]; // internal memory control mirror (rare)
        return 0;
    }
    if (off >= 0x60 && off < 0xB0) { apu_flush(); return apu_read(off); }
    switch (off) {
    case 0x04: { // DISPSTAT
        uint8_t v = io_[4] & 0x38;
        if (line_ >= 160 && line_ < 227) v |= 1;
        if (line_cycle_ >= 1006) v |= 2;
        if (line_ == io_[5]) v |= 4;
        return v;
    }
    case 0x05: return io_[5];
    case 0x128: {
        uint8_t v = io_[0x128];
        if (((io16(0x128) >> 12) & 3) == 2) { // multiplayer: bit 2 = SI (0 parent, 1 child), bit 3 = SD (1 all GBAs ready)
            v &= ~0x0C;
            if (cable_ && cable_->players() > 1) v |= (link_id_ ? 4 : 0) | 8;
        }
        return v;
    }
    case 0x06: return (uint8_t)line_;
    case 0x07: return 0;
    case 0x100: case 0x104: case 0x108: case 0x10C: return timer_counter((off - 0x100) >> 2) & 0xFF;
    case 0x101: case 0x105: case 0x109: case 0x10D: return timer_counter((off - 0x100) >> 2) >> 8;
    case 0x102: case 0x106: case 0x10A: case 0x10E: return tm_[(off - 0x100) >> 2].ctrl & 0xC7;
    case 0x103: case 0x107: case 0x10B: case 0x10F: return 0;
    case 0x130: return ~keys_ & 0xFF;
    case 0x131: return (~keys_ >> 8) & 3;
    case 0x200: return ie_ & 0xFF;
    case 0x201: return ie_ >> 8;
    case 0x202: return if_ & 0xFF;
    case 0x203: return if_ >> 8;
    case 0x208: return ime_ & 1;
    case 0x209: case 0x20A: case 0x20B: return 0;
    case 0x300: return postflg_;
    }
    // write-only video registers
    if ((off >= 0x10 && off < 0x48) || (off >= 0x4C && off < 0x50) || (off >= 0x54 && off < 0x60)) return 0;
    if (off >= 0xB0 && off < 0xE0) { // DMA: only the control half is readable
        int rel = (off - 0xB0) % 12;
        if (rel < 10) return 0;
        if (rel == 10) return 0;
        return io_[off];
    }
    if (off == 0xBA - 0xBA + 0xBA) return io_[off];
    return io_[off];
}

void GBA::io_write8(uint32_t a, uint8_t v) {
    uint32_t off = a & 0xFFFFFF;
    if (off >= 0x400) return;
    if (off >= 0x60 && off < 0xB0) { apu_flush(); apu_write(off, v); return; }
    switch (off) {
    case 0x04: io_[4] = (io_[4] & 0x07) | (v & 0xF8); return;
    case 0x06: case 0x07: return;
    case 0x28: case 0x29: case 0x2A: case 0x2B:
        io_[off] = v; { uint32_t x = io_[0x28] | io_[0x29] << 8 | io_[0x2A] << 16 | (io_[0x2B] & 0x0F) << 24; bgx_[0] = (int32_t)(x << 4) >> 4; } return;
    case 0x2C: case 0x2D: case 0x2E: case 0x2F:
        io_[off] = v; { uint32_t x = io_[0x2C] | io_[0x2D] << 8 | io_[0x2E] << 16 | (io_[0x2F] & 0x0F) << 24; bgy_[0] = (int32_t)(x << 4) >> 4; } return;
    case 0x38: case 0x39: case 0x3A: case 0x3B:
        io_[off] = v; { uint32_t x = io_[0x38] | io_[0x39] << 8 | io_[0x3A] << 16 | (io_[0x3B] & 0x0F) << 24; bgx_[1] = (int32_t)(x << 4) >> 4; } return;
    case 0x3C: case 0x3D: case 0x3E: case 0x3F:
        io_[off] = v; { uint32_t x = io_[0x3C] | io_[0x3D] << 8 | io_[0x3E] << 16 | (io_[0x3F] & 0x0F) << 24; bgy_[1] = (int32_t)(x << 4) >> 4; } return;
    case 0x100: case 0x104: case 0x108: case 0x10C: tm_[(off - 0x100) >> 2].reload = (tm_[(off - 0x100) >> 2].reload & 0xFF00) | v; return;
    case 0x101: case 0x105: case 0x109: case 0x10D: tm_[(off - 0x100) >> 2].reload = (tm_[(off - 0x100) >> 2].reload & 0x00FF) | (v << 8); return;
    case 0x102: case 0x106: case 0x10A: case 0x10E: {
        Timer& t = tm_[(off - 0x100) >> 2];
        apu_flush();
        if (!(t.ctrl & 0x80) && (v & 0x80)) { t.counter = t.reload; t.sub = 0; }
        t.ctrl = v;
        return;
    }
    case 0x103: case 0x107: case 0x10B: case 0x10F: return;
    case 0x128:
        if (sio_pending_) { io_[0x128] = (io_[0x128] & 0x80) | (v & 0x7F); return; } // transfer in flight: start bit stays busy
        io_[0x128] = (io_[0x128] & 0x80) | (v & 0x7F); if (v & 0x80) { io_[0x128] |= 0x80; sio_start(); } return;
    case 0x130: case 0x131: return;
    case 0x132: case 0x133: io_[off] = v; check_keypad_irq(); return;
    case 0x200: ie_ = (ie_ & 0xFF00) | v; return;
    case 0x201: ie_ = (ie_ & 0x00FF) | ((v & 0x3F) << 8); return;
    case 0x202: if_ &= ~v; return;
    case 0x203: if_ &= ~(v << 8); return;
    case 0x204: case 0x205: io_[off] = v; if (off == 0x205) io_[0x205] &= 0x5F; update_waitcnt(); return;
    case 0x208: ime_ = v & 1; return;
    case 0x300: postflg_ = v & 1; return;
    case 0x301: halted_ = true; return; // HALTCNT (stop mode treated as halt)
    }
    if (off >= 0xB0 && off < 0xE0) {
        int ch = (off - 0xB0) / 12, rel = (off - 0xB0) % 12;
        io_[off] = v;
        Dma& d = dma_[ch];
        if (rel < 4) d.src = io_[0xB0 + ch * 12] | io_[0xB1 + ch * 12] << 8 | io_[0xB2 + ch * 12] << 16 | io_[0xB3 + ch * 12] << 24;
        else if (rel < 8) d.dst = io_[0xB4 + ch * 12] | io_[0xB5 + ch * 12] << 8 | io_[0xB6 + ch * 12] << 16 | io_[0xB7 + ch * 12] << 24;
        else if (rel == 11) dma_write_ctrl(ch, io16(0xBA + ch * 12));
        return;
    }
    io_[off] = v;
}

void GBA::sio_start() {
    uint16_t cnt = io16(0x128), rcnt = io16(0x134);
    if (rcnt & 0x8000) { io_[0x128] &= 0x7F; return; }
    int mode = (cnt >> 12) & 3;
    if (mode == 2 && cable_ && cable_->players() > 1) {
        // linked multiplayer: only the parent starts transfers; children just keep their send word ready
        if (link_id_ != 0) { io_[0x128] &= 0x7F; return; }
        uint16_t w[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
        for (int i = 0; i < 4; i++) if (cable_->port[i]) w[i] = cable_->port[i]->io16(0x12A);
        // 115200 baud (the speed link games use): start + 16 data + stop bits per player, plus a little gap
        static const int kBitCycles[4] = {1747, 437, 291, 146};
        int cyc = kBitCycles[cnt & 3] * 18 * cable_->players() + 64;
        if (dbg_irqlog) fprintf(stderr, "  XFER %04X %04X line=%d\n", w[0], w[1], line_);
        for (auto* p : cable_->port) if (p) p->link_receive(w, cyc);
        return;
    }
    // No link partner: transfers complete at once and read back "nobody there".
    if (mode == 2) {
        set_io16(0x120, io16(0x12A)); set_io16(0x122, 0xFFFF); set_io16(0x124, 0xFFFF); set_io16(0x126, 0xFFFF);
        io_[0x128] = (io_[0x128] & ~0x30) | 0x00; // id 0 (master), no error bit
    } else if (mode == 1) { set_io16(0x120, 0xFFFF); set_io16(0x122, 0xFFFF); }
    else { set_io16(0x12A, 0xFF); }
    io_[0x128] &= 0x7F;
    if (cnt & 0x4000) raise_irq(7);
}

void GBA::link_receive(const uint16_t words[4], int cycles) {
    for (int i = 0; i < 4; i++) sio_words_[i] = words[i];
    io_[0x128] |= 0x80;              // busy on every GBA while the bits are on the wire
    sio_pending_ = cycles;
}

void GBA::sio_complete() {
    sio_pending_ = 0;
    for (int i = 0; i < 4; i++) set_io16(0x120 + 2 * i, sio_words_[i]);
    io_[0x128] = (uint8_t)((io_[0x128] & ~0xB0) | (link_id_ << 4)); // not busy, multiplayer id, no error
    if (io16(0x128) & 0x4000) raise_irq(7);
}

// ---------------------------------------------------------------- timers

uint16_t GBA::timer_counter(int i) { apu_flush(); return tm_[i].counter; }

void GBA::timer_overflow(int i) {
    Timer& t = tm_[i];
    if (t.ctrl & 0x40) raise_irq(3 + i);
    if (i < 2) fifo_timer(i);
    if (i < 3) {
        Timer& n = tm_[i + 1];
        if ((n.ctrl & 0x80) && (n.ctrl & 4)) {
            if (++n.counter == 0) { n.counter = n.reload; timer_overflow(i + 1); }
        }
    }
}

void GBA::timers_run(int cycles) {
    static const int presc_shift[4] = {0, 6, 8, 10};
    for (int i = 0; i < 4; i++) {
        Timer& t = tm_[i];
        if (!(t.ctrl & 0x80) || (i > 0 && (t.ctrl & 4))) continue;
        int sh = presc_shift[t.ctrl & 3];
        t.sub += cycles;
        int64_t ticks = t.sub >> sh;
        t.sub &= (1 << sh) - 1;
        while (ticks > 0) {
            int64_t room = 0x10000 - t.counter;
            if (ticks >= room) { ticks -= room; t.counter = t.reload; timer_overflow(i); }
            else { t.counter = (uint16_t)(t.counter + ticks); ticks = 0; }
        }
    }
}

// ---------------------------------------------------------------- DMA

void GBA::dma_write_ctrl(int ch, uint16_t v) {
    Dma& d = dma_[ch];
    bool was = d.ctrl & 0x8000;
    d.ctrl = v;
    if (!was && (v & 0x8000)) {
        d.isrc = d.src & (ch == 0 ? 0x07FFFFFF : 0x0FFFFFFF);
        d.idst = d.dst & (ch == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
        uint32_t c = io16(0xB8 + ch * 12) & (ch == 3 ? 0xFFFF : 0x3FFF);
        d.count = c ? c : (ch == 3 ? 0x10000 : 0x4000);
        if (((v >> 12) & 3) == 0) dma_run(ch);
    }
}

void GBA::dma_trigger(int timing) {
    for (int ch = 0; ch < 4; ch++) {
        Dma& d = dma_[ch];
        if ((d.ctrl & 0x8000) && ((d.ctrl >> 12) & 3) == timing) {
            if (timing == 3 && (ch == 1 || ch == 2)) continue; // sound FIFO DMA is requested by the FIFOs
            if (timing == 3 && ch == 3) continue;              // video capture DMA not emulated
            dma_run(ch);
        }
    }
}

void GBA::dma_run(int ch) {
    Dma& d = dma_[ch];
    bool w32 = d.ctrl & 0x400;
    int dctl = (d.ctrl >> 5) & 3, sctl = (d.ctrl >> 7) & 3;
    int step = w32 ? 4 : 2;
    uint32_t count = d.count;
    if (save_type_ == SaveType::Eeprom && ch == 3 && (d.idst >> 24) == 0x0D) eeprom_dma_hint((int)count);
    if (save_type_ == SaveType::Eeprom && ch == 3 && (d.isrc >> 24) == 0x0D) eeprom_dma_hint(-(int)count);
    int cyc = 2;
    for (uint32_t n = 0; n < count; n++) {
        uint32_t s = d.isrc, t = d.idst;
        if (w32) {
            uint32_t v = s >= 0x02000000 ? read32(s) : dma_last_;
            dma_last_ = v; write32(t, v);
        } else {
            uint16_t v = s >= 0x02000000 ? read16(s) : (uint16_t)(dma_last_ >> ((s & 2) * 8));
            dma_last_ = v | (v << 16); write16(t, v);
        }
        cyc += access_cycles(s, step, n != 0) + access_cycles(t, step, n != 0);
        if (sctl == 0) d.isrc += step; else if (sctl == 1) d.isrc -= step;
        if (dctl == 0 || dctl == 3) d.idst += step; else if (dctl == 1) d.idst -= step;
    }
    cycles_ += cyc;
    if (d.ctrl & 0x4000) raise_irq(8 + ch);
    int timing = (d.ctrl >> 12) & 3;
    if ((d.ctrl & 0x200) && timing != 0) {
        uint32_t c = io16(0xB8 + ch * 12) & (ch == 3 ? 0xFFFF : 0x3FFF);
        d.count = c ? c : (ch == 3 ? 0x10000 : 0x4000);
        if (dctl == 3) d.idst = d.dst & (ch == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
    } else {
        d.ctrl &= 0x7FFF;
        set_io16(0xBA + ch * 12, d.ctrl);
    }
}

void GBA::dma_fifo(int ch) {
    Dma& d = dma_[ch];
    if (!(d.ctrl & 0x8000) || ((d.ctrl >> 12) & 3) != 3) return;
    int sctl = (d.ctrl >> 7) & 3;
    for (int n = 0; n < 4; n++) {
        uint32_t v = read32(d.isrc);
        dma_last_ = v;
        write32(d.idst & ~3u, v);
        if (sctl == 0) d.isrc += 4; else if (sctl == 1) d.isrc -= 4;
    }
    cycles_ += 2 + 4 * 2;
    if (d.ctrl & 0x4000) raise_irq(8 + ch);
    if (!(d.ctrl & 0x200)) { d.ctrl &= 0x7FFF; set_io16(0xBA + ch * 12, d.ctrl); }
}

// ---------------------------------------------------------------- flash / SRAM / EEPROM

uint8_t GBA::flash_read(uint32_t a) {
    if (flash_id_mode_ && a < 2) {
        if (save_type_ == SaveType::Flash128) return a == 0 ? 0x62 : 0x13;  // Sanyo 128K
        return a == 0 ? 0x32 : 0x1B;                                          // Panasonic 64K
    }
    return sram_[(flash_bank_ << 16) | a];
}

void GBA::flash_write(uint32_t a, uint8_t v) {
    if (flash_write_) { // byte program: bits can only go 1 -> 0
        sram_[(flash_bank_ << 16) | a] &= v; flash_write_ = false; save_dirty = true; return;
    }
    if (flash_bank_sel_ && a == 0) { flash_bank_ = (save_type_ == SaveType::Flash128) ? (v & 1) : 0; flash_bank_sel_ = false; return; }
    if (flash_state_ == 0 && a == 0x5555 && v == 0xAA) { flash_state_ = 1; return; }
    if (flash_state_ == 1 && a == 0x2AAA && v == 0x55) { flash_state_ = 2; return; }
    if (flash_state_ == 2) {
        flash_state_ = 0;
        if (flash_erase_) {
            flash_erase_ = false;
            if (a == 0x5555 && v == 0x10) { std::fill(sram_.begin(), sram_.end(), 0xFF); save_dirty = true; }
            else if (v == 0x30) { uint32_t base = (flash_bank_ << 16) | (a & 0xF000); std::fill(sram_.begin() + base, sram_.begin() + base + 0x1000, 0xFF); save_dirty = true; }
            return;
        }
        if (a != 0x5555) return;
        switch (v) {
        case 0x90: flash_id_mode_ = true; break;
        case 0xF0: flash_id_mode_ = false; break;
        case 0x80: flash_erase_ = true; break;
        case 0xA0: flash_write_ = true; break;
        case 0xB0: flash_bank_sel_ = true; break;
        }
        return;
    }
    if (v == 0xF0) flash_id_mode_ = false;
    flash_state_ = 0;
}

void GBA::eeprom_dma_hint(int count) {
    if (eeprom_bits_) return;
    // reads are requested with 9 or 17 bit commands (2 + addr + 1)
    if (count == 9) eeprom_bits_ = 6;
    else if (count == 17) eeprom_bits_ = 14;
    else if (count == 73) eeprom_bits_ = 6;
    else if (count == 81) eeprom_bits_ = 14;
    if (eeprom_bits_ == 6) eeprom_.resize(0x200, 0xFF);
}

void GBA::eeprom_write(uint16_t v) {
    ee_in_.push_back(v & 1);
    int ab = eeprom_bits_ ? eeprom_bits_ : 14;
    if (ee_in_.size() >= 2 && ee_in_[0] == 1) {
        auto addr_of = [&]() { uint32_t ad = 0; for (int i = 0; i < ab; i++) ad = (ad << 1) | ee_in_[2 + i]; return ad & 0x3FF; };
        if (ee_in_[1] == 1 && (int)ee_in_.size() == 2 + ab + 1) { // read request
            uint32_t ad = addr_of();
            ee_out_.assign(68, 0);
            for (int i = 0; i < 64; i++) {
                uint32_t byte = ad * 8 + i / 8;
                uint8_t b = byte < eeprom_.size() ? eeprom_[byte] : 0xFF;
                ee_out_[4 + i] = (b >> (7 - (i & 7))) & 1;
            }
            ee_out_pos_ = 0; ee_in_.clear();
        } else if (ee_in_[1] == 0 && (int)ee_in_.size() == 2 + ab + 64 + 1) { // write
            uint32_t ad = addr_of();
            for (int i = 0; i < 64; i++) {
                uint32_t byte = ad * 8 + i / 8;
                if (byte >= eeprom_.size()) continue;
                uint8_t bit = ee_in_[2 + ab + i];
                uint8_t m = 1 << (7 - (i & 7));
                eeprom_[byte] = bit ? (eeprom_[byte] | m) : (eeprom_[byte] & ~m);
            }
            save_dirty = true; ee_in_.clear(); ee_out_.clear();
        }
    } else if (ee_in_.size() >= 2) ee_in_.clear();
}

uint16_t GBA::eeprom_read() {
    if (ee_out_pos_ < ee_out_.size()) return ee_out_[ee_out_pos_++];
    return 1; // ready
}

std::vector<uint8_t> GBA::save_data() const {
    if (save_type_ == SaveType::Eeprom) return eeprom_;
    return sram_;
}

void GBA::load_save_data(const std::vector<uint8_t>& d) {
    if (save_type_ == SaveType::Eeprom) {
        eeprom_ = d; if (eeprom_.size() <= 0x200) { eeprom_bits_ = 6; eeprom_.resize(0x200, 0xFF); } else { eeprom_bits_ = 14; eeprom_.resize(0x2000, 0xFF); }
        return;
    }
    if (sram_.empty()) return;
    if (save_type_ == SaveType::Flash64 && d.size() >= 0x20000) { save_type_ = SaveType::Flash128; sram_.assign(0x20000, 0xFF); }
    for (size_t i = 0; i < sram_.size() && i < d.size(); i++) sram_[i] = d[i];
}

// ---------------------------------------------------------------- GPIO real-time clock

static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

void GBA::rtc_latch_time() {
    struct tm t;
    if (rtc_fixed_base_ >= 0) { time_t now = (time_t)(rtc_fixed_base_ + (int64_t)(total_cycles >> 24) + rtc_offset_); gmtime_r(&now, &t); }
    else { time_t now = time(nullptr) + rtc_offset_; localtime_r(&now, &t); }
    rtc_buf_[0] = bcd(t.tm_year % 100); rtc_buf_[1] = bcd(t.tm_mon + 1); rtc_buf_[2] = bcd(t.tm_mday);
    rtc_buf_[3] = bcd(t.tm_wday);
    int h = t.tm_hour;
    if (rtc_status_ & 0x40) rtc_buf_[4] = bcd(h) | (h >= 12 ? 0x80 : 0);
    else rtc_buf_[4] = bcd(h % 12) | (h >= 12 ? 0x80 : 0);
    rtc_buf_[5] = bcd(t.tm_min); rtc_buf_[6] = bcd(t.tm_sec);
}

static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }

void GBA::rtc_command_done() {
    // a write finished: apply it
    int c = (rtc_cmd_ >> 1) & 7;
    if (c == 1) rtc_status_ = (rtc_buf_[0] & 0x6A) | 0x00;
    else if (c == 2 || c == 3) {
        bool fixed = rtc_fixed_base_ >= 0;
        time_t now = fixed ? (time_t)(rtc_fixed_base_ + (int64_t)(total_cycles >> 24)) : time(nullptr);
        struct tm t; if (fixed) gmtime_r(&now, &t); else localtime_r(&now, &t);
        int i = 0;
        if (c == 2) { t.tm_year = 100 + unbcd(rtc_buf_[0]); t.tm_mon = unbcd(rtc_buf_[1] & 0x1F) - 1; t.tm_mday = unbcd(rtc_buf_[2] & 0x3F); i = 4; }
        t.tm_hour = unbcd(rtc_buf_[i] & 0x3F); t.tm_min = unbcd(rtc_buf_[i + 1] & 0x7F); t.tm_sec = unbcd(rtc_buf_[i + 2] & 0x7F);
        t.tm_isdst = -1;
        rtc_offset_ = (int64_t)(fixed ? timegm(&t) : mktime(&t)) - (int64_t)now;
    }
}

void GBA::gpio_write(uint32_t o, uint8_t v) {
    if (o == 0xC6) { gpio_dir_ = v & 0xF; return; }
    if (o == 0xC8) { gpio_ctrl_ = v & 1; return; }
    if (o != 0xC4) return;
    uint8_t old = gpio_data_;
    // pins driven by the game (direction bit 1 = output from GBA)
    gpio_data_ = (gpio_data_ & ~gpio_dir_) | (v & gpio_dir_);
    bool sck_old = old & 1, sck = gpio_data_ & 1, cs_old = old & 4, cs = gpio_data_ & 4, sio = gpio_data_ & 2;
    if (!cs) { rtc_state_ = 0; return; }
    if (!cs_old && cs) { rtc_state_ = 1; rtc_bit_ = 0; rtc_shift_ = 0; return; }
    if (sck_old || !sck) return; // act on rising clock edges
    switch (rtc_state_) {
    case 1: // command byte, MSB first
        rtc_shift_ = (uint8_t)((rtc_shift_ << 1) | (sio ? 1 : 0));
        if (++rtc_bit_ == 8) {
            uint8_t cmd = rtc_shift_;
            if ((cmd & 0xF0) != 0x60 && (cmd & 0x0F) == 0x06) { // sent LSB first: reverse
                uint8_t r = 0; for (int i = 0; i < 8; i++) if (cmd & (1 << i)) r |= 0x80 >> i; cmd = r;
            }
            rtc_cmd_ = cmd; rtc_bit_ = 0; rtc_byte_ = 0; rtc_shift_ = 0;
            int c = (cmd >> 1) & 7; bool rd = cmd & 1;
            static const int lens[8] = {0, 1, 7, 3, 0, 0, 0, 0};
            rtc_len_ = lens[c];
            if (c == 0) { rtc_status_ = 0x00; rtc_offset_ = 0; rtc_state_ = 0; return; } // reset
            if (c == 6 || rtc_len_ == 0) { rtc_state_ = 0; return; }
            if (rd) {
                if (c == 1) rtc_buf_[0] = rtc_status_;
                else { rtc_latch_time(); if (c == 3) { rtc_buf_[0] = rtc_buf_[4]; rtc_buf_[1] = rtc_buf_[5]; rtc_buf_[2] = rtc_buf_[6]; } }
                rtc_state_ = 2;
            } else rtc_state_ = 3;
        }
        break;
    case 2: // data out, LSB first; the bit is valid after the rising edge
        if (rtc_byte_ < rtc_len_) {
            rtc_sio_out_ = (rtc_buf_[rtc_byte_] >> rtc_bit_) & 1;
            if (++rtc_bit_ == 8) { rtc_bit_ = 0; rtc_byte_++; }
        } else rtc_sio_out_ = true;
        break;
    case 3: // data in, LSB first
        if (rtc_byte_ < rtc_len_) {
            if (sio) rtc_shift_ |= 1 << rtc_bit_;
            if (++rtc_bit_ == 8) {
                rtc_buf_[rtc_byte_++] = rtc_shift_; rtc_shift_ = 0; rtc_bit_ = 0;
                if (rtc_byte_ == rtc_len_) { rtc_command_done(); rtc_state_ = 0; }
            }
        }
        break;
    }
}

uint8_t GBA::gpio_read(uint32_t o) {
    if (o == 0xC4) {
        uint8_t v = gpio_data_ & gpio_dir_;
        if (!(gpio_dir_ & 2)) v |= rtc_sio_out_ ? 2 : 0;
        return v;
    }
    if (o == 0xC6) return gpio_dir_;
    if (o == 0xC8) return gpio_ctrl_;
    return 0;
}

// ---------------------------------------------------------------- BIOS functions (HLE)

// 32-bit wrapping multiply, as the ARM MUL the real BIOS uses
static inline int32_t m32(int32_t a, int32_t b) { return (int32_t)((uint32_t)a * (uint32_t)b); }
static int32_t bios_arctan(int32_t i, int32_t* r1 = nullptr, int32_t* r3 = nullptr) {
    int32_t a = -(m32(i, i) >> 14);
    int32_t b = (m32(0xA9, a) >> 14) + 0x390;
    for (int32_t k : {0x91C, 0xFB6, 0x16AA, 0x2081, 0x3651, 0xA2F9}) b = (m32(b, a) >> 14) + k;
    if (r1) *r1 = a;
    if (r3) *r3 = b;
    return m32(i, b) >> 16;
}
static uint32_t bios_arctan2(int32_t x, int32_t y) {
    if (!y) return x >= 0 ? 0 : 0x8000;
    if (!x) return y >= 0 ? 0x4000 : 0xC000;
    if (y >= 0) {
        if (x >= 0) { if (x >= y) return bios_arctan((int32_t)((uint32_t)y << 14) / x); }
        else if (-x >= y) return bios_arctan((int32_t)((uint32_t)y << 14) / x) + 0x8000;
        return 0x4000 - bios_arctan((int32_t)((uint32_t)x << 14) / y);
    }
    if (x <= 0) { if (-x > -y) return bios_arctan((int32_t)((uint32_t)y << 14) / x) + 0x8000; }
    else if (x >= -y) return bios_arctan((int32_t)((uint32_t)y << 14) / x) + 0x10000;
    return 0xC000 - bios_arctan((int32_t)((uint32_t)x << 14) / y);
}

static int16_t sin_fx(int angle8) { return (int16_t)lround(std::sin(angle8 * 2 * M_PI / 256.0) * 16384.0); }
static int16_t cos_fx(int angle8) { return (int16_t)lround(std::cos(angle8 * 2 * M_PI / 256.0) * 16384.0); }

static constexpr uint32_t kSwiSlice = 256; // units per CpuSet/CpuFastSet slice (~1000 cycles)

void GBA::swi(uint32_t n) {
    if (real_bios_) {
        uint32_t next = cur_pc() + (thumb() ? 2 : 4);
        exception(0x08, MODE_SVC, next);
        return;
    }
    cycles_ += 20;
    switch (n) {
    case 0x00: { // SoftReset
        bool ram = read8(0x03007FFA) != 0;
        for (uint32_t a = 0x03007E00; a < 0x03008000; a += 4) write32(a, 0);
        cpsr_ = MODE_SVC | 0xC0; r_[13] = 0x03007FE0; r_[14] = 0; spsr() = 0;
        switch_mode(MODE_IRQ); r_[13] = 0x03007FA0; r_[14] = 0; spsr() = 0;
        switch_mode(MODE_SYS); r_[13] = 0x03007F00;
        cpsr_ = MODE_SYS;
        for (int i = 0; i < 13; i++) r_[i] = 0;
        r_[14] = ram ? 0x02000000 : 0x08000000;
        branch_to(r_[14]);
        break;
    }
    case 0x01: { // RegisterRamReset
        uint32_t f = r_[0];
        if (f & 1) std::fill(ewram_.begin(), ewram_.end(), 0);
        if (f & 2) std::fill(iwram_.begin(), iwram_.begin() + 0x7E00, 0);
        if (f & 4) std::fill(pal_.begin(), pal_.end(), 0);
        if (f & 8) std::fill(vram_.begin(), vram_.end(), 0);
        if (f & 16) std::fill(oam_.begin(), oam_.end(), 0);
        if (f & 32) { for (int o = 0x120; o < 0x15C; o++) io_[o] = 0; set_io16(0x134, 0x8000); }
        if (f & 64) { for (int o = 0x60; o < 0xB0; o++) io_write8(0x04000000 + o, 0); set_io16(0x88, 0x200); }
        if (f & 128) {
            for (int o = 0; o < 0x60; o++) io_write8(0x04000000 + o, 0);
            for (int o = 0xB0; o < 0x120; o++) io_write8(0x04000000 + o, 0);
            set_io16(0x20, 0x100); set_io16(0x26, 0x100); set_io16(0x30, 0x100); set_io16(0x36, 0x100);
            io_write8(0x04000000, 0x80);
        }
        break;
    }
    case 0x02: case 0x03: halted_ = true; break; // Halt / Stop
    case 0x04: case 0x05: { // IntrWait / VBlankIntrWait
        if (n == 5) { r_[0] = 1; r_[1] = 1; }
        uint16_t mask = (uint16_t)r_[1];
        uint16_t flags = read16(0x03007FF8);
        if (!intrwait_active_ && r_[0]) { flags &= ~mask; write16(0x03007FF8, flags); }
        ime_ = 1;
        if (flags & mask) { write16(0x03007FF8, flags & ~mask); intrwait_active_ = false; break; }
        // not yet: halt and run this SWI again after the interrupt handler returns
        intrwait_active_ = true;
        halted_ = true;
        branch_to(cur_pc());
        break;
    }
    case 0x06: case 0x07: { // Div / DivArm
        int32_t num = (int32_t)r_[0], den = (int32_t)r_[1];
        if (n == 7) std::swap(num, den);
        if (den == 0) { r_[0] = num < 0 ? (uint32_t)-1 : 1; r_[1] = (uint32_t)num; r_[3] = 1; break; }
        if (num == INT32_MIN && den == -1) { r_[0] = (uint32_t)INT32_MIN; r_[1] = 0; r_[3] = (uint32_t)INT32_MIN; break; }
        int32_t q = num / den, r = num % den;
        r_[0] = (uint32_t)q; r_[1] = (uint32_t)r; r_[3] = (uint32_t)(q < 0 ? -q : q);
        break;
    }
    case 0x08: { // Sqrt
        uint32_t v = r_[0], res = 0, bit = 1u << 30;
        while (bit > v) bit >>= 2;
        while (bit) { if (v >= res + bit) { v -= res + bit; res = (res >> 1) + bit; } else res >>= 1; bit >>= 2; }
        r_[0] = res;
        break;
    }
    case 0x09: { int32_t a, b; r_[0] = (uint32_t)bios_arctan((int32_t)r_[0], &a, &b); r_[1] = (uint32_t)a; r_[3] = (uint32_t)b; break; }
    case 0x0A: r_[0] = bios_arctan2((int32_t)r_[0], (int32_t)r_[1]) & 0xFFFF; r_[3] = 0x170; break;
    case 0x0B: { // CpuSet
        // The real BIOS runs CpuSet/CpuFastSet with the caller's IRQ setting, so a big copy can be interrupted
        // (link games need their serial/timer IRQs on time). We copy in slices and re-run the SWI for the rest
        // with r0-r2 advanced; the BIOS leaves r0-r3 undefined anyway.
        uint32_t src = r_[0], dst = r_[1], c = r_[2];
        uint32_t cnt = c & 0x1FFFFF; bool fill = c & (1 << 24), w32 = c & (1 << 26);
        if ((src >> 24) == 0) break;
        uint32_t now = std::min<uint32_t>(cnt, kSwiSlice);
        if (w32) {
            src &= ~3u; dst &= ~3u; uint32_t v = read32(src);
            for (uint32_t i = 0; i < now; i++) { if (!fill) v = read32(src + i * 4); write32(dst + i * 4, v); }
        } else {
            src &= ~1u; dst &= ~1u; uint16_t v = read16(src);
            for (uint32_t i = 0; i < now; i++) { if (!fill) v = read16(src + i * 2); write16(dst + i * 2, v); }
        }
        cycles_ += now * 4;
        if (now < cnt) {
            uint32_t step = w32 ? 4 : 2;
            r_[0] = fill ? src : src + now * step; r_[1] = dst + now * step; r_[2] = (c & ~0x1FFFFFu) | (cnt - now);
            branch_to(cur_pc());
        }
        break;
    }
    case 0x0C: { // CpuFastSet (sliced like CpuSet)
        uint32_t src = r_[0] & ~3u, dst = r_[1] & ~3u, c = r_[2];
        uint32_t cnt = ((c & 0x1FFFFF) + 7) & ~7u; bool fill = c & (1 << 24);
        if ((src >> 24) == 0) break;
        uint32_t now = std::min<uint32_t>(cnt, kSwiSlice);
        uint32_t v = read32(src);
        for (uint32_t i = 0; i < now; i++) { if (!fill) v = read32(src + i * 4); write32(dst + i * 4, v); }
        cycles_ += now * 2;
        if (now < cnt) {
            r_[0] = fill ? src : src + now * 4; r_[1] = dst + now * 4; r_[2] = (c & ~0x1FFFFFu) | (cnt - now);
            branch_to(cur_pc());
        }
        break;
    }
    case 0x0D: r_[0] = 0xBAAE187F; break; // GetBiosChecksum
    case 0x0E: { // BgAffineSet
        uint32_t s = r_[0], d = r_[1];
        for (uint32_t i = 0; i < r_[2]; i++, s += 20, d += 16) {
            int32_t ox = (int32_t)read32(s), oy = (int32_t)read32(s + 4);
            int32_t cx = (int16_t)read16(s + 8), cy = (int16_t)read16(s + 10);
            int32_t sx = (int16_t)read16(s + 12), sy = (int16_t)read16(s + 14);
            int ang = read16(s + 16) >> 8;
            int32_t sn = sin_fx(ang), cs = cos_fx(ang);
            int16_t pa = (int16_t)((cs * sx) >> 14), pb = (int16_t)(-((sn * sx) >> 14));
            int16_t pc = (int16_t)((sn * sy) >> 14), pd = (int16_t)((cs * sy) >> 14);
            write16(d, pa); write16(d + 2, pb); write16(d + 4, pc); write16(d + 6, pd);
            write32(d + 8, (uint32_t)(ox - (pa * cx + pb * cy)));
            write32(d + 12, (uint32_t)(oy - (pc * cx + pd * cy)));
        }
        break;
    }
    case 0x0F: { // ObjAffineSet
        uint32_t s = r_[0], d = r_[1], st = r_[3];
        for (uint32_t i = 0; i < r_[2]; i++, s += 8) {
            int32_t sx = (int16_t)read16(s), sy = (int16_t)read16(s + 2);
            int ang = read16(s + 4) >> 8;
            int32_t sn = sin_fx(ang), cs = cos_fx(ang);
            write16(d, (uint16_t)((cs * sx) >> 14)); d += st;
            write16(d, (uint16_t)(-((sn * sx) >> 14))); d += st;
            write16(d, (uint16_t)((sn * sy) >> 14)); d += st;
            write16(d, (uint16_t)((cs * sy) >> 14)); d += st;
        }
        break;
    }
    case 0x10: { // BitUnPack
        uint32_t s = r_[0], d = r_[1], info = r_[2];
        uint32_t len = read16(info); int sw = read8(info + 2), dw = read8(info + 3);
        uint32_t ofs = read32(info + 4); bool zero = ofs >> 31; ofs &= 0x7FFFFFFF;
        if (!sw || !dw || sw > 8 || dw > 32) break;
        uint32_t out = 0; int outbits = 0;
        for (uint32_t i = 0; i < len; i++) {
            uint8_t b = read8(s + i);
            for (int bit = 0; bit < 8; bit += sw) {
                uint32_t v = (b >> bit) & ((1u << sw) - 1);
                if (v || zero) v += ofs;
                out |= (dw == 32 ? v : (v & ((1u << dw) - 1))) << outbits;
                outbits += dw;
                if (outbits >= 32) { write32(d, out); d += 4; out = 0; outbits = 0; }
            }
        }
        break;
    }
    case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: {
        uint32_t s = r_[0], d = r_[1];
        uint32_t hdr = read32(s);
        uint32_t size = hdr >> 8;
        std::vector<uint8_t> out; out.reserve(size + 4);
        if ((s >> 24) == 0 || size > 0x1000000) break;
        bool vram = (n == 0x12 || n == 0x15 || n == 0x17);
        if (n == 0x11 || n == 0x12) { // LZ77
            uint32_t p = s + 4;
            while (out.size() < size) {
                uint8_t flags = read8(p++);
                for (int i = 0; i < 8 && out.size() < size; i++, flags <<= 1) {
                    if (flags & 0x80) {
                        uint8_t b1 = read8(p++), b2 = read8(p++);
                        int len = (b1 >> 4) + 3, disp = ((b1 & 15) << 8 | b2) + 1;
                        for (int k = 0; k < len && out.size() < size; k++)
                            out.push_back(disp <= (int)out.size() ? out[out.size() - disp] : 0);
                    } else out.push_back(read8(p++));
                }
            }
        } else if (n == 0x13) { // Huffman
            int bits = hdr & 15; if (bits != 4 && bits != 8) bits = 8;
            uint32_t tree = s + 4; uint32_t root = tree + 1;
            uint32_t stream = tree + (read8(tree) + 1) * 2;
            uint32_t word = 0; int wbits = 0; uint32_t outw = 0; int outbits = 0;
            uint32_t node = root; uint8_t nv = read8(node);
            while (out.size() < size) {
                if (!wbits) { word = read32(stream); stream += 4; wbits = 32; }
                int bit = (word >> 31) & 1; word <<= 1; wbits--;
                uint32_t next = (node & ~1u) + (nv & 0x3F) * 2 + 2 + bit;
                bool leaf = bit ? (nv & 0x40) : (nv & 0x80);
                if (leaf) {
                    uint32_t val = read8(next) & ((1u << bits) - 1);
                    outw |= val << outbits; outbits += bits;
                    if (outbits == 32) { for (int k = 0; k < 4; k++) out.push_back((outw >> (8 * k)) & 0xFF); outw = 0; outbits = 0; }
                    node = root; nv = read8(node);
                } else { node = next; nv = read8(node); }
            }
            for (size_t i = 0; i + 3 < out.size(); i += 4) write32(d + i, out[i] | out[i + 1] << 8 | out[i + 2] << 16 | (uint32_t)out[i + 3] << 24);
            break;
        } else if (n == 0x14 || n == 0x15) { // run-length
            uint32_t p = s + 4;
            while (out.size() < size) {
                uint8_t f = read8(p++);
                if (f & 0x80) { int len = (f & 0x7F) + 3; uint8_t b = read8(p++); for (int k = 0; k < len && out.size() < size; k++) out.push_back(b); }
                else { int len = (f & 0x7F) + 1; for (int k = 0; k < len && out.size() < size; k++) out.push_back(read8(p++)); }
            }
        } else if (n == 0x16 || n == 0x17) { // 8-bit difference
            uint8_t acc = 0; for (uint32_t i = 0; i < size; i++) { acc += read8(s + 4 + i); out.push_back(acc); }
        } else { // 16-bit difference
            uint16_t acc = 0; for (uint32_t i = 0; i + 1 < size; i += 2) { acc += read16(s + 4 + i); out.push_back(acc & 0xFF); out.push_back(acc >> 8); }
            for (size_t i = 0; i + 1 < out.size(); i += 2) write16(d + i, out[i] | out[i + 1] << 8);
            break;
        }
        if (vram) { if (out.size() & 1) out.push_back(0); for (size_t i = 0; i < out.size(); i += 2) write16(d + i, out[i] | out[i + 1] << 8); }
        else for (size_t i = 0; i < out.size(); i++) write8(d + i, out[i]);
        // The real BIOS decompresses with IRQs enabled; ours is one atomic step, so its cost is capped to keep
        // interrupts (and linked GBAs, whose clocks run in step) on time. Being quicker than the BIOS is harmless.
        cycles_ += std::min((int)out.size() * 2, (int)kSwiSlice * 4);
        break;
    }
    case 0x19: set_io16(0x88, (io16(0x88) & ~0x3FF) | (r_[0] ? 0x200 : 0)); break; // SoundBias
    case 0x1F: { // MidiKey2Freq
        uint32_t freq = read32(r_[0] + 4);
        double e = (180.0 - (double)r_[1] - (double)r_[2] / 256.0) / 12.0;
        r_[0] = (uint32_t)(freq / std::pow(2.0, e));
        break;
    }
    case 0x25: r_[0] = 1; break; // MultiBoot: report failure
    default: break; // sound driver calls and others: no-op
    }
    last_bios_op_ = 0xE3A02004;
}

// ---------------------------------------------------------------- cheats

bool GBA::add_cheat_code(const std::string& code, std::string* err) {
    CheatCompiler cc;
    if (!cc.compile(code, (uint32_t)rom_.size())) { if (err) *err = cc.error; return false; }
    for (auto& p : cc.patches) {
        uint32_t off = p.addr & 0x1FFFFFF;
        if (off + 1 >= rom_.size()) continue;
        rom_undo_.push_back({off, (uint16_t)(rom_[off] | rom_[off + 1] << 8)});
        rom_[off] = (uint8_t)p.value; rom_[off + 1] = (uint8_t)(p.value >> 8);
    }
    cheats_.insert(cheats_.end(), cc.ops.begin(), cc.ops.end());
    return true;
}

void GBA::clear_cheats() {
    cheats_.clear();
    for (auto it = rom_undo_.rbegin(); it != rom_undo_.rend(); ++it) { rom_[it->off] = (uint8_t)it->old; rom_[it->off + 1] = (uint8_t)(it->old >> 8); }
    rom_undo_.clear();
}

uint32_t GBA::cheat_read(uint32_t a, int w) {
    uint32_t v = 0;
    for (int i = 0; i < w; i++) v |= (uint32_t)peek8(a + i) << (8 * i);
    return v;
}

void GBA::cheat_write(uint32_t a, int w, uint32_t v) {
    uint32_t r = a >> 24;
    if (r < 0x02 || r > 0x07) return; // RAM, I/O and video memory only (ROM changes go through patch codes)
    if (w == 1) write8(a, (uint8_t)v);
    else if (w == 2) write16(a & ~1u, (uint16_t)v);
    else write32(a & ~3u, v);
}

void GBA::apply_cheats() {
    struct M { GBA* g; uint32_t read(uint32_t a, int w) { return g->cheat_read(a, w); } void write(uint32_t a, int w, uint32_t v) { g->cheat_write(a, w, v); } } m{this};
    run_cheat_ops(cheats_, m);
}

// ---------------------------------------------------------------- main loop

int GBA::next_ppu_event() const {
    if (line_cycle_ < 960) return 960 - line_cycle_;
    return kCyclesPerLine - line_cycle_;
}

int GBA::step() {
    int c;
    if (halted_ && !(ie_ & if_ & 0x3FFF)) {
        c = next_ppu_event();
        // keep interrupt-enabled timers precise
        for (int i = 0; i < 4; i++) if ((tm_[i].ctrl & 0xC0) == 0xC0) { c = std::min(c, 64); break; }
        if (sio_pending_) c = std::min(c, sio_pending_);
        if (c < 1) c = 1;
    } else {
        cpu_step();
        c = cycles_;
    }
    total_cycles += c;
    timers_run(c);
    apu_pending_ += c;
    if (apu_pending_ >= 512) apu_flush();
    ppu_run(c);
    if (sio_pending_ && (sio_pending_ -= c) <= 0) sio_complete();
    return c;
}

void GBA::end_frame() {
    apu_flush();
    if (!cheats_.empty()) apply_cheats();
}

void GBA::run_frame() {
    frame_done_ = false;
    int guard = 0;
    while (!frame_done_ && guard++ < 4 * kCyclesPerFrame) step();
    end_frame();
}

bool GBA::run_cycles(int n) {
    bool done = false;
    for (int used = 0; used < n;) {
        frame_done_ = false;
        used += step();
        if (frame_done_) { done = true; end_frame(); }
    }
    return done;
}

// ---------------------------------------------------------------- save states

namespace {
struct W { std::vector<uint8_t>& o; template <class T> void pod(const T& v) { const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T)); }
           void vec(const std::vector<uint8_t>& v) { uint32_t n = (uint32_t)v.size(); pod(n); o.insert(o.end(), v.begin(), v.end()); } };
struct R { const std::vector<uint8_t>& i; size_t p = 0; bool ok = true;
           template <class T> void pod(T& v) { if (p + sizeof(T) > i.size()) { ok = false; return; } memcpy((void*)&v, &i[p], sizeof(T)); p += sizeof(T); }
           void vec(std::vector<uint8_t>& v) { uint32_t n = 0; pod(n); if (!ok || p + n > i.size()) { ok = false; return; } v.assign(i.begin() + p, i.begin() + p + n); p += n; } };
}

#define GBA_STATE_FIELDS(X, V) \
    X(r_) X(cpsr_) X(spsr_) X(bank_r13_) X(bank_r14_) X(fiq_r8_12_) X(usr_r8_12_) X(flushed_) X(halted_) X(last_bios_op_) X(open_bus_) \
    V(ewram_) V(iwram_) V(vram_) V(pal_) V(oam_) V(sram_) X(io_) X(ws_n_) X(ws_s_) X(sram_ws_) X(rom_prefetch_) \
    X(save_type_) X(flash_state_) X(flash_cmd_) X(flash_id_mode_) X(flash_bank_) X(flash_erase_) X(flash_write_) X(flash_bank_sel_) \
    V(eeprom_) X(eeprom_bits_) V(ee_in_) V(ee_out_) X(ee_out_pos_) X(ie_) X(if_) X(ime_) X(postflg_) X(intrwait_active_) X(dma_last_) \
    X(gpio_data_) X(gpio_dir_) X(gpio_ctrl_) X(rtc_state_) X(rtc_bit_) X(rtc_cmd_) X(rtc_byte_) X(rtc_len_) X(rtc_buf_) X(rtc_status_) X(rtc_shift_) X(rtc_sio_out_) X(rtc_offset_) \
    X(tm_) X(dma_) X(line_) X(line_cycle_) X(bgx_) X(bgy_) X(sq_) X(wv_) X(ns_) X(fifo_) X(fs_cycles_) X(fs_step_) X(sample_phase_) X(total_cycles) X(sio_pending_) X(sio_words_)

static constexpr uint32_t kStateMagic = 0x4B534741, kStateVersion = 2; // "AGSK"

std::vector<uint8_t> GBA::save_state() const {
    std::vector<uint8_t> out; W w{out};
    w.pod(kStateMagic); w.pod(kStateVersion);
    uint32_t sum = 0; for (size_t i = 0; i < rom_.size(); i += 4096) sum = sum * 31 + rom_[i];
    w.pod(sum);
#define SX(f) w.pod(f);
#define SV(f) w.vec(f);
    GBA_STATE_FIELDS(SX, SV)
#undef SX
#undef SV
    return out;
}

bool GBA::load_state(const std::vector<uint8_t>& in) {
    R r{in}; uint32_t m = 0, v = 0, sum = 0;
    r.pod(m); r.pod(v); r.pod(sum);
    if (!r.ok || m != kStateMagic || v != kStateVersion) return false;
    uint32_t mine = 0; for (size_t i = 0; i < rom_.size(); i += 4096) mine = mine * 31 + rom_[i];
    if (sum != mine) return false;
    GBA backup = *this;
#define LX(f) r.pod(f);
#define LV(f) r.vec(f);
    GBA_STATE_FIELDS(LX, LV)
#undef LX
#undef LV
    if (!r.ok || ewram_.size() != 0x40000 || iwram_.size() != 0x8000 || vram_.size() != 0x18000) { *this = backup; return false; }
    update_waitcnt();
    apu_pending_ = 0;
    return true;
}

} // namespace gba
