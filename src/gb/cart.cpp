#include "cart.h"
#include <ctime>
#include <cstring>

namespace gb {

static int64_t now_s() { return (int64_t)std::time(nullptr); }

bool Cart::load(std::vector<uint8_t> data, std::string* err) {
    if (data.size() < 0x150) { if (err) *err = "file too small to be a Game Boy ROM"; return false; }
    rom_ = std::move(data);
    // Pad ROM to a power-of-two multiple of 16 KiB so bank masking is simple.
    size_t sz = 0x8000;
    while (sz < rom_.size()) sz <<= 1;
    rom_.resize(sz, 0xFF);
    rom_banks_ = (uint32_t)(sz / 0x4000);

    title_.clear();
    for (int i = 0x134; i < 0x144; i++) {
        char c = (char)rom_[i];
        if (c == 0) break;
        if (c >= 32 && c < 127) title_ += c;
    }
    while (!title_.empty() && title_.back() == ' ') title_.pop_back();

    uint8_t t = rom_[0x147];
    battery_ = has_rtc_ = rumble_ = false;
    switch (t) {
    case 0x00: mbc_ = Mbc::None; break;
    case 0x01: case 0x02: mbc_ = Mbc::Mbc1; break;
    case 0x03: mbc_ = Mbc::Mbc1; battery_ = true; break;
    case 0x05: mbc_ = Mbc::Mbc2; break;
    case 0x06: mbc_ = Mbc::Mbc2; battery_ = true; break;
    case 0x08: mbc_ = Mbc::None; break;
    case 0x09: mbc_ = Mbc::None; battery_ = true; break;
    case 0x0F: case 0x10: mbc_ = Mbc::Mbc3; battery_ = true; has_rtc_ = true; break;
    case 0x11: case 0x12: mbc_ = Mbc::Mbc3; break;
    case 0x13: mbc_ = Mbc::Mbc3; battery_ = true; break;
    case 0x19: case 0x1A: mbc_ = Mbc::Mbc5; break;
    case 0x1B: mbc_ = Mbc::Mbc5; battery_ = true; break;
    case 0x1C: case 0x1D: mbc_ = Mbc::Mbc5; rumble_ = true; break;
    case 0x1E: mbc_ = Mbc::Mbc5; rumble_ = true; battery_ = true; break;
    default:
        if (err) { char b[64]; snprintf(b, sizeof b, "unsupported cartridge type 0x%02X", t); *err = b; }
        return false;
    }

    uint32_t ram_size = 0;
    switch (rom_[0x149]) {
    case 0x01: ram_size = 0x800; break;
    case 0x02: ram_size = 0x2000; break;
    case 0x03: ram_size = 0x8000; break;
    case 0x04: ram_size = 0x20000; break;
    case 0x05: ram_size = 0x10000; break;
    default: ram_size = 0;
    }
    if (mbc_ == Mbc::Mbc2) ram_size = 512;
    if (mbc_ == Mbc::None && (t == 0x08 || t == 0x09) && ram_size == 0) ram_size = 0x2000;
    ram_.assign(ram_size, 0xFF);
    ram_banks_ = ram_size >= 0x2000 ? ram_size / 0x2000 : (ram_size ? 1 : 0);

    ram_enable_ = false; bank_lo_ = 1; bank_hi_ = 0; ram_bank_ = 0; mode_ = 0;
    memset(rtc_, 0, sizeof rtc_); memset(rtc_latch_, 0, sizeof rtc_latch_);
    rtc_last_ = now_s();
    return true;
}

uint8_t Cart::read_rom(uint16_t a) const {
    uint32_t bank;
    if (a < 0x4000) {
        bank = 0;
        if (mbc_ == Mbc::Mbc1 && mode_ == 1) bank = bank_hi_ << 5;
    } else {
        switch (mbc_) {
        case Mbc::None: bank = 1; break;
        case Mbc::Mbc1: bank = (bank_hi_ << 5) | bank_lo_; break;
        case Mbc::Mbc2: bank = bank_lo_; break;
        case Mbc::Mbc3: bank = bank_lo_; break;
        case Mbc::Mbc5: bank = (bank_hi_ << 8) | bank_lo_; break;
        default: bank = 1;
        }
    }
    bank &= (rom_banks_ - 1);
    return rom_[bank * 0x4000 + (a & 0x3FFF)];
}

void Cart::write_rom(uint16_t a, uint8_t v) {
    switch (mbc_) {
    case Mbc::None: break;
    case Mbc::Mbc1:
        if (a < 0x2000) ram_enable_ = (v & 0x0F) == 0x0A;
        else if (a < 0x4000) { bank_lo_ = v & 0x1F; if (!bank_lo_) bank_lo_ = 1; }
        else if (a < 0x6000) bank_hi_ = v & 3;
        else mode_ = v & 1;
        break;
    case Mbc::Mbc2:
        if (a < 0x4000) {
            if (a & 0x100) { bank_lo_ = v & 0x0F; if (!bank_lo_) bank_lo_ = 1; }
            else ram_enable_ = (v & 0x0F) == 0x0A;
        }
        break;
    case Mbc::Mbc3:
        if (a < 0x2000) ram_enable_ = (v & 0x0F) == 0x0A;
        else if (a < 0x4000) { bank_lo_ = v & 0xFF; if (rom_banks_ <= 128) bank_lo_ &= 0x7F; if (!bank_lo_) bank_lo_ = 1; }
        else if (a < 0x6000) ram_bank_ = v;
        else {
            if (latch_prev_ == 0 && v == 1 && has_rtc_) { rtc_update(); memcpy(rtc_latch_, rtc_, 5); }
            latch_prev_ = v;
        }
        break;
    case Mbc::Mbc5:
        if (a < 0x2000) ram_enable_ = (v & 0x0F) == 0x0A;
        else if (a < 0x3000) bank_lo_ = v;
        else if (a < 0x4000) bank_hi_ = v & 1;
        else if (a < 0x6000) {
            if (rumble_) { rumble_state_ = (v & 8) != 0; ram_bank_ = v & 7; }
            else ram_bank_ = v & 0x0F;
        }
        break;
    }
}

void Cart::rtc_update() {
    int64_t now = now_s();
    int64_t dt = now - rtc_last_;
    rtc_last_ = now;
    if (dt <= 0 || (rtc_[4] & 0x40)) return; // halted
    while (dt > 0) {
        // advance in chunks: seconds -> minutes etc. (registers may hold out-of-range values; emulate wrap at 6 bits)
        int64_t step = dt;
        dt = 0;
        int64_t s = rtc_[0] + step;
        // Fast path for large steps
        int64_t carry_m = 0;
        if (rtc_[0] < 60) { carry_m = s / 60; s %= 60; }
        else { // invalid seconds value: count up to 63 then wrap to 0 without carry
            while (step--) { rtc_[0] = (rtc_[0] + 1) & 0x3F; if (rtc_[0] == 60) { rtc_[0] = 0; carry_m++; } }
            s = rtc_[0];
        }
        rtc_[0] = (uint8_t)s;
        if (!carry_m) break;
        int64_t m = rtc_[1] + carry_m;
        int64_t carry_h = m / 60; m %= 60; rtc_[1] = (uint8_t)m;
        if (!carry_h) break;
        int64_t h = rtc_[2] + carry_h;
        int64_t carry_d = h / 24; h %= 24; rtc_[2] = (uint8_t)h;
        if (!carry_d) break;
        int64_t d = (rtc_[3] | ((rtc_[4] & 1) << 8)) + carry_d;
        if (d > 511) { rtc_[4] |= 0x80; d %= 512; }
        rtc_[3] = d & 0xFF;
        rtc_[4] = (rtc_[4] & 0xFE) | ((d >> 8) & 1);
    }
}

uint8_t Cart::read_ram(uint16_t a) {
    if (!ram_enable_) return 0xFF;
    switch (mbc_) {
    case Mbc::Mbc2:
        return 0xF0 | (ram_[a & 0x1FF] & 0x0F);
    case Mbc::Mbc3:
        if (ram_bank_ >= 0x08 && ram_bank_ <= 0x0C) {
            if (!has_rtc_) return 0xFF;
            static const uint8_t mask[5] = {0x3F, 0x3F, 0x1F, 0xFF, 0xC1};
            return rtc_latch_[ram_bank_ - 8] & mask[ram_bank_ - 8];
        }
        if (ram_.empty()) return 0xFF;
        return ram_[((ram_bank_ & 3) % ram_banks_) * 0x2000 + (a & 0x1FFF) % ram_.size()];
    default: {
        if (ram_.empty()) return 0xFF;
        uint32_t bank = 0;
        if (mbc_ == Mbc::Mbc1 && mode_ == 1) bank = bank_hi_;
        if (mbc_ == Mbc::Mbc5) bank = ram_bank_;
        bank %= ram_banks_;
        return ram_[(bank * 0x2000 + (a & 0x1FFF)) % ram_.size()];
    }
    }
}

void Cart::write_ram(uint16_t a, uint8_t v) {
    if (!ram_enable_) return;
    switch (mbc_) {
    case Mbc::Mbc2:
        ram_[a & 0x1FF] = v & 0x0F; ram_dirty = true; return;
    case Mbc::Mbc3:
        if (ram_bank_ >= 0x08 && ram_bank_ <= 0x0C) {
            if (!has_rtc_) return;
            rtc_update();
            int r = ram_bank_ - 8;
            static const uint8_t mask[5] = {0x3F, 0x3F, 0x1F, 0xFF, 0xC1};
            rtc_[r] = v & mask[r];
            rtc_latch_[r] = rtc_[r];
            ram_dirty = true;
            return;
        }
        if (ram_.empty()) return;
        ram_[((ram_bank_ & 3) % ram_banks_) * 0x2000 + (a & 0x1FFF) % ram_.size()] = v;
        ram_dirty = true; return;
    default: {
        if (ram_.empty()) return;
        uint32_t bank = 0;
        if (mbc_ == Mbc::Mbc1 && mode_ == 1) bank = bank_hi_;
        if (mbc_ == Mbc::Mbc5) bank = ram_bank_;
        bank %= ram_banks_;
        ram_[(bank * 0x2000 + (a & 0x1FFF)) % ram_.size()] = v;
        ram_dirty = true;
    }
    }
}

// Save layout: raw RAM, then (MBC3+RTC) the widely used 48-byte footer:
// 5x u32 current regs, 5x u32 latched regs, u64 unix timestamp (little endian).
std::vector<uint8_t> Cart::save_data() {
    std::vector<uint8_t> out(ram_);
    if (has_rtc_) {
        rtc_update();
        auto put32 = [&](uint32_t x) { for (int i = 0; i < 4; i++) out.push_back((x >> (8 * i)) & 0xFF); };
        for (int i = 0; i < 5; i++) put32(rtc_[i]);
        for (int i = 0; i < 5; i++) put32(rtc_latch_[i]);
        uint64_t ts = (uint64_t)rtc_last_;
        for (int i = 0; i < 8; i++) out.push_back((ts >> (8 * i)) & 0xFF);
    }
    return out;
}

void Cart::load_save_data(const std::vector<uint8_t>& d) {
    size_t n = std::min(d.size(), ram_.size());
    memcpy(ram_.data(), d.data(), n);
    if (has_rtc_ && d.size() >= ram_.size() + 44) {
        const uint8_t* p = d.data() + ram_.size();
        auto get32 = [&](int i) { return (uint32_t)p[i] | (p[i+1] << 8) | (p[i+2] << 16) | ((uint32_t)p[i+3] << 24); };
        for (int i = 0; i < 5; i++) rtc_[i] = (uint8_t)get32(i * 4);
        for (int i = 0; i < 5; i++) rtc_latch_[i] = (uint8_t)get32(20 + i * 4);
        if (d.size() >= ram_.size() + 48) {
            uint64_t ts = 0;
            for (int i = 0; i < 8; i++) ts |= (uint64_t)p[40 + i] << (8 * i);
            rtc_last_ = (int64_t)ts;
        } else {
            uint32_t ts = get32(40);
            rtc_last_ = ts;
        }
        rtc_update();
    }
}

template <class T> static void put(std::vector<uint8_t>& o, const T& v) {
    const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T));
}
template <class T> static bool get(const uint8_t*& p, const uint8_t* e, T& v) {
    if ((size_t)(e - p) < sizeof(T)) return false; memcpy(&v, p, sizeof(T)); p += sizeof(T); return true;
}

void Cart::serialize(std::vector<uint8_t>& o) const {
    put(o, (uint32_t)ram_.size());
    o.insert(o.end(), ram_.begin(), ram_.end());
    put(o, ram_enable_); put(o, bank_lo_); put(o, bank_hi_); put(o, ram_bank_); put(o, mode_);
    put(o, rtc_); put(o, rtc_latch_); put(o, latch_prev_); put(o, rtc_last_); put(o, rumble_state_);
}

bool Cart::deserialize(const uint8_t*& p, const uint8_t* e) {
    uint32_t n;
    if (!get(p, e, n) || n != ram_.size() || (size_t)(e - p) < n) return false;
    memcpy(ram_.data(), p, n); p += n;
    return get(p, e, ram_enable_) && get(p, e, bank_lo_) && get(p, e, bank_hi_) && get(p, e, ram_bank_) &&
           get(p, e, mode_) && get(p, e, rtc_) && get(p, e, rtc_latch_) && get(p, e, latch_prev_) &&
           get(p, e, rtc_last_) && get(p, e, rumble_state_);
}

} // namespace gb
