#include <cstdlib>
#include <chrono>
// Nintendo DS: memory map, I/O, timing, DMA, timers, IPC, cartridge, saves, SPI devices and RTC.
// Written from GBATEK. Boots games directly; see bios.cpp for the BIOS call replacements.
#include "nds.h"
#include <algorithm>
#include <cstring>
#include <ctime>

namespace nds {

constexpr uint32_t NDS::kVramSize[9];

static const uint32_t kBios9[][2] = {{0x18, 0xEA000018}, {0x80, 0xE92D500F}, {0x84, 0xEE190F11}, {0x88, 0xE1A00620}, {0x8C, 0xE1A00600},
                                     {0x90, 0xE2800901}, {0x94, 0xE28FE000}, {0x98, 0xE510F004}, {0x9C, 0xE8BD500F}, {0xA0, 0xE25EF004}};
static const uint32_t kBios7[][2] = {{0x18, 0xEA000018}, {0x80, 0xE92D500F}, {0x84, 0xE3A00301}, {0x88, 0xE28FE000}, {0x8C, 0xE510F004},
                                     {0x90, 0xE8BD500F}, {0x94, 0xE25EF004}};

static inline uint16_t rd16le(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32le(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void wr16le(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static inline void wr32le(uint8_t* p, uint32_t v) { p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = v >> 24; }

uint16_t crc16(uint16_t crc, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

NDS::NDS() {
    c9_.sys = c7_.sys = this; c9_.v5 = true; c7_.v5 = false;
    eng_[0].sys = eng_[1].sys = this; eng_[0].is_a = true; eng_[1].is_a = false;
    gpu3d_.sys = this; spu_.sys = this; wifi_.sys = this;
    main_.assign(4 << 20, 0); wram_.assign(32 << 10, 0); wram7_.assign(64 << 10, 0);
    itcm_.assign(32 << 10, 0); dtcm_.assign(16 << 10, 0);
    bios9_.assign(4 << 10, 0); bios7_.assign(16 << 10, 0);
    for (auto& w : kBios9) wr32le(&bios9_[w[0]], w[1]);
    for (auto& w : kBios7) wr32le(&bios7_[w[0]], w[1]);
    for (int i = 0; i < 9; i++) vram_[i].assign(kVramSize[i], 0);
    pal_.assign(2048, 0); oam_.assign(2048, 0);
    fb_[0].assign(kWidth * kHeight, 0xFF000000); fb_[1].assign(kWidth * kHeight, 0xFF000000);
    save_.assign(512 << 10, 0xFF);
}

std::string NDS::title() const {
    if (rom_.size() < 0x200) return "";
    std::string t((const char*)rom_.data(), 12);
    while (!t.empty() && (t.back() == 0 || t.back() == ' ')) t.pop_back();
    return t;
}

bool NDS::load(std::vector<uint8_t> rom, std::string* err) {
    if (rom.size() < 0x200) { if (err) *err = "not a DS game (too small)"; return false; }
    rom_rd_ = nullptr; rom_size_ = (uint32_t)rom.size(); rom_ = std::move(rom);
    return load_common(err);
}

bool NDS::load_streamed(uint32_t size, RomReader rd, void* ctx, std::string* err) {
    if (size < 0x200 || !rd) { if (err) *err = "not a DS game (too small)"; return false; }
    rom_rd_ = rd; rom_ctx_ = ctx; rom_size_ = size;
    rom_.assign(std::min<uint32_t>(size, 0x8000), 0); rd(ctx, 0, (uint32_t)rom_.size(), rom_.data());
    rom_cache_.assign((size_t)kRomPages << kRomPageBits, 0); rom_tag_.assign(kRomPages, ~0u);
    return load_common(err);
}

const uint8_t* NDS::rom_page(uint32_t a) {
    uint32_t pg = a >> kRomPageBits, slot = pg & (kRomPages - 1);
    uint8_t* d = &rom_cache_[(size_t)slot << kRomPageBits];
    if (rom_tag_[slot] != pg) {
        uint32_t off = pg << kRomPageBits, n = std::min<uint32_t>(1u << kRomPageBits, rom_size_ - off);
        rom_rd_(rom_ctx_, off, n, d);
        if (n < (1u << kRomPageBits)) std::memset(d + n, 0xFF, (1u << kRomPageBits) - n);
        rom_tag_[slot] = pg;
    }
    return d;
}

void NDS::rom_copy(uint32_t a, uint32_t n, uint8_t* dst) {
    if (!rom_rd_) { std::memcpy(dst, &rom_[a], n); return; }
    rom_rd_(rom_ctx_, a, n, dst);
}

bool NDS::load_common(std::string* err) {
    const uint8_t* h = rom_.data();
    uint32_t a9o = rd32le(&h[0x20]), a9s = rd32le(&h[0x2C]), a7o = rd32le(&h[0x30]), a7s = rd32le(&h[0x3C]);
    if ((uint64_t)a9o + a9s > rom_size_ || (uint64_t)a7o + a7s > rom_size_ || a9s > (4u << 20) || a7s > (4u << 20)) {
        if (err) *err = "not a DS game (bad header)"; return false;
    }
    uint32_t sz = 1; while (sz < rom_size_ && sz) sz <<= 1;
    rom_mask_ = sz ? sz - 1 : 0xFFFFFFFFu;
    // chip ID: manufacturer C2, size byte = MB-1 (capped), bit 31 set for big carts
    uint32_t mb = (uint32_t)((sz ? sz : 0x80000000u) >> 20); if (!mb) mb = 1;
    uint32_t sizeb = mb >= 256 ? (0x100 - mb / 256) & 0xFF : mb - 1;
    if (mb >= 256) sizeb = 0x100 - (mb >> 8) * 1; // 256MB -> FF, 512MB -> FE, 1GB -> FC (approximation)
    chip_id_ = 0xC2 | (sizeb << 8) | (mb >= 128 ? 0x80000000u : 0);
    detect_save();
    reset();
    return true;
}

void NDS::detect_save() {
    std::string code = game_code();
    std::string c3 = code.substr(0, 3);
    // Pokémon main series and a few known titles: 512 KB flash. Unknown games also default to 512 KB flash.
    save_kind_ = 3; save_size_ = 512 << 10; save_addr_bytes_ = 3;
    static const char* flash256[] = {"ADM", "AMC", "AWI"};
    for (auto* c : flash256) if (c3 == c) { save_size_ = 256 << 10; }
    static const char* eep64[] = {"ASM", "AMK", "A2D", "YCO", "ANS"};
    for (auto* c : eep64) if (c3 == c) { save_kind_ = 2; save_size_ = 64 << 10; save_addr_bytes_ = 2; }
    save_.assign(std::max<uint32_t>(save_size_, 1), 0xFF);
}

void NDS::load_save_data(const std::vector<uint8_t>& d) {
    if (!save_size_) return;
    std::fill(save_.begin(), save_.end(), 0xFF);
    std::memcpy(save_.data(), d.data(), std::min<size_t>(d.size(), save_.size()));
}

void NDS::cp15_update() {
    dtcm_size_ = 512u << ((dtcm_reg_ >> 1) & 0x1F);
    dtcm_base_ = dtcm_reg_ & ~(dtcm_size_ - 1) & 0xFFFFF000;
    itcm_size_ = 512u << ((itcm_reg_ >> 1) & 0x1F);
    dtcm_on_ = cp15_ctrl_ & (1 << 16);
    itcm_on_ = cp15_ctrl_ & (1 << 18);
    dtcm_rd_ = dtcm_on_ && !(cp15_ctrl_ & (1 << 17)); itcm_rd_ = itcm_on_ && !(cp15_ctrl_ & (1 << 19));
    c9_.exc_base = (cp15_ctrl_ & (1 << 13)) ? 0xFFFF0000 : 0;
}

bool NDS::cp15_mcr(int crn, int crm, int op2, uint32_t v) {
    if (crn == 1 && crm == 0 && op2 == 0) { cp15_ctrl_ = (v & 0x000FF085) | 0x00000078; cp15_update(); return false; }
    if (crn == 9 && crm == 1) { if (op2 == 0) dtcm_reg_ = v; else itcm_reg_ = v; cp15_update(); return false; }
    if (crn == 7 && ((crm == 0 && op2 == 4) || (crm == 8 && op2 == 2))) return true; // wait for interrupt
    if (crn < 16 && crm < 16) cp15_misc_[crn] = v;
    return false;
}

uint32_t NDS::cp15_mrc(int crn, int crm, int op2) {
    if (crn == 0 && crm == 0) { if (op2 == 1) return 0x0F0D2112; if (op2 == 2) return 0x00140180; return 0x41059461; }
    if (crn == 1 && crm == 0) return cp15_ctrl_;
    if (crn == 9 && crm == 1) return op2 == 0 ? dtcm_reg_ : itcm_reg_;
    return cp15_misc_[crn & 15];
}

// ---------------------------------------------------------------- reset / direct boot

void NDS::reset() {
    std::fill(main_.begin(), main_.end(), 0); std::fill(wram_.begin(), wram_.end(), 0); std::fill(wram7_.begin(), wram7_.end(), 0);
    std::fill(itcm_.begin(), itcm_.end(), 0); std::fill(dtcm_.begin(), dtcm_.end(), 0);
    for (auto& v : vram_) std::fill(v.begin(), v.end(), 0);
    std::fill(pal_.begin(), pal_.end(), 0); std::fill(oam_.begin(), oam_.end(), 0);
    std::memset(vramcnt_, 0, sizeof vramcnt_); wramcnt_ = 3; vram_remap();
    for (auto& e : eng_) { std::memset(e.io, 0, sizeof e.io); e.bgx[0] = e.bgx[1] = e.bgy[0] = e.bgy[1] = 0; }
    for (auto& e : eng_) { e.io[0x20] = 0; e.io[0x21] = 1; e.io[0x26] = 0; e.io[0x27] = 1; e.io[0x30] = 0; e.io[0x31] = 1; e.io[0x36] = 0; e.io[0x37] = 1; }
    irq9_ = Irq(); irq7_ = Irq();
    dispstat_[0] = dispstat_[1] = 0; powcnt1_ = 0x820F; powcnt2_ = 1; exmemcnt_ = 0x6000; exmem7_ = 0;
    postflg9_ = postflg7_ = 1; haltcnt_ = 0; keycnt_[0] = keycnt_[1] = 0; rcnt_ = 0x8000;
    divcnt_ = 0; div_num_ = div_den_ = div_res_ = div_rem_ = 0; sqrtcnt_ = 0; sqrt_param_ = 0; sqrt_res_ = 0;
    ipcsync9_ = ipcsync7_ = 0; fifocnt9_ = fifocnt7_ = 0x0101; fifo9to7_.clear(); fifo7to9_.clear(); fifo_last9_ = fifo_last7_ = 0;
    for (auto& c : tm_) for (auto& t : c) t = Timer();
    for (auto& c : dma_) for (auto& d : c) d = Dma();
    std::memset(dmafill_, 0, sizeof dmafill_);
    romctrl_[0] = romctrl_[1] = 0; auxspicnt_ = 0; cart_left_ = 0; cart_ready_ = false; aux_state_ = 0;
    spicnt_ = 0; spi_dev_ = -1; fw_state_ = 0; tsc_byte_ = 0; pm_state_ = 0; std::memset(pm_regs_, 0, sizeof pm_regs_);
    rtc_reg_ = 0; rtc_state_ = 0; rtc_stat1_ = 0x02; rtc_stat2_ = 0;
    rtc_log_ = getenv("KESTREL_RTC_LOG") != nullptr;
    line_ = 0; now_ = 0; ev_ = 0; ev_time_ = 0; frame_start_ = 0; dispcapcnt_ = 0; capturing_ = false;
    cp15_ctrl_ = 0x00012078; dtcm_reg_ = 0x0300000A; itcm_reg_ = 0x00000020; std::memset(cp15_misc_, 0, sizeof cp15_misc_);
    gpu3d_.reset(); spu_.reset(); wifi_.reset();
    c9_.reset(); c7_.reset();
    build_firmware();
    cp15_ctrl_ |= (1 << 13) | (1 << 16) | (1 << 18); cp15_update();
    if (!rom_.empty()) direct_boot();
    frames = 0;
}

void NDS::build_firmware() {
    firmware_.assign(256 << 10, 0xFF);
    uint8_t* f = firmware_.data();
    std::memset(f, 0, 0x200);
    // header: user settings at 3FE00h (offset/8), console type DS
    wr16le(f + 0x20, 0x7FC0); f[0x1D] = 0xFF; f[0x1E] = 0xFF; f[0x1F] = 0xFF;
    std::memcpy(f + 0x08, "MACP", 4);
    // wifi config area (minimal, valid CRC)
    wr16le(f + 0x2C, 0x138); f[0x2F] = 0x00; // length, type
    for (int i = 0x30; i < 0x2C + 0x138; i++) if (i < 0x200) f[i] = 0;
    std::memcpy(f + 0x36, mac, 6); // MAC
    wr16le(f + 0x3C, 0x3FFE); // enabled channels
    wr16le(f + 0x3E, 0xFFFF);
    f[0x40] = 2; f[0x41] = 0x18; f[0x42] = 0x0C; f[0x43] = 1; // RF chip type 2, 24-bit entries, 12 of them
    wr16le(f + 0x5C, 0x0003);                                   // W_POWER_TX: wake for beacons, no auto sleep
    { static const uint8_t idx[12] = {0, 4, 5, 6, 7, 8, 9, 0xA, 0xB, 1, 2, 3};
      for (int i = 0; i < 12; i++) { uint32_t v = (uint32_t)idx[i] << 18; f[0xCE + i * 3] = v & 0xFF; f[0xCF + i * 3] = (v >> 8) & 0xFF; f[0xD0 + i * 3] = (uint8_t)(v >> 16); } }
    // per-channel RF[5]/RF[6]: we put 1C00h+channel into RF[5] so the wireless chip knows the channel
    for (int ch = 1; ch <= 14; ch++) {
        uint32_t a = (5u << 18) | 0x1C00 | (uint32_t)ch, b = 6u << 18;
        uint8_t* e = f + 0xF2 + (ch - 1) * 6;
        e[0] = a & 0xFF; e[1] = (a >> 8) & 0xFF; e[2] = (uint8_t)(a >> 16);
        e[3] = b & 0xFF; e[4] = (b >> 8) & 0xFF; e[5] = (uint8_t)(b >> 16);
        f[0x146 + ch - 1] = 0xB4; f[0x154 + ch - 1] = 0x10;
    }
    wr16le(f + 0x2A, crc16(0, f + 0x2C, 0x138));
    // user settings (two copies)
    uint8_t u[0x100]; std::memset(u, 0, sizeof u);
    u[0x00] = 5; u[0x02] = (uint8_t)user_color; u[0x03] = (uint8_t)user_birth_month; u[0x04] = (uint8_t)user_birth_day;
    size_t nl = std::min<size_t>(user_name.size(), 10);
    for (size_t i = 0; i < nl; i++) wr16le(u + 0x06 + i * 2, (uint8_t)user_name[i]);
    wr16le(u + 0x1A, (uint16_t)nl);
    // touch calibration: ADC = screen * 16
    wr16le(u + 0x58, 0x20 * 16); wr16le(u + 0x5A, 0x20 * 16); u[0x5C] = 0x20; u[0x5D] = 0x20;
    wr16le(u + 0x5E, 0xE0 * 16); wr16le(u + 0x60, 0xA0 * 16); u[0x62] = 0xE0; u[0x63] = 0xA0;
    wr16le(u + 0x64, (uint16_t)((user_language & 7) | 0x0C00 | (3 << 4)));
    u[0x66] = 26; // year 2026 (offset from 2000)? kept small
    std::memset(u + 0x6C, 0xFF, 4);
    wr16le(u + 0x70, 1);
    wr16le(u + 0x72, crc16(0xFFFF, u, 0x70));
    std::memcpy(f + 0x3FE00, u, 0x100);
    std::memcpy(f + 0x3FF00, u, 0x100);
}

void NDS::direct_boot() {
    const uint8_t* h = rom_.data();
    uint32_t a9o = rd32le(h + 0x20), a9e = rd32le(h + 0x24), a9r = rd32le(h + 0x28), a9s = rd32le(h + 0x2C);
    uint32_t a7o = rd32le(h + 0x30), a7e = rd32le(h + 0x34), a7r = rd32le(h + 0x38), a7s = rd32le(h + 0x3C);
    { std::vector<uint8_t> b(std::max(a9s, a7s));
      rom_copy(a9o, a9s, b.data()); for (uint32_t i = 0; i < a9s; i++) a9_write8(a9r + i, b[i]);
      rom_copy(a7o, a7s, b.data()); for (uint32_t i = 0; i < a7s; i++) a7_write8(a7r + i, b[i]); }
    // the secure area of a decrypted dump starts with E7FFDEFFh x2; the firmware replaces that with zeros
    if (a9o == 0x4000 && rom_read32(0x4000) == 0xE7FFDEFF && rom_read32(0x4004) == 0xE7FFDEFF) {
        a9_write32(a9r, 0); a9_write32(a9r + 4, 0);
    }
    // header + boot info in main RAM
    for (int i = 0; i < 0x170; i++) main_[0x3FFE00 + i] = h[i];
    wr32le(&main_[0x3FF800], chip_id_); wr32le(&main_[0x3FF804], chip_id_);
    wr16le(&main_[0x3FF808], rd16le(h + 0x15E)); wr16le(&main_[0x3FF80A], rd16le(h + 0x6C));
    wr16le(&main_[0x3FF850], 0x5835);
    wr32le(&main_[0x3FFC00], chip_id_); wr32le(&main_[0x3FFC04], chip_id_);
    wr16le(&main_[0x3FFC08], rd16le(h + 0x15E)); wr16le(&main_[0x3FFC0A], rd16le(h + 0x6C));
    wr16le(&main_[0x3FFC10], 0x5835); wr16le(&main_[0x3FFC30], 0xFFFF); wr16le(&main_[0x3FFC40], 1);
    std::memcpy(&main_[0x3FFC80], &firmware_[0x3FE00], 0x70);
    wr32le(&main_[0x3FF880], 7); wr32le(&main_[0x3FF884], 6); wr32le(&main_[0x3FF890], 0xB0002A22);
    // registers
    wramcnt_ = 3; vram_remap();
    postflg9_ = postflg7_ = 1; powcnt1_ = 0x820F; spu_.bias = 0x200;
    exmemcnt_ = 0x6000; keycnt_[0] = keycnt_[1] = 0;
    auto setup = [](Cpu& c, uint32_t entry, uint32_t svc, uint32_t irq, uint32_t sys) {
        c.cpsr = 0xD3; c.r[13] = svc;
        c.switch_mode(0x12); c.r[13] = irq;
        c.switch_mode(0x1F); c.r[13] = sys;
        c.cpsr = 0x1F;
        for (int i = 0; i < 13; i++) c.r[i] = 0;
        c.r[12] = c.r[14] = entry; c.r[15] = entry + 8;
    };
    setup(c9_, a9e, 0x00803FC0, 0x00803FA0, 0x00803EC0);
    setup(c7_, a7e, 0x0380FFDC, 0x0380FFB0, 0x0380FF00);
    // CP15 as the firmware leaves it
    cp15_ctrl_ = 0x0005707D; dtcm_reg_ = 0x0080000A; itcm_reg_ = 0x0000020; cp15_update();
}

// ---------------------------------------------------------------- VRAM mapping

static void page_clear(NDS::Page* p, int n) { for (int i = 0; i < n; i++) p[i].n = 0; }

void NDS::vram_remap() {
    page_clear(bga_, 32); page_clear(bgb_, 8); page_clear(obja_, 16); page_clear(objb_, 8); page_clear(arm7v_, 16);
    page_clear(tex_, 32); page_clear(texpal_, 8); page_clear(bgaext_, 4); page_clear(bgbext_, 4); page_clear(objaext_, 1); page_clear(objbext_, 1);
    page_clear(lcdc_, 64);
    auto map = [](Page* pages, int npages, uint32_t start, uint8_t* mem, uint32_t size, int shift) {
        uint32_t ps = 1u << shift;
        for (uint32_t o = 0; o < size; o += ps) {
            int idx = (int)(((start + o) >> shift) % npages);
            Page& p = pages[idx];
            if (p.n < 4) p.p[p.n++] = mem + o;
        }
    };
    static const uint32_t lcdc_off[9] = {0x00000, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000};
    for (int i = 0; i < 9; i++) {
        uint8_t c = vramcnt_[i];
        if (!(c & 0x80)) continue;
        int mst = c & 7, ofs = (c >> 3) & 3;
        uint8_t* m = vram_[i].data(); uint32_t sz = kVramSize[i];
        if (i <= 1) mst &= 3;
        if (i >= 7) mst &= 3;
        if (mst == 0) { map(lcdc_, 64, lcdc_off[i], m, sz, 14); continue; }
        switch (i) {
        case 0: case 1:
            if (mst == 1) map(bga_, 32, ofs * 0x20000, m, sz, 14);
            else if (mst == 2) map(obja_, 16, (ofs & 1) * 0x20000, m, sz, 14);
            else if (mst == 3) map(tex_, 32, ofs * 0x20000, m, sz, 14);
            break;
        case 2: case 3:
            if (mst == 1) map(bga_, 32, ofs * 0x20000, m, sz, 14);
            else if (mst == 2) map(arm7v_, 16, (ofs & 1) * 0x20000, m, sz, 14);
            else if (mst == 3) map(tex_, 32, ofs * 0x20000, m, sz, 14);
            else if (mst == 4) { if (i == 2) map(bgb_, 8, 0, m, sz, 14); else map(objb_, 8, 0, m, sz, 14); }
            break;
        case 4:
            if (mst == 1) map(bga_, 32, 0, m, sz, 14);
            else if (mst == 2) map(obja_, 16, 0, m, sz, 14);
            else if (mst == 3) map(texpal_, 8, 0, m, sz, 14);
            else if (mst == 4) map(bgaext_, 4, 0, m, 0x8000, 13);
            break;
        case 5: case 6: {
            uint32_t o = (ofs & 1) * 0x4000 + (ofs >> 1) * 0x10000;
            if (mst == 1) map(bga_, 32, o, m, sz, 14);
            else if (mst == 2) map(obja_, 16, o, m, sz, 14);
            else if (mst == 3) map(texpal_, 8, ((ofs & 1) + (ofs >> 1) * 4) * 0x4000, m, sz, 14);
            else if (mst == 4) map(bgaext_, 4, (ofs & 1) * 0x4000, m, sz, 13);
            else if (mst == 5) map(objaext_, 1, 0, m, 0x2000, 13);
            break;
        }
        case 7:
            if (mst == 1) map(bgb_, 8, 0, m, sz, 14);
            else if (mst == 2) map(bgbext_, 4, 0, m, sz, 13);
            break;
        case 8:
            if (mst == 1) map(bgb_, 8, 0x8000, m, sz, 14);
            else if (mst == 2) map(objb_, 8, 0, m, sz, 14);
            else if (mst == 3) map(objbext_, 1, 0, m, 0x2000, 13);
            break;
        }
    }
}

void NDS::page_write8(Page* pages, int npages, int shift, uint32_t off, uint8_t v) {
    Page& p = pages[(off >> shift) & (npages - 1)];
    uint32_t o = off & ((1u << shift) - 1);
    for (int i = 0; i < p.n; i++) p.p[i][o] = v;
}
void NDS::page_write16(Page* pages, int npages, int shift, uint32_t off, uint16_t v) {
    page_write8(pages, npages, shift, off, v & 0xFF); page_write8(pages, npages, shift, off + 1, v >> 8);
}


uint8_t NDS::vram9_read8(uint32_t a) {
    uint32_t o = a & 0x1FFFFF;
    switch ((a >> 21) & 7) {
    case 0: return page_read(bga_, 32, 14, o);
    case 1: return page_read(bgb_, 8, 14, o);
    case 2: return page_read(obja_, 16, 14, o);
    case 3: return page_read(objb_, 8, 14, o);
    default: return o < 0xA4000 ? page_read(lcdc_, 64, 14, a & 0xFFFFF) : 0;
    }
}
void NDS::vram9_write16(uint32_t a, uint16_t v) {
    uint32_t o = a & 0x1FFFFF;
    switch ((a >> 21) & 7) {
    case 0: page_write16(bga_, 32, 14, o, v); break;
    case 1: page_write16(bgb_, 8, 14, o, v); break;
    case 2: page_write16(obja_, 16, 14, o, v); break;
    case 3: page_write16(objb_, 8, 14, o, v); break;
    default: if ((a & 0xFFFFF) < 0xA4000) page_write16(lcdc_, 64, 14, a & 0xFFFFF, v); break;
    }
}
uint8_t NDS::vram7_read8(uint32_t a) { return page_read(arm7v_, 16, 14, a & 0x3FFFF); }
void NDS::vram7_write8(uint32_t a, uint8_t v) { page_write8(arm7v_, 16, 14, a & 0x3FFFF, v); }

// ---------------------------------------------------------------- ARM9 bus

static inline uint8_t* wram9(std::vector<uint8_t>& w, uint8_t cnt, uint32_t a) {
    switch (cnt & 3) {
    case 0: return &w[a & 0x7FFF];
    case 1: return &w[0x4000 + (a & 0x3FFF)];
    case 2: return &w[a & 0x3FFF];
    default: return nullptr;
    }
}

uint32_t NDS::a9_fetch32(uint32_t a) {
    if (itcm_rd_ && a < itcm_size_) return rd32le(&itcm_[a & 0x7FFC]);
    if ((a >> 24) == 2) return rd32le(&main_[a & 0x3FFFFC]);
    if (a >= 0xFFFF0000) return rd32le(&bios9_[a & 0xFFC]);
    return a9_read32(a);
}
uint16_t NDS::a9_fetch16(uint32_t a) {
    if (itcm_rd_ && a < itcm_size_) return rd16le(&itcm_[a & 0x7FFE]);
    if ((a >> 24) == 2) return rd16le(&main_[a & 0x3FFFFE]);
    return a9_read16(a);
}

uint32_t NDS::a9_read32(uint32_t a) {
    a &= ~3u;
    if (itcm_rd_ && a < itcm_size_) return rd32le(&itcm_[a & 0x7FFF]);
    if (dtcm_rd_ && (a - dtcm_base_) < dtcm_size_) return rd32le(&dtcm_[(a - dtcm_base_) & 0x3FFF]);
    switch (a >> 24) {
    case 0x02: return rd32le(&main_[a & 0x3FFFFF]);
    case 0x03: { uint8_t* p = wram9(wram_, wramcnt_, a); return p ? rd32le(p) : 0; }
    case 0x04: return io9_read32(a);
    case 0x05: return rd32le(&pal_[a & 0x7FF]);
    case 0x06: return vram9_read8(a) | vram9_read8(a + 1) << 8 | vram9_read8(a + 2) << 16 | (uint32_t)vram9_read8(a + 3) << 24;
    case 0x07: return rd32le(&oam_[a & 0x7FF]);
    case 0x08: case 0x09: case 0x0A: return 0xFFFFFFFF;
    case 0xFF: return a >= 0xFFFF0000 ? rd32le(&bios9_[a & 0xFFF]) : 0;
    default: return 0;
    }
}
uint16_t NDS::a9_read16(uint32_t a) {
    a &= ~1u;
    if (itcm_rd_ && a < itcm_size_) return rd16le(&itcm_[a & 0x7FFF]);
    if (dtcm_rd_ && (a - dtcm_base_) < dtcm_size_) return rd16le(&dtcm_[(a - dtcm_base_) & 0x3FFF]);
    switch (a >> 24) {
    case 0x02: return rd16le(&main_[a & 0x3FFFFF]);
    case 0x03: { uint8_t* p = wram9(wram_, wramcnt_, a); return p ? rd16le(p) : 0; }
    case 0x04: return io9_read16(a);
    case 0x05: return rd16le(&pal_[a & 0x7FF]);
    case 0x06: return (uint16_t)(vram9_read8(a) | vram9_read8(a + 1) << 8);
    case 0x07: return rd16le(&oam_[a & 0x7FF]);
    case 0x08: case 0x09: case 0x0A: return 0xFFFF;
    case 0xFF: return a >= 0xFFFF0000 ? rd16le(&bios9_[a & 0xFFF]) : 0;
    default: return 0;
    }
}
uint8_t NDS::a9_read8(uint32_t a) {
    if (itcm_rd_ && a < itcm_size_) return itcm_[a & 0x7FFF];
    if (dtcm_rd_ && (a - dtcm_base_) < dtcm_size_) return dtcm_[(a - dtcm_base_) & 0x3FFF];
    switch (a >> 24) {
    case 0x02: return main_[a & 0x3FFFFF];
    case 0x03: { uint8_t* p = wram9(wram_, wramcnt_, a); return p ? *p : 0; }
    case 0x04: return io9_read8(a);
    case 0x05: return pal_[a & 0x7FF];
    case 0x06: return vram9_read8(a);
    case 0x07: return oam_[a & 0x7FF];
    case 0x08: case 0x09: case 0x0A: return 0xFF;
    case 0xFF: return a >= 0xFFFF0000 ? bios9_[a & 0xFFF] : 0;
    default: return 0;
    }
}
void NDS::a9_write32(uint32_t a, uint32_t v) {
    a &= ~3u;
    if (itcm_on_ && a < itcm_size_) { wr32le(&itcm_[a & 0x7FFF], v); return; }
    if (dtcm_on_ && (a - dtcm_base_) < dtcm_size_) { wr32le(&dtcm_[(a - dtcm_base_) & 0x3FFF], v); return; }
    switch (a >> 24) {
    case 0x02: wr32le(&main_[a & 0x3FFFFF], v); return;
    case 0x03: { uint8_t* p = wram9(wram_, wramcnt_, a); if (p) wr32le(p, v); return; }
    case 0x04: io9_write32(a, v); return;
    case 0x05: wr32le(&pal_[a & 0x7FF], v); return;
    case 0x06: vram9_write16(a, v & 0xFFFF); vram9_write16(a + 2, v >> 16); return;
    case 0x07: wr32le(&oam_[a & 0x7FF], v); return;
    default: return;
    }
}
void NDS::a9_write16(uint32_t a, uint16_t v) {
    a &= ~1u;
    if (itcm_on_ && a < itcm_size_) { wr16le(&itcm_[a & 0x7FFF], v); return; }
    if (dtcm_on_ && (a - dtcm_base_) < dtcm_size_) { wr16le(&dtcm_[(a - dtcm_base_) & 0x3FFF], v); return; }
    switch (a >> 24) {
    case 0x02: wr16le(&main_[a & 0x3FFFFF], v); return;
    case 0x03: { uint8_t* p = wram9(wram_, wramcnt_, a); if (p) wr16le(p, v); return; }
    case 0x04: io9_write16(a, v); return;
    case 0x05: wr16le(&pal_[a & 0x7FF], v); return;
    case 0x06: vram9_write16(a, v); return;
    case 0x07: wr16le(&oam_[a & 0x7FF], v); return;
    default: return;
    }
}
void NDS::a9_write8(uint32_t a, uint8_t v) {
    if (itcm_on_ && a < itcm_size_) { itcm_[a & 0x7FFF] = v; return; }
    if (dtcm_on_ && (a - dtcm_base_) < dtcm_size_) { dtcm_[(a - dtcm_base_) & 0x3FFF] = v; return; }
    switch (a >> 24) {
    case 0x02: main_[a & 0x3FFFFF] = v; return;
    case 0x03: { uint8_t* p = wram9(wram_, wramcnt_, a); if (p) *p = v; return; }
    case 0x04: io9_write8(a, v); return;
    default: return; // palette/VRAM/OAM ignore 8-bit writes
    }
}

// ---------------------------------------------------------------- ARM7 bus

static inline uint8_t* wram7(std::vector<uint8_t>& w, std::vector<uint8_t>& w7, uint8_t cnt, uint32_t a) {
    if (a >= 0x03800000) return &w7[a & 0xFFFF];
    switch (cnt & 3) {
    case 0: return &w7[a & 0xFFFF];
    case 1: return &w[a & 0x3FFF];
    case 2: return &w[0x4000 + (a & 0x3FFF)];
    default: return &w[a & 0x7FFF];
    }
}

uint32_t NDS::a7_read32(uint32_t a) {
    a &= ~3u;
    switch (a >> 24) {
    case 0x00: return a < 0x4000 ? rd32le(&bios7_[a]) : 0;
    case 0x02: return rd32le(&main_[a & 0x3FFFFF]);
    case 0x03: return rd32le(wram7(wram_, wram7_, wramcnt_, a));
    case 0x04: return io7_read32(a);
    case 0x06: return vram7_read8(a) | vram7_read8(a + 1) << 8 | vram7_read8(a + 2) << 16 | (uint32_t)vram7_read8(a + 3) << 24;
    case 0x08: case 0x09: case 0x0A: return 0xFFFFFFFF;
    default: return 0;
    }
}
uint16_t NDS::a7_read16(uint32_t a) {
    a &= ~1u;
    switch (a >> 24) {
    case 0x00: return a < 0x4000 ? rd16le(&bios7_[a]) : 0;
    case 0x02: return rd16le(&main_[a & 0x3FFFFF]);
    case 0x03: return rd16le(wram7(wram_, wram7_, wramcnt_, a));
    case 0x04: return io7_read16(a);
    case 0x06: return (uint16_t)(vram7_read8(a) | vram7_read8(a + 1) << 8);
    case 0x08: case 0x09: case 0x0A: return 0xFFFF;
    default: return 0;
    }
}
uint8_t NDS::a7_read8(uint32_t a) {
    switch (a >> 24) {
    case 0x00: return a < 0x4000 ? bios7_[a] : 0;
    case 0x02: return main_[a & 0x3FFFFF];
    case 0x03: return *wram7(wram_, wram7_, wramcnt_, a);
    case 0x04: return io7_read8(a);
    case 0x06: return vram7_read8(a);
    case 0x08: case 0x09: case 0x0A: return 0xFF;
    default: return 0;
    }
}
void NDS::a7_write32(uint32_t a, uint32_t v) {
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: wr32le(&main_[a & 0x3FFFFF], v); return;
    case 0x03: wr32le(wram7(wram_, wram7_, wramcnt_, a), v); return;
    case 0x04: io7_write32(a, v); return;
    case 0x06: for (int i = 0; i < 4; i++) vram7_write8(a + i, (v >> (8 * i)) & 0xFF); return;
    default: return;
    }
}
void NDS::a7_write16(uint32_t a, uint16_t v) {
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: wr16le(&main_[a & 0x3FFFFF], v); return;
    case 0x03: wr16le(wram7(wram_, wram7_, wramcnt_, a), v); return;
    case 0x04: io7_write16(a, v); return;
    case 0x06: vram7_write8(a, v & 0xFF); vram7_write8(a + 1, v >> 8); return;
    default: return;
    }
}
void NDS::a7_write8(uint32_t a, uint8_t v) {
    switch (a >> 24) {
    case 0x02: main_[a & 0x3FFFFF] = v; return;
    case 0x03: *wram7(wram_, wram7_, wramcnt_, a) = v; return;
    case 0x04: io7_write8(a, v); return;
    case 0x06: vram7_write8(a, v); return;
    default: return;
    }
}

// ---------------------------------------------------------------- shared I/O pieces

void NDS::ipc_sync_write(bool a9, uint16_t v) {
    uint16_t& mine = a9 ? ipcsync9_ : ipcsync7_;
    mine = (uint16_t)((mine & 0x000F) | (v & 0x4F00));
    uint16_t other_enable = a9 ? ipcsync7_ : ipcsync9_;
    if ((v & 0x2000) && (other_enable & 0x4000)) raise_irq(!a9, 16);
}
uint16_t NDS::ipc_sync_read(bool a9) const {
    uint16_t mine = a9 ? ipcsync9_ : ipcsync7_, other = a9 ? ipcsync7_ : ipcsync9_;
    return (uint16_t)((mine & 0x4F00) | ((other >> 8) & 0xF));
}
uint16_t NDS::fifocnt_read(bool a9) const {
    const std::vector<uint32_t>& send = a9 ? fifo9to7_ : fifo7to9_;
    const std::vector<uint32_t>& recv = a9 ? fifo7to9_ : fifo9to7_;
    uint16_t c = a9 ? fifocnt9_ : fifocnt7_;
    c &= 0xC404; // send irq enable, recv irq enable, error, enable
    if (send.empty()) c |= 1; if (send.size() >= 16) c |= 2;
    if (recv.empty()) c |= 0x100; if (recv.size() >= 16) c |= 0x200;
    return c;
}
void NDS::fifocnt_write(bool a9, uint16_t v) {
    uint16_t& c = a9 ? fifocnt9_ : fifocnt7_;
    std::vector<uint32_t>& send = a9 ? fifo9to7_ : fifo7to9_;
    if (v & 8) send.clear();
    if (v & 0x4000) c &= ~0x4000;
    bool old_send_irq = c & 4, old_recv_irq = c & 0x400;
    c = (uint16_t)((c & 0x4000) | (v & 0x8404));
    if (!old_send_irq && (c & 4) && send.empty()) raise_irq(a9, 17);
    const std::vector<uint32_t>& recv = a9 ? fifo7to9_ : fifo9to7_;
    if (!old_recv_irq && (c & 0x400) && !recv.empty()) raise_irq(a9, 18);
}
void NDS::fifo_send(bool a9, uint32_t v) {
    uint16_t& c = a9 ? fifocnt9_ : fifocnt7_;
    if (!(c & 0x8000)) return;
    std::vector<uint32_t>& send = a9 ? fifo9to7_ : fifo7to9_;
    if (send.size() >= 16) { c |= 0x4000; return; }
    bool was_empty = send.empty();
    send.push_back(v);
    uint16_t oc = a9 ? fifocnt7_ : fifocnt9_;
    if (was_empty && (oc & 0x400)) raise_irq(!a9, 18);
}
uint32_t NDS::fifo_recv(bool a9) {
    uint16_t& c = a9 ? fifocnt9_ : fifocnt7_;
    std::vector<uint32_t>& recv = a9 ? fifo7to9_ : fifo9to7_;
    uint32_t& last = a9 ? fifo_last9_ : fifo_last7_;
    if (!(c & 0x8000)) return recv.empty() ? last : recv.front();
    if (recv.empty()) { c |= 0x4000; return last; }
    last = recv.front(); recv.erase(recv.begin());
    uint16_t oc = a9 ? fifocnt7_ : fifocnt9_;
    if (recv.empty() && (oc & 4)) raise_irq(!a9, 17);
    return last;
}

void NDS::do_div() {
    int mode = divcnt_ & 3;
    int64_t num = mode == 0 ? (int64_t)(int32_t)div_num_ : div_num_;
    int64_t den = mode <= 1 ? (int64_t)(int32_t)div_den_ : div_den_;
    divcnt_ &= ~0x4000;
    if (div_den_ == 0) divcnt_ |= 0x4000;
    if (den == 0) {
        div_rem_ = num;
        div_res_ = num < 0 ? 1 : -1;
        if (mode == 0) div_res_ ^= (int64_t)0xFFFFFFFF00000000ULL;
        return;
    }
    if (mode == 0 && num == INT32_MIN && den == -1) { div_res_ = (int64_t)(uint32_t)INT32_MIN; div_rem_ = 0; return; }
    if (num == INT64_MIN && den == -1) { div_res_ = num; div_rem_ = 0; return; }
    div_res_ = num / den; div_rem_ = num % den;
}
void NDS::do_sqrt() {
    uint64_t v = (sqrtcnt_ & 1) ? sqrt_param_ : (uint32_t)sqrt_param_;
    uint64_t res = 0, bit = 1ull << 62;
    while (bit > v) bit >>= 2;
    while (bit) { if (v >= res + bit) { v -= res + bit; res = (res >> 1) + bit; } else res >>= 1; bit >>= 2; }
    sqrt_res_ = (uint32_t)res;
}

// ---------------------------------------------------------------- timers

static const int kTimerShift[4] = {0, 6, 8, 10};

void NDS::timers_run(int cpu, int cycles) {
    for (int i = 0; i < 4; i++) {
        Timer& t = tm_[cpu][i];
        if (!(t.ctrl & 0x80) || (t.ctrl & 4)) continue;
        t.sub += (int64_t)cycles * (cpu == 0 ? 1 : 1);
        int sh = kTimerShift[t.ctrl & 3];
        int64_t ticks = t.sub >> sh; t.sub &= (1 << sh) - 1;
        while (ticks > 0) {
            int64_t room = 0x10000 - t.counter;
            if (ticks < room) { t.counter += (uint32_t)ticks; break; }
            ticks -= room; t.counter = t.reload;
            if (t.ctrl & 0x40) raise_irq(cpu == 0, 3 + i);
            // cascade
            for (int j = i + 1; j < 4; j++) {
                Timer& n = tm_[cpu][j];
                if (!(n.ctrl & 0x80) || !(n.ctrl & 4)) break;
                if (++n.counter < 0x10000) break;
                n.counter = n.reload;
                if (n.ctrl & 0x40) raise_irq(cpu == 0, 3 + j);
            }
        }
    }
}
int64_t NDS::timers_next_irq() const {
    int64_t best = INT64_MAX;
    for (int cpu = 0; cpu < 2; cpu++)
        for (int i = 0; i < 4; i++) {
            const Timer& t = tm_[cpu][i];
            if (!(t.ctrl & 0x80) || (t.ctrl & 4)) continue;
            bool irq = t.ctrl & 0x40;
            for (int j = i + 1; j < 4 && !irq; j++) { const Timer& n = tm_[cpu][j]; if (!(n.ctrl & 0x80) || !(n.ctrl & 4)) break; if (n.ctrl & 0x40) irq = true; }
            if (!irq) continue;
            int sh = kTimerShift[t.ctrl & 3];
            int64_t c = ((int64_t)(0x10000 - t.counter) << sh) - t.sub;
            if (c < best) best = c;
        }
    return best;
}
uint16_t NDS::timer_read(int cpu, int i) { return (uint16_t)tm_[cpu][i].counter; }
void NDS::timer_ctrl_write(int cpu, int i, uint16_t v) {
    Timer& t = tm_[cpu][i];
    if (!(t.ctrl & 0x80) && (v & 0x80)) { t.counter = t.reload; t.sub = 0; }
    t.ctrl = v & 0xC7;
}

// ---------------------------------------------------------------- DMA

void NDS::dma_write_ctrl(int cpu, int ch, uint32_t v) {
    Dma& d = dma_[cpu][ch];
    bool was = d.ctrl & 0x80000000;
    d.ctrl = v;
    if (!was && (v & 0x80000000)) {
        d.isrc = d.src; d.idst = d.dst;
        uint32_t cnt = v & (cpu == 0 ? 0x1FFFFF : (ch == 3 ? 0xFFFF : 0x3FFF));
        if (!cnt) cnt = cpu == 0 ? 0x200000 : (ch == 3 ? 0x10000 : 0x4000);
        d.icount = d.count = cnt;
        int timing = cpu == 0 ? (v >> 27) & 7 : (v >> 28) & 3;
        if (timing == 0) dma_run(cpu, ch);
        else if (cpu == 0 && timing == 7) dma_run(cpu, ch); // geometry FIFO: our FIFO never fills
    }
}

void NDS::dma_trigger(int cpu, int timing) {
    for (int ch = 0; ch < 4; ch++) {
        Dma& d = dma_[cpu][ch];
        if (!(d.ctrl & 0x80000000)) continue;
        int t = cpu == 0 ? (d.ctrl >> 27) & 7 : (d.ctrl >> 28) & 3;
        if (t == timing) dma_run(cpu, ch);
    }
}

void NDS::dma_run(int cpu, int ch) {
    Dma& d = dma_[cpu][ch];
    bool w32 = d.ctrl & (1 << 26);
    int dmode = (d.ctrl >> 21) & 3, smode = (d.ctrl >> 23) & 3;
    int step = w32 ? 4 : 2;
    int timing = cpu == 0 ? (d.ctrl >> 27) & 7 : (d.ctrl >> 28) & 3;
    bool cart = (cpu == 0 && timing == 5) || (cpu == 1 && timing == 2);
    uint32_t n = d.count;
    if (cart) n = std::min<uint32_t>(n, (uint32_t)std::max(0, cart_left_ / 4));
    if (cpu == 0 && (timing == 2 || timing == 3)) {} // hblank/start of display: whole block per trigger
    for (uint32_t i = 0; i < n; i++) {
        if (w32) {
            uint32_t v = cart ? cart_read_data(cpu) : (cpu == 0 ? a9_read32(d.isrc) : a7_read32(d.isrc));
            if (cpu == 0) a9_write32(d.idst, v); else a7_write32(d.idst, v);
        } else {
            uint16_t v = cpu == 0 ? a9_read16(d.isrc) : a7_read16(d.isrc);
            if (cpu == 0) a9_write16(d.idst, v); else a7_write16(d.idst, v);
        }
        if (!cart) { if (smode == 0) d.isrc += step; else if (smode == 1) d.isrc -= step; }
        if (dmode == 0 || dmode == 3) d.idst += step; else if (dmode == 1) d.idst -= step;
    }
    Cpu& c = cpu == 0 ? c9_ : c7_;
    c.time += (int64_t)n * (cpu == 0 ? 2 : 1);
    if (cart) { d.count -= n; if (d.count) return; }
    if ((d.ctrl & (1 << 25)) && timing != 0) {
        d.count = d.icount;
        if (dmode == 3) d.idst = d.dst;
        if (cart && !(d.ctrl & (1 << 30))) {}
    } else d.ctrl &= ~0x80000000u;
    if (d.ctrl & (1 << 30)) raise_irq(cpu == 0, 8 + ch);
}

// ---------------------------------------------------------------- cartridge

void NDS::cart_start(int cpu) {
    uint32_t ctl = romctrl_[0];
    int bs = (ctl >> 24) & 7;
    int len = bs == 0 ? 0 : bs == 7 ? 4 : (0x100 << bs);
    uint8_t c0 = cart_cmd_[0];
    cart_cmd_type_ = c0;
    if (c0 == 0xB7) cart_addr_ = (uint32_t)cart_cmd_[1] << 24 | cart_cmd_[2] << 16 | cart_cmd_[3] << 8 | cart_cmd_[4];
    else if (c0 == 0x00) cart_addr_ = 0;
    cart_left_ = len;
    if (len == 0) {
        romctrl_[0] &= ~0x80800000u;
        if (auxspicnt_ & 0x4000) raise_irq(!exmem_cart_arm7(), 19);
        return;
    }
    romctrl_[0] |= 0x00800000; // data ready
    (void)cpu;
    dma_trigger(exmem_cart_arm7() ? 1 : 0, exmem_cart_arm7() ? 2 : 5);
}

uint32_t NDS::cart_read_data(int cpu) {
    (void)cpu;
    if (cart_left_ <= 0) return 0xFFFFFFFF;
    uint32_t v = 0xFFFFFFFF;
    switch (cart_cmd_type_) {
    case 0xB7: {
        uint32_t a = cart_addr_;
        if (a < 0x8000) a = 0x8000 + (a & 0x1FF);
        a &= rom_mask_;
        v = a + 3 < rom_size_ ? rom_read32(a) : 0xFFFFFFFF;
        cart_addr_ = (cart_addr_ & ~0xFFFu) | ((cart_addr_ + 4) & 0xFFF);
        break;
    }
    case 0x00: v = (cart_addr_ & 0xFFF) + 3 < rom_size_ ? rom_read32(cart_addr_ & 0xFFF) : 0xFFFFFFFF; cart_addr_ += 4; break;
    case 0x90: case 0xB8: v = chip_id_; break;
    default: v = 0xFFFFFFFF; break;
    }
    cart_left_ -= 4;
    if (cart_left_ <= 0) {
        romctrl_[0] &= ~0x80800000u;
        if (auxspicnt_ & 0x4000) raise_irq(!exmem_cart_arm7(), 19);
    }
    return v;
}

void NDS::aux_write(uint8_t v) {
    // one byte of an SPI save-chip transfer; AUXSPICNT bit 6 keeps the chip selected after this byte
    uint8_t out = 0xFF;
    if (aux_state_ == 0) {
        aux_cmd_ = v; aux_addr_ = 0; aux_count_ = 0;
        switch (v) {
        case 0x06: aux_wel_ = true; break;
        case 0x04: aux_wel_ = false; break;
        case 0x05: aux_state_ = 10; break;
        case 0x9F: aux_state_ = 20; break;
        case 0x03: case 0x0B: case 0x02: case 0x0A: case 0xDB: case 0xD8:
            aux_state_ = 1;
            if (save_kind_ == 1) { if (v & 8) aux_addr_ = 0x100; }
            break;
        default: break;
        }
    } else if (aux_state_ == 1) { // address bytes
        int nbytes = save_kind_ == 1 ? 1 : save_addr_bytes_;
        aux_addr_ = (aux_addr_ << 8) | v; aux_count_++;
        if (save_kind_ == 1) aux_addr_ = (aux_addr_ & 0xFF) | (aux_cmd_ & 8 ? 0x100 : 0);
        if (aux_count_ >= nbytes) {
            aux_state_ = 2; aux_count_ = 0;
            if (aux_cmd_ == 0xD8 && save_kind_ == 3) { uint32_t b = aux_addr_ & ~0xFFFFu; for (uint32_t i = 0; i < 0x10000; i++) save_[(b + i) % save_size_] = 0xFF; save_dirty = true; }
            if (aux_cmd_ == 0xDB && save_kind_ == 3) { uint32_t b = aux_addr_ & ~0xFFu; for (uint32_t i = 0; i < 0x100; i++) save_[(b + i) % save_size_] = 0xFF; save_dirty = true; }
            if (aux_cmd_ == 0x0B && save_kind_ == 3) aux_state_ = 3; // dummy byte
        }
    } else if (aux_state_ == 3) {
        aux_state_ = 2;
    } else if (aux_state_ == 2) { // data
        uint32_t a = save_size_ ? aux_addr_ % save_size_ : 0;
        if (aux_cmd_ == 0x03 || aux_cmd_ == 0x0B) out = save_size_ ? save_[a] : 0xFF;
        else if (aux_cmd_ == 0x02 || aux_cmd_ == 0x0A) {
            if (save_size_) {
                if (save_kind_ == 3 && aux_cmd_ == 0x02) save_[a] &= v; // page program clears bits
                else save_[a] = v;
                save_dirty = true;
            }
        }
        aux_addr_++;
        if (save_kind_ == 1) aux_addr_ &= 0x1FF;
    } else if (aux_state_ == 10) {
        out = aux_wel_ ? 2 : 0;
    } else if (aux_state_ == 20) {
        static const uint8_t id[3] = {0x20, 0x40, 0x13};
        out = aux_count_ < 3 ? id[aux_count_] : 0;
        if (save_size_ == (256u << 10)) { static const uint8_t id2[3] = {0x20, 0x40, 0x12}; out = aux_count_ < 3 ? id2[aux_count_] : 0; }
        aux_count_++;
    }
    aux_data_ = out;
    if (!(auxspicnt_ & 0x40)) { if (aux_state_ == 2 && (aux_cmd_ == 0x02 || aux_cmd_ == 0x0A)) aux_wel_ = false; aux_state_ = 0; }
}

// ---------------------------------------------------------------- SPI (power, firmware, touchscreen)

void NDS::spi_write(uint8_t v) {
    int dev = (spicnt_ >> 8) & 3;
    if (!(spicnt_ & 0x8000)) return;
    if (spi_dev_ != dev) { spi_dev_ = dev; fw_state_ = 0; pm_state_ = 0; tsc_byte_ = 0; }
    uint8_t out = 0;
    if (dev == 0) { // power management
        if (pm_state_ == 0) { pm_reg_ = v; pm_state_ = 1; }
        else {
            int reg = pm_reg_ & 7;
            if (pm_reg_ & 0x80) out = reg == 1 ? 0 : pm_regs_[reg];
            else { pm_regs_[reg] = v; if (reg == 0 && (v & 0x40)) { /* system power off */ } }
            pm_state_ = 0;
        }
    } else if (dev == 1) { // firmware flash
        if (fw_state_ == 0) {
            fw_cmd_ = v; fw_addr_ = 0;
            if (v == 0x03 || v == 0x0B || v == 0x0A || v == 0x02 || v == 0xDB) fw_state_ = 1;
            else if (v == 0x05) fw_state_ = 10;
            else if (v == 0x9F) fw_state_ = 20;
            else if (v == 0x06) fw_wel_ = true;
            else if (v == 0x04) fw_wel_ = false;
        } else if (fw_state_ >= 1 && fw_state_ <= 3) {
            fw_addr_ = (fw_addr_ << 8) | v;
            fw_state_++;
            if (fw_state_ == 4 && fw_cmd_ == 0x0B) fw_state_ = 5;
        } else if (fw_state_ == 5) fw_state_ = 4;
        else if (fw_state_ == 4) {
            uint32_t a = fw_addr_ & 0x3FFFF;
            if (fw_cmd_ == 0x03 || fw_cmd_ == 0x0B) out = firmware_[a];
            else if (fw_cmd_ == 0x0A || fw_cmd_ == 0x02) { if (fw_wel_) firmware_[a] = v; }
            fw_addr_++;
        } else if (fw_state_ == 10) out = fw_wel_ ? 2 : 0;
        else if (fw_state_ == 20) { static const uint8_t id[3] = {0x20, 0x40, 0x12}; out = id[std::min(tsc_byte_, 2)]; tsc_byte_++; }
    } else if (dev == 2) { // touchscreen controller
        if (v & 0x80) {
            tsc_ctrl_ = v;
            int ch = (v >> 4) & 7;
            uint16_t val = 0;
            switch (ch) {
            case 1: val = touch_down_ ? (uint16_t)(touch_y_ * 16 + 8) : 0xFFF; break; // Y
            case 5: val = touch_down_ ? (uint16_t)(touch_x_ * 16 + 8) : 0; break;     // X
            case 0: val = 0x320; break;  // temperature
            case 7: val = 0x8A0; break;
            case 6: val = 0x800; break;  // microphone (silence)
            case 3: case 4: val = touch_down_ ? 0x200 : 0; break; // pressure
            default: val = 0; break;
            }
            if (v & 8) val >>= 4; // 8-bit mode
            tsc_val_ = val;
            tsc_byte_ = 0;
            out = 0;
        } else {
            if (tsc_ctrl_ & 8) out = tsc_byte_ == 0 ? (uint8_t)(tsc_val_ >> 1) : (uint8_t)(tsc_val_ << 7);
            else out = tsc_byte_ == 0 ? (uint8_t)(tsc_val_ >> 5) : (uint8_t)(tsc_val_ << 3);
            tsc_byte_++;
        }
    }
    spi_data_ = out;
    if (!(spicnt_ & 0x0800)) { spi_dev_ = -1; fw_state_ = 0; pm_state_ = 0; }
    if (spicnt_ & 0x4000) raise_irq(false, 23);
}

// ---------------------------------------------------------------- RTC

static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

void NDS::rtc_latch() {
    time_t t = rtc_fixed ? (time_t)(rtc_fixed + frames / 60) : time(nullptr);
    t += rtc_offset_;
    struct tm tmv; localtime_r(&t, &tmv);
    rtc_buf_[0] = bcd(tmv.tm_year % 100); rtc_buf_[1] = bcd(tmv.tm_mon + 1); rtc_buf_[2] = bcd(tmv.tm_mday);
    rtc_buf_[3] = bcd(tmv.tm_wday);
    int hr = tmv.tm_hour;
    if (rtc_stat1_ & 2) rtc_buf_[4] = bcd(hr) | (hr >= 12 ? 0x40 : 0);
    else rtc_buf_[4] = bcd(hr % 12) | (hr >= 12 ? 0x40 : 0);
    rtc_buf_[5] = bcd(tmv.tm_min); rtc_buf_[6] = bcd(tmv.tm_sec);
}

static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
void NDS::rtc_set_time(bool time_only) {
    // the game set the clock: keep the difference to the host clock (like the real RTC keeps running)
    time_t t = rtc_fixed ? (time_t)(rtc_fixed + frames / 60) : time(nullptr);
    t += rtc_offset_;
    struct tm tmv; localtime_r(&t, &tmv);
    const uint8_t* w = rtc_wbuf_;
    if (!time_only) { tmv.tm_year = 100 + unbcd(w[0]); tmv.tm_mon = unbcd(w[1] & 0x1F) - 1; tmv.tm_mday = unbcd(w[2] & 0x3F); w += 4; }
    int hr = unbcd(w[0] & 0x3F);
    if (!(rtc_stat1_ & 2) && (w[0] & 0x40) && hr < 12) hr += 12;
    tmv.tm_hour = hr; tmv.tm_min = unbcd(w[1] & 0x7F); tmv.tm_sec = unbcd(w[2] & 0x7F); tmv.tm_isdst = -1;
    time_t want = mktime(&tmv);
    if (want != (time_t)-1) rtc_offset_ += (int64_t)(want - t);
}
void NDS::rtc_write(uint8_t v) {
    bool cs = v & 4, sck = v & 2, dat = v & 1;
    bool was_cs = rtc_reg_ & 4, was_sck = rtc_reg_ & 2;
    if (!cs) {
        if (was_cs && rtc_state_ == 3) {
            int cmd = (rtc_cmd_ >> 4) & 7;
            if ((cmd == 2 && rtc_idx_ >= 7) || (cmd == 3 && rtc_idx_ >= 3)) rtc_set_time(cmd == 3);
        }
        if (was_cs && rtc_log_) {
            fprintf(stderr, "RTC f%llu cmd %02X %s n=%d:", (unsigned long long)frames, rtc_cmd_, (rtc_cmd_ & 0x80) ? "read" : "write", rtc_idx_);
            const uint8_t* b = (rtc_cmd_ & 0x80) ? rtc_buf_ : rtc_wbuf_;
            for (int i = 0; i < 7; i++) fprintf(stderr, " %02X", b[i]);
            fprintf(stderr, "\n");
        }
        rtc_state_ = 0; rtc_reg_ = v; return;
    }
    if (!was_cs && cs) { rtc_state_ = 1; rtc_bit_ = 0; rtc_byte_ = 0; rtc_idx_ = 0; }
    if (!was_sck && sck) { // rising edge: one bit
        if (rtc_state_ == 1) { // command, collected LSB first
            rtc_byte_ |= (uint8_t)(dat << rtc_bit_);
            if (++rtc_bit_ == 8) {
                uint8_t c = rtc_byte_;
                if ((c & 0x0F) != 0x06) { uint8_t r = 0; for (int i = 0; i < 8; i++) if (c & (1 << i)) r |= 0x80 >> i; c = r; }
                rtc_cmd_ = c; rtc_bit_ = 0; rtc_byte_ = 0; rtc_idx_ = 0;
                int cmd = (c >> 4) & 7;
                if (c & 0x80) { // read
                    rtc_state_ = 2;
                    if (cmd == 2) rtc_latch();
                    else if (cmd == 3) { rtc_latch(); rtc_buf_[0] = rtc_buf_[4]; rtc_buf_[1] = rtc_buf_[5]; rtc_buf_[2] = rtc_buf_[6]; }
                    else if (cmd == 0) rtc_buf_[0] = rtc_stat1_;
                    else if (cmd == 4) rtc_buf_[0] = rtc_stat2_;
                    else std::memset(rtc_buf_, 0, sizeof rtc_buf_);
                    rtc_out_ = rtc_buf_[0] & 1; // first data bit is ready right after the command
                } else rtc_state_ = 3;
            }
        } else if (rtc_state_ == 2) { // read: the game samples the bit while SCK is low, so present the next one now
            if (++rtc_bit_ == 8) { rtc_bit_ = 0; rtc_idx_++; }
            rtc_out_ = (rtc_buf_[rtc_idx_ & 7] >> rtc_bit_) & 1;
        } else if (rtc_state_ == 3) {
            rtc_byte_ |= (uint8_t)(dat << rtc_bit_);
            if (++rtc_bit_ == 8) {
                int cmd = (rtc_cmd_ >> 4) & 7;
                if (cmd == 0 && rtc_idx_ == 0) { rtc_stat1_ = (rtc_stat1_ & 0xF0) | (rtc_byte_ & 0x0E); if (rtc_byte_ & 1) rtc_stat1_ &= 0x7F; }
                if (cmd == 4 && rtc_idx_ == 0) rtc_stat2_ = rtc_byte_;
                if (rtc_idx_ < 8) rtc_wbuf_[rtc_idx_] = rtc_byte_;
                rtc_bit_ = 0; rtc_byte_ = 0; rtc_idx_++;
            }
        }
    }
    rtc_reg_ = v;
}

// ---------------------------------------------------------------- ARM9 I/O

uint8_t NDS::io9_read8(uint32_t a) {
    uint32_t o = a & 0xFFFFFF;
    if (o == 0x100000 || o == 0x100010) { uint32_t v = io9_read32(a & ~3u); return (v >> ((a & 3) * 8)) & 0xFF; }
    uint16_t v = io9_read16(a & ~1u);
    return (a & 1) ? v >> 8 : v & 0xFF;
}
uint16_t NDS::io9_read16(uint32_t a) {
    uint32_t o = a & 0xFFFFFE;
    if (o < 0x60 && o != 4 && o != 6) return eng_[0].r16(o);
    if (o >= 0x1000 && o < 0x1060) return eng_[1].r16(o - 0x1000);
    if (o == 0x106C) return eng_[1].r16(0x6C);
    switch (o) {
    case 0x004: return dispstat_[0];
    case 0x006: return (uint16_t)line_;
    case 0x060: return gpu3d_.disp3dcnt;
    case 0x064: return dispcapcnt_ & 0xFFFF;
    case 0x066: return dispcapcnt_ >> 16;
    case 0x06C: return eng_[0].r16(0x6C);
    case 0x130: return (uint16_t)(~keys_ & 0x3FF);
    case 0x132: return keycnt_[0];
    case 0x180: return ipc_sync_read(true);
    case 0x184: return fifocnt_read(true);
    case 0x1A0: return auxspicnt_;
    case 0x1A2: return aux_data_;
    case 0x1A4: return romctrl_[0] & 0xFFFF;
    case 0x1A6: return romctrl_[0] >> 16;
    case 0x204: return exmemcnt_;
    case 0x208: return (uint16_t)irq9_.ime;
    case 0x210: return irq9_.ie & 0xFFFF; case 0x212: return irq9_.ie >> 16;
    case 0x214: return irq9_.if_ & 0xFFFF; case 0x216: return irq9_.if_ >> 16;
    case 0x240: return (uint16_t)(vramcnt_[0] | vramcnt_[1] << 8);
    case 0x242: return (uint16_t)(vramcnt_[2] | vramcnt_[3] << 8);
    case 0x244: return (uint16_t)(vramcnt_[4] | vramcnt_[5] << 8);
    case 0x246: return (uint16_t)(vramcnt_[6] | wramcnt_ << 8);
    case 0x248: return (uint16_t)(vramcnt_[7] | vramcnt_[8] << 8);
    case 0x280: return divcnt_;
    case 0x2B0: return sqrtcnt_;
    case 0x300: return postflg9_;
    case 0x304: return powcnt1_;
    default: break;
    }
    if (o >= 0xB0 && o < 0xE0) { int ch = (o - 0xB0) / 12, r = (o - 0xB0) % 12; const Dma& d = dma_[0][ch];
        uint32_t v = r < 4 ? d.src : r < 8 ? d.dst : d.ctrl; return (r & 2) ? v >> 16 : v & 0xFFFF; }
    if (o >= 0xE0 && o < 0xF0) { uint32_t v = dmafill_[(o - 0xE0) / 4]; return (o & 2) ? v >> 16 : v & 0xFFFF; }
    if (o >= 0x100 && o < 0x110) { int i = (o - 0x100) / 4; return (o & 2) ? tm_[0][i].ctrl : timer_read(0, i); }
    if (o >= 0x290 && o < 0x2B0) {
        int64_t v = o < 0x298 ? div_num_ : o < 0x2A0 ? div_den_ : o < 0x2A8 ? div_res_ : div_rem_;
        return (uint16_t)((uint64_t)v >> ((o & 6) * 8));
    }
    if (o >= 0x2B4 && o < 0x2B8) return (uint16_t)(sqrt_res_ >> ((o & 2) * 8));
    if (o >= 0x2B8 && o < 0x2C0) return (uint16_t)(sqrt_param_ >> ((o & 6) * 8));
    if (o >= 0x320 && o < 0x700) { uint32_t v = gpu3d_.read_reg(a & ~3u); return (o & 2) ? v >> 16 : v & 0xFFFF; }
    return 0;
}
uint32_t NDS::io9_read32(uint32_t a) {
    uint32_t o = a & 0xFFFFFC;
    if (o == 0x100000) return fifo_recv(true);
    if (o == 0x100010) return exmem_cart_arm7() ? 0 : cart_read_data(0);
    if (o >= 0x320 && o < 0x700) return gpu3d_.read_reg(a);
    if (o == 0x1A4) return romctrl_[0];
    return io9_read16(a) | (uint32_t)io9_read16(a + 2) << 16;
}

void NDS::io9_write8(uint32_t a, uint8_t v) {
    uint32_t o = a & 0xFFFFFF;
    if (o < 0x70 && o != 4 && o != 5 && o != 6 && o != 7 && !(o >= 0x60 && o < 0x6C)) { eng_[0].write8(o, v); return; }
    if (o >= 0x1000 && o < 0x1070) { eng_[1].write8(o - 0x1000, v); return; }
    if (o >= 0x240 && o <= 0x249 && o != 0x247) { vramcnt_[o == 0x248 ? 7 : o == 0x249 ? 8 : o - 0x240] = v; vram_remap(); return; }
    switch (o) {
    case 0x247: wramcnt_ = v & 3; return;
    case 0x1A8: case 0x1A9: case 0x1AA: case 0x1AB: case 0x1AC: case 0x1AD: case 0x1AE: case 0x1AF:
        if (!exmem_cart_arm7()) cart_cmd_[o - 0x1A8] = v; return;
    case 0x1A2: if (!exmem_cart_arm7()) aux_write(v); return;
    case 0x208: irq9_.ime = v & 1; return;
    case 0x300: postflg9_ = (postflg9_ & 1) | (v & 2); return;
    default: break;
    }
    // everything else through 16-bit
    uint16_t cur = io9_read16(a & ~1u);
    uint16_t nv = (a & 1) ? (uint16_t)((cur & 0xFF) | v << 8) : (uint16_t)((cur & 0xFF00) | v);
    if (o >= 0x214 && o < 0x218) { uint32_t m = (uint32_t)v << ((o - 0x214) * 8); irq9_.if_ &= ~m; return; }
    io9_write16(a & ~1u, nv);
}

void NDS::io9_write16(uint32_t a, uint16_t v) {
    uint32_t o = a & 0xFFFFFE;
    if ((o < 0x60 && o != 4 && o != 6) || o == 0x6C) { eng_[0].write8(o, v & 0xFF); eng_[0].write8(o + 1, v >> 8); return; }
    if ((o >= 0x1000 && o < 0x1060) || o == 0x106C) { eng_[1].write8(o - 0x1000, v & 0xFF); eng_[1].write8(o - 0x1000 + 1, v >> 8); return; }
    if (o >= 0x240 && o < 0x24A) { io9_write8(a, v & 0xFF); io9_write8(a + 1, v >> 8); return; }
    switch (o) {
    case 0x004: dispstat_[0] = (uint16_t)((dispstat_[0] & 7) | (v & 0xFFB8)); return;
    case 0x006: write_vcount(v); return;
    case 0x060: gpu3d_.disp3dcnt = (uint16_t)((gpu3d_.disp3dcnt & 0x3000 & ~(v & 0x3000)) | (v & 0x4FFF)); return;
    case 0x064: dispcapcnt_ = (dispcapcnt_ & 0xFFFF0000) | v; return;
    case 0x066: dispcapcnt_ = (dispcapcnt_ & 0xFFFF) | (uint32_t)v << 16; return;
    case 0x132: keycnt_[0] = v; return;
    case 0x180: ipc_sync_write(true, v); return;
    case 0x184: fifocnt_write(true, v); return;
    case 0x1A0: if (!exmem_cart_arm7()) auxspicnt_ = (uint16_t)((auxspicnt_ & 0x80) | (v & 0xE043)); return;
    case 0x1A2: if (!exmem_cart_arm7()) aux_write(v & 0xFF); return;
    case 0x1A4: if (!exmem_cart_arm7()) romctrl_[0] = (romctrl_[0] & 0xFFFF0000) | v; return;
    case 0x1A6: if (!exmem_cart_arm7()) { romctrl_[0] = (romctrl_[0] & 0x00800000) | ((uint32_t)v << 16 & ~0x00800000u) | (romctrl_[0] & 0xFFFF); if (v & 0x8000) cart_start(0); } return;
    case 0x1A8: case 0x1AA: case 0x1AC: case 0x1AE: if (!exmem_cart_arm7()) { cart_cmd_[o - 0x1A8] = v & 0xFF; cart_cmd_[o - 0x1A7] = v >> 8; } return;
    case 0x204: exmemcnt_ = v; return;
    case 0x208: irq9_.ime = v & 1; return;
    case 0x210: irq9_.ie = (irq9_.ie & 0xFFFF0000) | v; return;
    case 0x212: irq9_.ie = (irq9_.ie & 0xFFFF) | (uint32_t)v << 16; return;
    case 0x214: irq9_.if_ &= ~(uint32_t)v; return;
    case 0x216: irq9_.if_ &= ~((uint32_t)v << 16); return;
    case 0x280: divcnt_ = v & 3; do_div(); return;
    case 0x2B0: sqrtcnt_ = v & 1; do_sqrt(); return;
    case 0x300: postflg9_ = (postflg9_ & 1) | (v & 2); return;
    case 0x304: powcnt1_ = v & 0x820F; return;
    default: break;
    }
    if (o >= 0xB0 && o < 0xE0) {
        int ch = (o - 0xB0) / 12, r = (o - 0xB0) % 12; Dma& d = dma_[0][ch];
        if (r < 4) d.src = (r & 2) ? (d.src & 0xFFFF) | (uint32_t)v << 16 : (d.src & 0xFFFF0000) | v;
        else if (r < 8) d.dst = (r & 2) ? (d.dst & 0xFFFF) | (uint32_t)v << 16 : (d.dst & 0xFFFF0000) | v;
        else if (r == 8) d.ctrl = (d.ctrl & 0xFFFF0000) | v;
        else dma_write_ctrl(0, ch, (d.ctrl & 0xFFFF) | (uint32_t)v << 16);
        return;
    }
    if (o >= 0xE0 && o < 0xF0) { uint32_t& f = dmafill_[(o - 0xE0) / 4]; f = (o & 2) ? (f & 0xFFFF) | (uint32_t)v << 16 : (f & 0xFFFF0000) | v; return; }
    if (o >= 0x100 && o < 0x110) { int i = (o - 0x100) / 4; if (o & 2) timer_ctrl_write(0, i, v); else tm_[0][i].reload = v; return; }
    if (o >= 0x290 && o < 0x2A0) {
        int64_t& t = o < 0x298 ? div_num_ : div_den_;
        int sh = (o & 6) * 8; t = (int64_t)(((uint64_t)t & ~(0xFFFFull << sh)) | ((uint64_t)v << sh));
        do_div(); return;
    }
    if (o >= 0x2B8 && o < 0x2C0) { int sh = (o & 6) * 8; sqrt_param_ = (sqrt_param_ & ~(0xFFFFull << sh)) | ((uint64_t)v << sh); do_sqrt(); return; }
    if (o >= 0x320 && o < 0x700) {
        if (o >= 0x400 && o < 0x600) return; // 16-bit writes to the geometry ports are not supported by hardware
        gpu3d_.write_reg8(a, v & 0xFF); gpu3d_.write_reg8(a + 1, v >> 8); return;
    }
}

void NDS::io9_write32(uint32_t a, uint32_t v) {
    uint32_t o = a & 0xFFFFFC;
    if (o == 0x188) { fifo_send(true, v); return; }
    if (o >= 0x400 && o < 0x440) { gpu3d_.write_fifo(v); return; }
    if (o >= 0x440 && o < 0x600) { gpu3d_.write_cmd_port(a, v); return; }
    if (o >= 0xB0 && o < 0xE0 && ((o - 0xB0) % 12) == 8) { int ch = (o - 0xB0) / 12; dma_write_ctrl(0, ch, v); return; }
    if (o == 0x1A4) { if (!exmem_cart_arm7()) { romctrl_[0] = (romctrl_[0] & 0x00800000) | (v & ~0x00800000u); if (v & 0x80000000) cart_start(0); } return; }
    if (o == 0x1A0) { io9_write16(a, v & 0xFFFF); io9_write16(a + 2, v >> 16); return; }
    if (o == 0x214) { irq9_.if_ &= ~v; return; }
    if (o == 0x210) { irq9_.ie = v; return; }
    if (o >= 0x320 && o < 0x700) { for (int i = 0; i < 4; i++) gpu3d_.write_reg8(a + i, (v >> (8 * i)) & 0xFF); return; }
    io9_write16(a, v & 0xFFFF); io9_write16(a + 2, v >> 16);
}

// ---------------------------------------------------------------- ARM7 I/O

uint8_t NDS::io7_read8(uint32_t a) {
    uint32_t o = a & 0xFFFFFF;
    if (o >= 0x400 && o < 0x520) return spu_.read8(a);
    if (o == 0x138) return (uint8_t)((rtc_reg_ & 0x76) | (rtc_state_ == 2 ? (rtc_out_ ? 1 : 0) : (rtc_reg_ & 1)));
    if (o == 0x240) { uint8_t s = 0; if ((vramcnt_[2] & 0x87) == 0x82) s |= 1; if ((vramcnt_[3] & 0x87) == 0x82) s |= 2; return s; }
    if (o == 0x241) return wramcnt_;
    if (o == 0x300) return postflg7_;
    if (o == 0x301) return haltcnt_;
    if (o == 0x100000 || o == 0x100010) { uint32_t v = io7_read32(a & ~3u); return (v >> ((a & 3) * 8)) & 0xFF; }
    uint16_t v = io7_read16(a & ~1u);
    return (a & 1) ? v >> 8 : v & 0xFF;
}
uint16_t NDS::io7_read16(uint32_t a) {
    uint32_t o = a & 0xFFFFFE;
    if (o >= 0x400 && o < 0x520) return (uint16_t)(spu_.read8(a) | spu_.read8(a + 1) << 8);
    if (o >= 0x800000) return wifi_.read16(a);
    switch (o) {
    case 0x004: return dispstat_[1];
    case 0x006: return (uint16_t)line_;
    case 0x130: return (uint16_t)(~keys_ & 0x3FF);
    case 0x132: return keycnt_[1];
    case 0x134: return rcnt_;
    case 0x136: {
        uint16_t v = 0x7F;
        if (keys_ & KeyX) v &= ~1; if (keys_ & KeyY) v &= ~2;
        if (touch_down_) v &= ~0x40;
        if (lid_closed_) v |= 0x80;
        return v;
    }
    case 0x138: return io7_read8(a);
    case 0x180: return ipc_sync_read(false);
    case 0x184: return fifocnt_read(false);
    case 0x1A0: return auxspicnt_;
    case 0x1A2: return aux_data_;
    case 0x1A4: return romctrl_[0] & 0xFFFF;
    case 0x1A6: return romctrl_[0] >> 16;
    case 0x1C0: return spicnt_;
    case 0x1C2: return spi_data_;
    case 0x204: return (uint16_t)((exmemcnt_ & 0xFF80) | (exmem7_ & 0x7F));
    case 0x208: return (uint16_t)irq7_.ime;
    case 0x210: return irq7_.ie & 0xFFFF; case 0x212: return irq7_.ie >> 16;
    case 0x214: return irq7_.if_ & 0xFFFF; case 0x216: return irq7_.if_ >> 16;
    case 0x240: return (uint16_t)(io7_read8(a) | io7_read8(a + 1) << 8);
    case 0x300: return (uint16_t)(postflg7_ | haltcnt_ << 8);
    case 0x304: return powcnt2_;
    default: break;
    }
    if (o >= 0xB0 && o < 0xE0) { int ch = (o - 0xB0) / 12, r = (o - 0xB0) % 12; const Dma& d = dma_[1][ch];
        uint32_t v = r < 4 ? d.src : r < 8 ? d.dst : d.ctrl; return (r & 2) ? v >> 16 : v & 0xFFFF; }
    if (o >= 0x100 && o < 0x110) { int i = (o - 0x100) / 4; return (o & 2) ? tm_[1][i].ctrl : timer_read(1, i); }
    return 0;
}
uint32_t NDS::io7_read32(uint32_t a) {
    uint32_t o = a & 0xFFFFFC;
    if (o == 0x100000) return fifo_recv(false);
    if (o == 0x100010) return exmem_cart_arm7() ? cart_read_data(1) : 0;
    if (o == 0x1A4) return romctrl_[0];
    if (o >= 0x400 && o < 0x520) return spu_.read8(a) | spu_.read8(a + 1) << 8 | spu_.read8(a + 2) << 16 | (uint32_t)spu_.read8(a + 3) << 24;
    return io7_read16(a) | (uint32_t)io7_read16(a + 2) << 16;
}

void NDS::io7_write8(uint32_t a, uint8_t v) {
    uint32_t o = a & 0xFFFFFF;
    if (o >= 0x400 && o < 0x520) { spu_.write8(a, v); return; }
    if (o >= 0x800000) return;
    switch (o) {
    case 0x138: rtc_write(v); return;
    case 0x1A8: case 0x1A9: case 0x1AA: case 0x1AB: case 0x1AC: case 0x1AD: case 0x1AE: case 0x1AF:
        if (exmem_cart_arm7()) cart_cmd_[o - 0x1A8] = v; return;
    case 0x1A2: if (exmem_cart_arm7()) aux_write(v); return;
    case 0x1C2: spi_write(v); return;
    case 0x208: irq7_.ime = v & 1; return;
    case 0x300: postflg7_ |= v & 1; return;
    case 0x301: {
        haltcnt_ = v;
        int mode = (v >> 6) & 3;
        if (mode == 2 || mode == 3) c7_.halted = true; // halt (sleep treated as halt)
        return;
    }
    default: break;
    }
    if (o >= 0x214 && o < 0x218) { uint32_t m = (uint32_t)v << ((o - 0x214) * 8); irq7_.if_ &= ~m; return; }
    uint16_t cur = io7_read16(a & ~1u);
    uint16_t nv = (a & 1) ? (uint16_t)((cur & 0xFF) | v << 8) : (uint16_t)((cur & 0xFF00) | v);
    io7_write16(a & ~1u, nv);
}

void NDS::io7_write16(uint32_t a, uint16_t v) {
    uint32_t o = a & 0xFFFFFE;
    if (o >= 0x400 && o < 0x520) { spu_.write8(a, v & 0xFF); spu_.write8(a + 1, v >> 8); return; }
    if (o >= 0x800000) { wifi_.write16(a, v); return; }
    switch (o) {
    case 0x004: dispstat_[1] = (uint16_t)((dispstat_[1] & 7) | (v & 0xFFB8)); return;
    case 0x006: write_vcount(v); return;
    case 0x132: keycnt_[1] = v; return;
    case 0x134: rcnt_ = v; return;
    case 0x138: rtc_write(v & 0xFF); return;
    case 0x180: ipc_sync_write(false, v); return;
    case 0x184: fifocnt_write(false, v); return;
    case 0x1A0: if (exmem_cart_arm7()) auxspicnt_ = (uint16_t)((auxspicnt_ & 0x80) | (v & 0xE043)); return;
    case 0x1A2: if (exmem_cart_arm7()) aux_write(v & 0xFF); return;
    case 0x1A4: if (exmem_cart_arm7()) romctrl_[0] = (romctrl_[0] & 0xFFFF0000) | v; return;
    case 0x1A6: if (exmem_cart_arm7()) { romctrl_[0] = (romctrl_[0] & 0x00800000) | ((uint32_t)v << 16 & ~0x00800000u) | (romctrl_[0] & 0xFFFF); if (v & 0x8000) cart_start(1); } return;
    case 0x1A8: case 0x1AA: case 0x1AC: case 0x1AE: if (exmem_cart_arm7()) { cart_cmd_[o - 0x1A8] = v & 0xFF; cart_cmd_[o - 0x1A7] = v >> 8; } return;
    case 0x1C0: spicnt_ = (uint16_t)(v & 0xCF03); return;
    case 0x1C2: spi_write(v & 0xFF); return;
    case 0x204: exmem7_ = v & 0x7F; return;
    case 0x208: irq7_.ime = v & 1; return;
    case 0x210: irq7_.ie = (irq7_.ie & 0xFFFF0000) | v; return;
    case 0x212: irq7_.ie = (irq7_.ie & 0xFFFF) | (uint32_t)v << 16; return;
    case 0x214: irq7_.if_ &= ~(uint32_t)v; return;
    case 0x216: irq7_.if_ &= ~((uint32_t)v << 16); return;
    case 0x300: io7_write8(a, v & 0xFF); io7_write8(a + 1, v >> 8); return;
    case 0x304: powcnt2_ = v & 3; return;
    default: break;
    }
    if (o >= 0xB0 && o < 0xE0) {
        int ch = (o - 0xB0) / 12, r = (o - 0xB0) % 12; Dma& d = dma_[1][ch];
        if (r < 4) d.src = (r & 2) ? (d.src & 0xFFFF) | (uint32_t)v << 16 : (d.src & 0xFFFF0000) | v;
        else if (r < 8) d.dst = (r & 2) ? (d.dst & 0xFFFF) | (uint32_t)v << 16 : (d.dst & 0xFFFF0000) | v;
        else if (r == 8) d.ctrl = (d.ctrl & 0xFFFF0000) | v;
        else dma_write_ctrl(1, ch, (d.ctrl & 0xFFFF) | (uint32_t)v << 16);
        return;
    }
    if (o >= 0x100 && o < 0x110) { int i = (o - 0x100) / 4; if (o & 2) timer_ctrl_write(1, i, v); else tm_[1][i].reload = v; return; }
}

void NDS::io7_write32(uint32_t a, uint32_t v) {
    uint32_t o = a & 0xFFFFFC;
    if (o == 0x188) { fifo_send(false, v); return; }
    if (o >= 0xB0 && o < 0xE0 && ((o - 0xB0) % 12) == 8) { int ch = (o - 0xB0) / 12; dma_write_ctrl(1, ch, v); return; }
    if (o == 0x1A4) { if (exmem_cart_arm7()) { romctrl_[0] = (romctrl_[0] & 0x00800000) | (v & ~0x00800000u); if (v & 0x80000000) cart_start(1); } return; }
    if (o == 0x214) { irq7_.if_ &= ~v; return; }
    if (o == 0x210) { irq7_.ie = v; return; }
    if (o >= 0x400 && o < 0x520) { for (int i = 0; i < 4; i++) spu_.write8(a + i, (v >> (8 * i)) & 0xFF); return; }
    io7_write16(a, v & 0xFFFF); io7_write16(a + 2, v >> 16);
}

// ---------------------------------------------------------------- input

void NDS::set_keys(uint16_t pressed) {
    keys_ = pressed;
    for (int c = 0; c < 2; c++) {
        uint16_t kc = keycnt_[c];
        if (!(kc & 0x4000)) continue;
        uint16_t sel = kc & 0x3FF, k = pressed & 0x3FF;
        bool hit = (kc & 0x8000) ? (k & sel) == sel : (k & sel) != 0;
        if (hit) raise_irq(c == 0, 12);
    }
}
void NDS::set_touch(bool down, int x, int y) {
    touch_down_ = down; touch_x_ = std::clamp(x, 0, 255); touch_y_ = std::clamp(y, 0, 191);
}

// ---------------------------------------------------------------- timing

void NDS::run_until(int64_t t) {
    while (now_ < t) {
        int64_t slice = std::min<int64_t>(t - now_, 16);
        // both CPUs asleep with nothing to wake them before the next timer interrupt or line event: jump there
        // in one step (same result as many small slices: nothing can happen in between)
        if (c9_.halted && c7_.halted && !irq_wake(true) && !irq_wake(false) && wifi_.quiet() && fast_halt) {
            int64_t nt = timers_next_irq();
            slice = std::max<int64_t>(1, std::min<int64_t>(t - now_, nt));
        }
        int64_t end = now_ + slice;
        // ARM9 runs at twice the system clock
        while (c9_.time < end * 2) {
            if (c9_.halted && !irq_wake(true)) { c9_.time = end * 2; break; }
            int c = c9_.step();
            c9_.time += c;
            if (c9_.idle) { c9_.idle = false; if (c9_.time < end * 2) c9_.time = end * 2; }
        }
        while (c7_.time < end) {
            if (c7_.halted && !irq_wake(false)) { c7_.time = end; break; }
            int c = c7_.step();
            c7_.time += c;
            if (c7_.idle) { c7_.idle = false; if (c7_.time < end) c7_.time = end; }
        }
        timers_run(0, (int)slice); timers_run(1, (int)slice);
        spu_.run((int)slice);
        wifi_.run((int)slice);
        now_ = end;
    }
}

void NDS::line_start() {
    // VCOUNT match
    for (int c = 0; c < 2; c++) {
        uint16_t& ds = dispstat_[c];
        int match = (ds >> 8) | ((ds & 0x80) << 1);
        if (line_ == match) { ds |= 4; if (ds & 0x20) raise_irq(c == 0, 2); } else ds &= ~4;
    }
    if (line_ == 192) vblank();
    if (line_ == 262) { dispstat_[0] &= ~1; dispstat_[1] &= ~1; }
    if (line_ < 192) {
        dma_trigger(0, 3); // start of display
    }
    if (line_ == 0) {
        eng_[0].latch_affine(); eng_[1].latch_affine();
        // frame skip: keep drawing when a display capture runs (its picture lands in VRAM the game uses later)
        draw_now_ = !skip_draw || (dispcapcnt_ & 0x80000000u);
#ifdef __EMSCRIPTEN__
        if (draw_now_) gpu3d_.render();
#else
        auto t0 = std::chrono::steady_clock::now(); gpu3d_.render(); prof_3d += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
#endif
    }
    gpu3d_.check_irq();
}

void NDS::hblank() {
    for (int c = 0; c < 2; c++) { dispstat_[c] |= 2; if (dispstat_[c] & 0x10) raise_irq(c == 0, 1); }
    if (line_ < 192) {
        thread_local uint32_t la[256], lb[256];
#ifdef __EMSCRIPTEN__
        if (!draw_now_) { dma_trigger(0, 2); return; }
        eng_[0].render_line(line_, la);
        eng_[1].render_line(line_, lb);
        capture_line(line_, la);
#else
        auto t1 = std::chrono::steady_clock::now();
        eng_[0].render_line(line_, la);
        eng_[1].render_line(line_, lb);
        capture_line(line_, la);
        prof_2d += std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
#endif
        bool a_top = powcnt1_ & 0x8000;
        uint32_t* top = fb_[0].data() + line_ * 256; uint32_t* bot = fb_[1].data() + line_ * 256;
        std::memcpy(a_top ? top : bot, la, sizeof la);
        std::memcpy(a_top ? bot : top, lb, sizeof lb);
        dma_trigger(0, 2);
    }
}

void NDS::vblank() {
    for (int c = 0; c < 2; c++) { dispstat_[c] |= 1; if (dispstat_[c] & 8) raise_irq(c == 0, 0); }
    dma_trigger(0, 1); dma_trigger(1, 1);
    gpu3d_.vblank();
    if (capturing_) { capturing_ = false; dispcapcnt_ &= ~0x80000000u; }
}

void NDS::run_frame() {
    while (!step_to(INT64_MAX)) {}
}

// VCOUNT is writable so linked consoles can line up their frames (GBATEK: only during lines 202..212)
void NDS::write_vcount(uint16_t v) {
    int nl = v & 0x1FF;
    if (wifi_.log & 2) fprintf(stderr, "[vcount%d] write %d at line %d\n", wifi_.air_id, nl, line_);
    if (nl >= 263 || line_ < 202 || line_ > 212 || nl < 202 || nl > 212) return;
    int64_t line_start_time = frame_start_ + (int64_t)line_ * 2130;
    frame_start_ = line_start_time - (int64_t)nl * 2130;
    ev_ = (ev_ & 1) ? 2 * nl + 1 : 2 * (nl + 1);
    line_ = nl;
}

bool NDS::step_to(int64_t t) {
    // events: 2*line = line start, 2*line+1 = hblank, 526 = end of frame
    for (;;) {
        if (now_ >= ev_time_) {
            if (ev_ == 0) frame_start_ = now_;
            if (ev_ == 526) {
                line_ = 0; frames++; run_cheats();
                ev_ = 0; ev_time_ = now_;
                return true;
            }
            int line = ev_ >> 1;
            if (!(ev_ & 1)) {
                line_ = line;
                for (int c = 0; c < 2; c++) dispstat_[c] &= ~2;
                line_start();
                ev_time_ = frame_start_ + (int64_t)line * 2130 + 1536;
            } else {
                hblank();
                ev_time_ = frame_start_ + (int64_t)(line + 1) * 2130;
            }
            ev_++;
            continue;
        }
        if (now_ >= t) return false;
        run_until(std::min(t, ev_time_));
    }
}

uint32_t NDS::sync_hash() const {
    uint32_t h = 2166136261u;
    auto mix = [&](const uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; };
    mix((const uint8_t*)c9_.r, sizeof c9_.r); mix((const uint8_t*)c7_.r, sizeof c7_.r);
    mix(main_.data(), main_.size());
    return h;
}

} // namespace nds
