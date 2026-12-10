// Game Boy Advance system. Clean-room implementation written from GBATEK
// (https://problemkaputt.de/gbatek.htm) descriptions.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "gba_cheats.h"

namespace gba {

constexpr int kWidth = 240, kHeight = 160;

// KEYINPUT bit order
enum Key : uint16_t { KeyA = 1, KeyB = 2, KeySelect = 4, KeyStart = 8, KeyRight = 16, KeyLeft = 32,
                      KeyUp = 64, KeyDown = 128, KeyR = 256, KeyL = 512 };

enum class SaveType { None, Sram, Flash64, Flash128, Eeprom };

class GBA;
// Link cable between GBAs in the same process (2-4 players, multiplayer mode). Player 0 is the parent.
// The cores must be run in small interleaved slices (see LinkedGroup in link.h) so their clocks stay together.
struct LinkCable {
    GBA* port[4] = {};
    int players() const { int n = 0; for (auto* p : port) if (p) n++; return n; }
    // one video frame of every plugged-in GBA, keeping their clocks within a few hundred cycles of each other
    // (always runs whichever is furthest behind). Both sides of a netplay link run this, so it must stay deterministic.
    void run_frame();
};

class GBA {
public:
    GBA();
    bool load(std::vector<uint8_t> rom, const std::vector<uint8_t>* bios, std::string* err);
    void reset();
    void run_frame();
    void set_keys(uint16_t pressed);
    const uint32_t* frame() const { return front_.data(); }
    std::vector<int16_t>& samples() { return audio_out_; }
    void set_sample_rate(int hz) { sample_rate_ = hz; }

    // battery save
    bool has_save() const { return save_type_ != SaveType::None; }
    std::vector<uint8_t> save_data() const;
    void load_save_data(const std::vector<uint8_t>& d);
    bool save_dirty = false;
    std::string title() const;
    bool using_real_bios() const { return real_bios_; }

    std::vector<uint8_t> save_state() const;
    bool load_state(const std::vector<uint8_t>& s);

    // cheats: one cheat (all its lines) per call. CodeBreaker, GameShark v1/v2, Action Replay v3 / GameShark SP
    // (encrypted or not) or raw "AAAAAAAA:VV[VV[VVVV]]"; run after every frame. ROM patch codes change the
    // loaded ROM in memory only and are undone by clear_cheats().
    bool add_cheat_code(const std::string& code, std::string* err = nullptr);
    void clear_cheats();
    // cheat memory access (used by the cheat runner)
    uint32_t cheat_read(uint32_t a, int w);
    void cheat_write(uint32_t a, int w, uint32_t v);

    // link cable: attach to a cable as player `id` (0 = parent). Passing nullptr unplugs.
    void link_attach(LinkCable* cable, int id) { cable_ = cable; link_id_ = id; }
    void link_receive(const uint16_t words[4], int cycles); // called by the parent's cable for every player
    // run for about `cycles` (used to interleave linked cores); returns true when a frame finished in this slice
    bool run_cycles(int cycles);
    // real-time clock: by default the host clock; fixed_base >= 0 makes it follow emulated time from that
    // Unix time instead (needed when two machines must run identical games, e.g. netplay)
    void set_rtc_emulated(int64_t fixed_base) { rtc_fixed_base_ = fixed_base; }

    // fingerprint of CPU + RAM, to check that two machines running the same linked games still agree
    uint32_t sync_hash() const {
        uint32_t h = 2166136261u;
        auto mix = [&](const uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; };
        mix((const uint8_t*)r_, sizeof r_); mix((const uint8_t*)&cpsr_, 4);
        mix(ewram_.data(), ewram_.size()); mix(iwram_.data(), iwram_.size());
        return h;
    }

    // debug
    uint32_t reg(int i) const { return r_[i]; }
    uint64_t total_cycles = 0;
    int dbg_irqlog = 0;  // debug: log IRQs + link transfers to stderr
    uint8_t peek8(uint32_t a) { return read8(a); }

private:
    // ---------------- CPU (ARM7TDMI) ----------------
    uint32_t r_[16] = {};
    uint32_t cpsr_ = 0x1F;
    uint32_t spsr_[6] = {};               // fiq irq svc abt und (index by mode slot), [0] unused for usr/sys
    uint32_t bank_r13_[6] = {}, bank_r14_[6] = {};
    uint32_t fiq_r8_12_[5] = {}, usr_r8_12_[5] = {};
    bool flushed_ = false;
    bool halted_ = false;
    int cycles_ = 0;                      // cycles consumed by the current instruction
    uint32_t last_bios_op_ = 0xE129F000;
    uint32_t open_bus_ = 0;

    int mode_slot(uint32_t mode) const;
    void switch_mode(uint32_t newmode);
    uint32_t& spsr();
    bool thumb() const { return cpsr_ & 0x20; }
    bool cond(uint32_t c) const;
    void set_nz(uint32_t v) { cpsr_ = (cpsr_ & 0x3FFFFFFF) | (v & 0x80000000) | (v == 0 ? 0x40000000 : 0); }
    void set_c(bool c) { cpsr_ = c ? (cpsr_ | 0x20000000) : (cpsr_ & ~0x20000000u); }
    void set_v(bool v) { cpsr_ = v ? (cpsr_ | 0x10000000) : (cpsr_ & ~0x10000000u); }
    bool flag_c() const { return cpsr_ & 0x20000000; }
    uint32_t shift(uint32_t v, int type, int amount, bool& carry, bool imm);
    uint32_t add(uint32_t a, uint32_t b, uint32_t c, bool s);
    uint32_t sub(uint32_t a, uint32_t b, uint32_t c, bool s); // a - b - (1-c)
    void branch_to(uint32_t addr);
    void exception(uint32_t vector, uint32_t mode, uint32_t return_addr);
    void cpu_step();
    int step();                       // one CPU instruction (or idle stretch) plus everything clocked by it
    void end_frame();
    void arm_exec(uint32_t op);
    void thumb_exec(uint16_t op);
    void arm_data_proc(uint32_t op);
    void arm_block(uint32_t op);
    void thumb_block_ldm_stm(uint16_t op);
    int mul_cycles(uint32_t rs, bool sign) const;
    void check_irq();
    void swi(uint32_t comment);

    // ---------------- memory ----------------
    std::vector<uint8_t> bios_, rom_, ewram_, iwram_, vram_, pal_, oam_, sram_;
    bool real_bios_ = false;
    uint32_t rom_mask_ = 0;
    uint8_t io_[0x400] = {};
    int access_cycles(uint32_t a, int width, bool seq) const;
    uint8_t read8(uint32_t a);
    uint16_t read16(uint32_t a);
    uint32_t read32(uint32_t a);
    void write8(uint32_t a, uint8_t v);
    void write16(uint32_t a, uint16_t v);
    void write32(uint32_t a, uint32_t v);
    // CPU-facing accessors that also count cycles
    uint32_t cread32(uint32_t a, bool seq = false) { cycles_ += access_cycles(a, 4, seq); return read32(a); }
    uint16_t cread16(uint32_t a, bool seq = false) { cycles_ += access_cycles(a, 2, seq); return read16(a); }
    uint8_t cread8(uint32_t a) { cycles_ += access_cycles(a, 1, false); return read8(a); }
    void cwrite32(uint32_t a, uint32_t v, bool seq = false) { cycles_ += access_cycles(a, 4, seq); write32(a, v); }
    void cwrite16(uint32_t a, uint16_t v) { cycles_ += access_cycles(a, 2, false); write16(a, v); }
    void cwrite8(uint32_t a, uint8_t v) { cycles_ += access_cycles(a, 1, false); write8(a, v); }
    uint32_t ldr_rot(uint32_t a);    // LDR with misaligned rotation
    uint8_t io_read8(uint32_t a);
    void io_write8(uint32_t a, uint8_t v);
    uint16_t io16(uint32_t off) const { return (uint16_t)(io_[off] | (io_[off + 1] << 8)); }
    void set_io16(uint32_t off, uint16_t v) { io_[off] = v & 0xFF; io_[off + 1] = v >> 8; }
    int ws_n_[4] = {5, 5, 5, 5}, ws_s_[4] = {3, 3, 3, 3}, sram_ws_ = 5; // ROM wait states per region (1+ws)
    void update_waitcnt();

    // ---------------- saves ----------------
    SaveType save_type_ = SaveType::None;
    // flash state machine
    int flash_state_ = 0; int flash_cmd_ = 0; bool flash_id_mode_ = false; int flash_bank_ = 0; bool flash_erase_ = false; bool flash_write_ = false; bool flash_bank_sel_ = false;
    uint8_t flash_read(uint32_t a);
    void flash_write(uint32_t a, uint8_t v);
    // EEPROM (serial via DMA3)
    std::vector<uint8_t> eeprom_;
    int eeprom_bits_ = 0;            // address width (6 or 14), 0 = unknown
    std::vector<uint8_t> ee_in_;     // bits received
    std::vector<uint8_t> ee_out_; uint32_t ee_out_pos_ = 0;
    uint16_t eeprom_read();
    void eeprom_write(uint16_t v);
    void eeprom_dma_hint(int count);

    // ---------------- interrupts / system ----------------
    uint16_t ie_ = 0, if_ = 0, ime_ = 0;
    void raise_irq(int bit) { if_ |= (uint16_t)(1 << bit); }
    uint16_t keys_ = 0;              // pressed mask
    void check_keypad_irq();
    uint8_t postflg_ = 0;
    bool intrwait_active_ = false;
    uint32_t dma_last_ = 0;
    bool rom_prefetch_ = false;
    uint32_t cur_pc() const { return r_[15] - (thumb() ? 4 : 8); }

    // ---------------- cartridge GPIO real-time clock (Seiko S-3511 style) ----------------
    bool has_rtc_ = false;
    uint8_t gpio_data_ = 0, gpio_dir_ = 0, gpio_ctrl_ = 0;
    int rtc_state_ = 0;              // 0 idle, 1 receiving command, 2 reading data out, 3 writing data in
    int rtc_bit_ = 0, rtc_cmd_ = 0, rtc_byte_ = 0, rtc_len_ = 0;
    uint8_t rtc_buf_[8] = {}, rtc_status_ = 0x40, rtc_shift_ = 0;
    bool rtc_sio_out_ = false;
    int64_t rtc_offset_ = 0;         // seconds added to host clock (if the game sets the time)
    void gpio_write(uint32_t a, uint8_t v);
    uint8_t gpio_read(uint32_t a);
    void rtc_latch_time();
    void rtc_command_done();

    std::vector<CheatOp> cheats_;
    struct RomUndo { uint32_t off; uint16_t old; };
    std::vector<RomUndo> rom_undo_;
    void apply_cheats();

    // ---------------- serial ----------------
    void sio_start();
    void sio_complete();
    LinkCable* cable_ = nullptr; int link_id_ = 0;
    int sio_pending_ = 0;            // cycles until the current transfer completes (0 = none)
    uint16_t sio_words_[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    int64_t rtc_fixed_base_ = -1;

    // ---------------- timers ----------------
    struct Timer { uint16_t reload = 0, counter = 0, ctrl = 0; int64_t sub = 0; } tm_[4];
    void timers_run(int cycles);
    void timer_overflow(int i);
    uint16_t timer_counter(int i);

    // ---------------- DMA ----------------
    struct Dma { uint32_t src = 0, dst = 0, isrc = 0, idst = 0; uint32_t count = 0; uint16_t ctrl = 0; bool active = false; } dma_[4];
    void dma_write_ctrl(int ch, uint16_t v);
    void dma_trigger(int timing);    // 1 = vblank, 2 = hblank, 3 = special
    void dma_run(int ch);
    void dma_fifo(int ch);

    // ---------------- PPU ----------------
    int line_ = 0, line_cycle_ = 0;
    int32_t bgx_[2] = {}, bgy_[2] = {}; // internal affine reference points (BG2, BG3)
    std::vector<uint32_t> back_, front_;
    bool frame_done_ = false;
    int next_ppu_event() const;
    void render_bg_text(int bg, uint16_t* col, uint8_t* ok);
    void render_bg_affine(int bg, uint16_t* col, uint8_t* ok);
    void render_bg_bitmap(int mode, uint16_t* col, uint8_t* ok);
    void render_sprites(uint16_t* col, uint8_t* prio, uint8_t* semi, uint8_t* winmask, uint8_t* ok);
    void ppu_run(int cycles);
    void render_line();
    void latch_affine();
    void hblank_start();
    void vblank_start();

    // ---------------- sound ----------------
    struct Psg;
    void apu_reset();
    void apu_write(uint32_t off, uint8_t v);
    uint8_t apu_read(uint32_t off);
    void apu_run(int cycles);
    void apu_flush() { if (apu_pending_) { int c = apu_pending_; apu_pending_ = 0; apu_run(c); } }
    int apu_pending_ = 0;
    void apu_frame_seq();
    void fifo_push(int f, uint32_t v);
    void fifo_timer(int timer);
    struct Fifo { int8_t buf[32]; int rd = 0, wr = 0, count = 0; int8_t cur = 0; } fifo_[2];
    struct Sq { bool on = false; int len = 0; bool len_en = false; int duty = 0, pos = 0, freq = 0, timer = 0;
                int env_init = 0, env_dir = 0, env_per = 0, env_t = 0, vol = 0;
                int sw_per = 0, sw_neg = 0, sw_shift = 0, sw_t = 0, sw_shadow = 0; bool sw_en = false; } sq_[2];
    struct Wv { bool on = false, dac = false; int len = 0; bool len_en = false; int vol = 0; bool force75 = false;
                int freq = 0, timer = 0, pos = 0; bool dim = false; int bank = 0; uint8_t ram[32] = {}; } wv_;
    struct Ns { bool on = false; int len = 0; bool len_en = false; int env_init = 0, env_dir = 0, env_per = 0, env_t = 0, vol = 0;
                int div = 8, timer = 0; bool w7 = false; uint16_t lfsr = 0x7FFF; } ns_;
    int fs_cycles_ = 0, fs_step_ = 0;
    int sample_rate_ = 48000; int64_t sample_phase_ = 0;
    double acc_l_ = 0, acc_r_ = 0; int acc_n_ = 0; double hp_l_ = 0, hp_r_ = 0;
    std::vector<int16_t> audio_out_;
};

inline void LinkCable::run_frame() {
    GBA* g[4]; uint64_t start[4]; bool done[4]; int n = 0;
    for (auto* p : port) if (p) { g[n] = p; start[n] = p->total_cycles; done[n] = false; n++; }
    for (int guard = 0; guard < 40000; guard++) {
        int pick = -1; uint64_t best = 0;
        for (int i = 0; i < n; i++) if (!done[i]) { uint64_t e = g[i]->total_cycles - start[i]; if (pick < 0 || e < best) { pick = i; best = e; } }
        if (pick < 0) break;
        if (g[pick]->run_cycles(64)) done[pick] = true;
    }
}

} // namespace gba
