// Game Boy / Game Boy Color cartridge + memory bank controllers.
// Written from Pan Docs (https://gbdev.io/pandocs/) descriptions.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gb {

enum class Mbc { None, Mbc1, Mbc2, Mbc3, Mbc5 };

class Cart {
public:
    bool load(std::vector<uint8_t> data, std::string* err);

    uint8_t read_rom(uint16_t addr) const;
    void write_rom(uint16_t addr, uint8_t v);   // MBC register writes (0000-7FFF)
    uint8_t read_ram(uint16_t addr);            // A000-BFFF
    void write_ram(uint16_t addr, uint8_t v);

    // Battery-backed save data (RAM + optional RTC footer).
    bool has_battery() const { return battery_; }
    std::vector<uint8_t> save_data();
    void load_save_data(const std::vector<uint8_t>& d);
    bool ram_dirty = false;

    std::string title() const { return title_; }
    uint8_t cgb_flag() const { return rom_.size() > 0x143 ? rom_[0x143] : 0; }
    Mbc mbc() const { return mbc_; }
    const std::vector<uint8_t>& rom() const { return rom_; }
    std::vector<uint8_t>& ram() { return ram_; } // raw cartridge RAM (editors)
    bool rumble_on() const { return rumble_ && rumble_state_; }

    // Save-state support
    void serialize(std::vector<uint8_t>& out) const;
    bool deserialize(const uint8_t*& p, const uint8_t* end);

private:
    void rtc_update();
    std::vector<uint8_t> rom_, ram_;
    Mbc mbc_ = Mbc::None;
    bool battery_ = false, has_rtc_ = false, rumble_ = false, rumble_state_ = false;
    std::string title_;
    uint32_t rom_banks_ = 2, ram_banks_ = 0;

    bool ram_enable_ = false;
    uint32_t bank_lo_ = 1, bank_hi_ = 0; // MBC1: 5-bit + 2-bit; MBC5: 8-bit + 1-bit
    uint32_t ram_bank_ = 0;
    int mode_ = 0;                       // MBC1 banking mode

    // MBC3 real time clock
    uint8_t rtc_[5] = {};       // S, M, H, DL, DH
    uint8_t rtc_latch_[5] = {};
    uint8_t latch_prev_ = 0xFF;
    int64_t rtc_last_ = 0;      // unix time of last update
};

} // namespace gb
