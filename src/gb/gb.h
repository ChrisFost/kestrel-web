// Game Boy / Game Boy Color system: SM83 CPU, memory bus, timer, PPU, DMA, serial, joypad.
// Clean-room implementation written from Pan Docs (https://gbdev.io/pandocs/).
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include "apu.h"
#include "cart.h"

namespace gb {

constexpr int kWidth = 160, kHeight = 144;

enum Button : uint8_t { BtnRight = 1, BtnLeft = 2, BtnUp = 4, BtnDown = 8, BtnA = 16, BtnB = 32, BtnSelect = 64, BtnStart = 128 };

enum class Model { Auto, Dmg, Cgb };

// Link cable transport (implemented by the front end, e.g. over TCP).
// Messages: 'M' = byte sent by the clock master, 'R' = the other side's reply byte.
class LinkPort {
public:
    virtual ~LinkPort() = default;
    virtual bool connected() const = 0;
    virtual bool is_host() const = 0;
    virtual void send(uint8_t type, uint8_t byte) = 0;
    // Deliver received messages by calling gb.link_receive(); called often by the core.
    virtual void poll(class GameBoy& gb) = 0;
};

class GameBoy {
public:
    GameBoy();
    bool load(std::vector<uint8_t> rom, Model model, std::string* err);
    void reset();
    // Runs until the next frame is complete (vblank) or ~1 frame of cycles when the LCD is off.
    void run_frame();
    // Runs exactly one CPU instruction (or interrupt dispatch / halted cycle).
    void step();

    void set_buttons(uint8_t pressed);
    void set_link(LinkPort* l) { link_ = l; }
    // Cheats. GameShark "TTVVAAAA" (TT = 01 or 8x/9x with WRAM bank) are RAM writes applied every frame;
    // Game Genie "ABC-DEF-GHI" / "ABC-DEF" patch ROM reads. Returns false if a code can't be parsed.
    bool add_cheat_code(const std::string& code);
    void clear_cheats() { gs_.clear(); gg_.clear(); }
    size_t cheat_count() const { return gs_.size() + gg_.size(); }
    void link_receive(uint8_t type, uint8_t byte);
    void link_disconnected();
    void link_master_now();
    // True while the link cable holds this Game Boy (waiting for the partner): frontends then run
    // only one frame per display frame, so the timeouts below stay in real seconds even on Fast.
    bool link_stalled() const { return (link_wait_reply_ && !link_master_due_) || blk_sent_; }
    const uint32_t* frame() const { return front_.data(); }
    bool cgb() const { return cgb_; }
    bool cgb_compat() const { return cgb_ && compat_; }

    // DMG shade palette (ARGB), index 0 = lightest.
    void set_dmg_palette(const uint32_t pal[4]);
    // CGB color output: false = raw RGB555 scaled; true = LCD-like color correction.
    bool color_correction = false;

    APU apu;
    Cart cart;

    // Debug / test hooks
    std::string serial_log;       // bytes sent over the link port (Blargg tests print here)
    int mooneye_result = 0;       // +1 pass (LD B,B with Fibonacci regs), -1 fail
    bool stop_on_ld_bb = false;
    uint64_t total_cycles = 0;    // M-cycles

    uint8_t peek(uint16_t a) { return bus_read(a); }
    void poke(uint16_t a, uint8_t v) { bus_write(a, v); }
    std::vector<uint8_t> save_state() const;
    bool load_state(const std::vector<uint8_t>& s);

private:
    // ---- CPU ----
    struct Regs { uint8_t a, f, b, c, d, e, h, l; uint16_t sp, pc; } r_{};
    bool ime_ = false; int ei_delay_ = 0; bool halted_ = false; bool halt_bug_ = false; bool locked_ = false; bool stopped_ = false;

    uint8_t rd(uint16_t a) { tick(); return bus_read(a); }
    void wr(uint16_t a, uint8_t v) { tick(); bus_write(a, v); }
    uint8_t fetch();
    uint16_t fetch16() { uint8_t lo = fetch(); return lo | (fetch() << 8); }
    void push(uint16_t v);
    uint16_t pop();
    uint8_t get_r8(int i);
    void set_r8(int i, uint8_t v);
    uint16_t get_rp(int i) const;
    void set_rp(int i, uint16_t v);
    bool cond(int c) const;
    void alu(int op, uint8_t v);
    uint8_t cb_op(uint8_t op, uint8_t v);
    void execute(uint8_t op);
    void execute_cb();
    void service_interrupts();
    void stop_instr();

    // ---- bus ----
    uint8_t bus_read(uint16_t a);
    void bus_write(uint16_t a, uint8_t v);
    uint8_t io_read(uint16_t a);
    void io_write(uint16_t a, uint8_t v);
    void tick(); // advance everything by one CPU M-cycle
    uint8_t dma_read(uint16_t a);
    void inc_tima();

    // ---- timer ----
    uint16_t div_ = 0; uint8_t tima_ = 0, tma_ = 0, tac_ = 0;
    bool tima_overflow_ = false, tima_reloading_ = false;
    bool timer_bit() const;
    void div_changed(uint16_t old_div);

    // ---- interrupts ----
    uint8_t if_ = 0xE1, ie_ = 0;

    // ---- memory ----
    std::vector<uint8_t> wram_, vram_;
    uint8_t oam_[0xA0] = {}, hram_[0x7F] = {};
    int wram_bank_ = 1, vram_bank_ = 0;

    // ---- joypad / serial ----
    uint8_t p1_ = 0x30, buttons_ = 0;
    uint8_t sb_ = 0, sc_ = 0; int serial_cycles_ = 0;
    LinkPort* link_ = nullptr; bool link_wait_reply_ = false; int link_pending_ = -1; uint64_t link_last_poll_ = 0; uint64_t link_master_due_ = 0; int link_stall_frames_ = 0; uint64_t link_last_ext_arm_ = 0, link_last_ready_note_ = 0, link_peer_ready_until_ = 0;
    // Block transfers (Pokémon Gen 1 Serial_ExchangeBytes): whole buffers in one message.
    uint16_t blk_addr_ = 0; bool blk_k_sent_ = false, blk_peer_ok_ = false, blk_sent_ = false;
    std::vector<uint8_t> blk_in_; int blk_in_len_ = -1, blk_hdr_ = 0; std::deque<std::vector<uint8_t>> blk_ready_; int blk_wait_frames_ = 0; uint8_t blk_hl0_ = 0xFD; bool link_role_master_ = false; int blk_hrecv_ = -1, blk_hsend_ = -1; // the game's HRAM copies of the last link byte (its serial interrupt keeps them)
    bool link_block_step();  // at the routine's entry; false = wait for the partner's block
    void find_block_routine();
    void serial_complete(uint8_t in);

    // ---- OAM DMA ----
    bool dma_active_ = false; int dma_delay_ = 0; uint16_t dma_src_ = 0; int dma_pos_ = 0; uint8_t dma_reg_ = 0xFF; uint16_t dma_next_src_ = 0; uint8_t dma_last_ = 0xFF;

    // ---- CGB ----
    bool cgb_ = false, compat_ = false, double_speed_ = false, key1_prep_ = false;
    uint16_t hdma_src_ = 0, hdma_dst_ = 0; int hdma_len_ = 0; bool hdma_active_ = false; bool hdma_pending_ = false; uint8_t hdma_regs_[4] = {};
    uint8_t bgpi_ = 0, obpi_ = 0, opri_ = 0, key0_ = 0;
    uint8_t bg_pal_[64] = {}, ob_pal_[64] = {};
    uint8_t ff72_ = 0, ff73_ = 0, ff74_ = 0, ff75_ = 0;
    void hdma_block();

    // ---- PPU ----
    uint8_t lcdc_ = 0x91, stat_ = 0x85, scy_ = 0, scx_ = 0, ly_ = 0, lyc_ = 0, bgp_ = 0xFC, obp0_ = 0xFF, obp1_ = 0xFF, wy_ = 0, wx_ = 0;
    int dot_ = 0; int mode_ = 0; int line_ = 0; int mode3_len_ = 172;
    bool stat_line_ = false; bool wy_hit_ = false; int win_line_ = 0; bool frame_done_ = false;
    bool lcd_first_line_ = false; bool oam_irq_early_ = false;
    void ppu_tick(int dots);
    void ppu_set_mode(int m);
    void update_stat_irq();
    void render_line();
    uint32_t cgb_color(const uint8_t* pal, int idx) const;
    void compute_mode3_len();
    std::vector<uint32_t> back_, front_;
    uint32_t dmg_pal_[4];
    uint8_t line_bg_[kWidth] = {};   // BG color index per pixel (for sprite priority)
    uint8_t line_bgpri_[kWidth] = {};

    bool apu_bit_prev_ = false;
    struct GsCheat { uint16_t addr; uint8_t val; uint8_t bank; };
    struct GgCheat { uint16_t addr; uint8_t val; int cmp; };
    std::vector<GsCheat> gs_;
    std::vector<GgCheat> gg_;
    void apply_cheats();
};

} // namespace gb
