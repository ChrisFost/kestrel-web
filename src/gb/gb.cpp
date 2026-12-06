#include "gb.h"
#include <cstring>

namespace gb {

GameBoy::GameBoy() : back_(kWidth * kHeight, 0xFFFFFFFF), front_(kWidth * kHeight, 0xFFFFFFFF) {
    static const uint32_t gray[4] = {0xFFFFFFFF, 0xFFAAAAAA, 0xFF555555, 0xFF000000};
    set_dmg_palette(gray);
}

void GameBoy::set_dmg_palette(const uint32_t pal[4]) { memcpy(dmg_pal_, pal, sizeof dmg_pal_); }

bool GameBoy::load(std::vector<uint8_t> rom, Model model, std::string* err) {
    if (!cart.load(std::move(rom), err)) return false;
    bool cgb_rom = (cart.cgb_flag() & 0x80) != 0;
    if (model == Model::Auto) cgb_ = cgb_rom;
    else cgb_ = model == Model::Cgb;
    compat_ = cgb_ && !cgb_rom;
    reset();
    find_block_routine();
    return true;
}

// Pokémon Red/Blue (and hacks) move every big link block (random numbers, both teams, patch lists)
// through one routine: hl = data to send, de = where to put the partner's, bc = length. Over the
// internet a byte-by-byte exchange costs one round trip per byte (minutes for a battle start), so
// when both Kestrels support it the whole block goes over in one message instead.
void GameBoy::find_block_routine() {
    static const int sig[] = {0x3E,0x01,0xE0,-1,0x7E,0xE0,-1,0xCD,-1,-1,0xC5,0x47,0x23,0x3E,0x30,0x3D,0x20,0xFD,0xF0,-1,0xA7,0x78,0xC1,0x28,0x0A,0x2B,0xFE,0xFD,0x20,0xE6,0xAF,0xE0,-1,0x18,0xE1,0x12,0x13,0x0B,0x78,0xB1,0x20,0xDA,0xC9};
    const int n = (int)(sizeof sig / sizeof sig[0]);
    blk_addr_ = 0;
    const auto& rom = cart.rom();
    for (int a = 0x100; a + n < 0x4000 && a + n < (int)rom.size(); a++) {
        int i = 0; while (i < n && (sig[i] < 0 || rom[a + i] == sig[i])) i++;
        if (i == n) { blk_addr_ = (uint16_t)a; break; }
    }
    // The serial interrupt handler: ldh a,[rSB] / ldh [hSerialReceiveData],a / ldh a,[hSerialSendData] / ldh [rSB],a.
    // A real block exchange runs it for every byte, so afterwards hSerialReceiveData holds the block's
    // last byte. The shortcut must leave the same value: otherwise an old menu byte ($6x) stays there
    // and the first battle turn reads it as the partner's move.
    blk_hrecv_ = blk_hsend_ = -1;
    for (int a = 0x40; a + 8 < 0x4000 && a + 8 < (int)rom.size(); a++)
        if (rom[a] == 0xF0 && rom[a + 1] == 0x01 && rom[a + 2] == 0xE0 && rom[a + 4] == 0xF0 && rom[a + 6] == 0xE0 && rom[a + 7] == 0x01) { blk_hrecv_ = rom[a + 3]; blk_hsend_ = rom[a + 5]; break; }
}

bool GameBoy::link_block_step() {
    const uint16_t hl = (uint16_t)(r_.h << 8 | r_.l), de = (uint16_t)(r_.d << 8 | r_.e), bc = (uint16_t)(r_.b << 8 | r_.c);
    if (!blk_sent_) {
        blk_sent_ = true; blk_wait_frames_ = 0; blk_hl0_ = bus_read(hl);
        link_->send('B', bc & 0xFF); link_->send('B', bc >> 8);
        for (uint32_t i = 0; i < bc; i++) link_->send('b', bus_read((uint16_t)(hl + i)));
    }
    if (blk_ready_.empty()) return false;
    std::vector<uint8_t> in = std::move(blk_ready_.front()); blk_ready_.pop_front();
    uint8_t last = 0;
    for (uint32_t i = 0; i < bc; i++) { last = i < in.size() ? in[i] : 0xFF; bus_write((uint16_t)(de + i), last); }
    // registers as the routine leaves them, then return to the caller
    uint16_t nhl = (uint16_t)(hl + bc), nde = (uint16_t)(de + bc);
    r_.h = nhl >> 8; r_.l = nhl & 0xFF; r_.d = nde >> 8; r_.e = nde & 0xFF; r_.b = r_.c = 0; r_.a = 0; r_.f = 0x80;
    r_.pc = (uint16_t)(bus_read(r_.sp) | bus_read((uint16_t)(r_.sp + 1)) << 8); r_.sp += 2;
    if (bc && blk_hrecv_ >= 0) {
        const uint8_t mine = bus_read((uint16_t)(hl + bc - 1));
        bus_write((uint16_t)(0xFF00 | blk_hrecv_), last);
        bus_write((uint16_t)(0xFF00 | blk_hsend_), mine);
        sb_ = mine;
    }
    blk_sent_ = false;
    return true;
}

void GameBoy::reset() {
    wram_.assign(cgb_ ? 0x8000 : 0x2000, 0);
    vram_.assign(cgb_ ? 0x4000 : 0x2000, 0);
    memset(oam_, 0, sizeof oam_); memset(hram_, 0, sizeof hram_);
    wram_bank_ = 1; vram_bank_ = 0;
    // Post-boot CPU state (Pan Docs "CPU registers" after boot ROM)
    if (cgb_) {
        if (compat_) r_ = {0x11, 0x80, 0x00, 0x00, 0x00, 0x08, 0x00, 0x7C, 0xFFFE, 0x0100};
        else r_ = {0x11, 0x80, 0x00, 0x00, 0xFF, 0x56, 0x00, 0x0D, 0xFFFE, 0x0100};
    } else {
        uint8_t chk = cart.rom()[0x14D];
        r_ = {0x01, (uint8_t)(chk ? 0xB0 : 0x80), 0x00, 0x13, 0x00, 0xD8, 0x01, 0x4D, 0xFFFE, 0x0100};
    }
    ime_ = false; ei_delay_ = 0; halted_ = halt_bug_ = locked_ = stopped_ = false;
    div_ = cgb_ ? 0x1EA0 : 0xABCC; tima_ = tma_ = 0; tac_ = 0xF8; tima_overflow_ = tima_reloading_ = false;
    if_ = 0xE1; ie_ = 0;
    p1_ = 0x30; sb_ = 0; sc_ = 0; serial_cycles_ = 0;
    dma_active_ = false; dma_delay_ = 0; dma_pos_ = 0; dma_reg_ = 0xFF;
    double_speed_ = key1_prep_ = false;
    hdma_active_ = hdma_pending_ = false; hdma_len_ = 0; memset(hdma_regs_, 0xFF, 4);
    bgpi_ = obpi_ = 0; opri_ = compat_ ? 1 : 0; key0_ = compat_ ? 0x04 : 0x80;
    memset(bg_pal_, 0xFF, sizeof bg_pal_); memset(ob_pal_, 0xFF, sizeof ob_pal_);
    if (compat_) {
        // Neutral grayscale compatibility palettes (the boot ROM would pick per-game colors)
        const uint16_t g[4] = {0x7FFF, 0x56B5, 0x294A, 0x0000};
        for (int p = 0; p < 2; p++)
            for (int i = 0; i < 4; i++) {
                bg_pal_[p * 8 + i * 2] = g[i] & 0xFF; bg_pal_[p * 8 + i * 2 + 1] = g[i] >> 8;
                ob_pal_[p * 8 + i * 2] = g[i] & 0xFF; ob_pal_[p * 8 + i * 2 + 1] = g[i] >> 8;
            }
    }
    ff72_ = ff73_ = ff75_ = 0; ff74_ = 0;
    lcdc_ = 0x91; stat_ = 0x85; scy_ = scx_ = 0; ly_ = 0; lyc_ = 0; bgp_ = 0xFC; obp0_ = obp1_ = 0xFF; wy_ = wx_ = 0;
    line_ = 0; dot_ = 0; mode_ = 0; stat_line_ = false; wy_hit_ = false; win_line_ = 0; lcd_first_line_ = false;
    // Start at the beginning of VBlank, as the boot ROM hands over during line 0 of a new frame
    line_ = 0; ly_ = 0; dot_ = 400; mode_ = 0;
    apu.reset(cgb_);
    apu_bit_prev_ = false;
    serial_log.clear(); mooneye_result = 0; total_cycles = 0;
}

void GameBoy::set_buttons(uint8_t pressed) {
    uint8_t newly = pressed & ~buttons_;
    buttons_ = pressed;
    if (newly) {
        // Joypad interrupt when a selected line goes low
        bool dir = !(p1_ & 0x10), act = !(p1_ & 0x20);
        if ((dir && (newly & 0x0F)) || (act && (newly & 0xF0))) if_ |= 0x10;
        stopped_ = false;
    }
}

void GameBoy::run_frame() {
    // Link cable over the internet: while this Game Boy waits for the partner's reply to a byte it
    // clocked out, it is paused, so the game never notices the network delay (a real transfer takes
    // about a millisecond). It only stutters. It waits as long as the link is up (a phone may be
    // reconnecting); when the player leaves the room the byte reads as $FF.
    if (link_ && link_wait_reply_ && !link_master_due_) {
        link_->poll(*this);
        if (link_wait_reply_) { ++link_stall_frames_; return; } // the frontend resends lost bytes; leaving the room ends the wait
    }
    link_stall_frames_ = 0;
    if (link_ && link_->connected() && !blk_k_sent_) { blk_k_sent_ = true; link_->send('K', 1); }
    if (blk_sent_) { // waiting at the block routine for the partner's block
        link_->poll(*this);
        // The partner may still be finishing its sync byte by byte: it gets this block's first byte
        // (the preamble), as on real hardware. The master keeps clocking for it.
        if (blk_ready_.empty() && link_role_master_ && blk_wait_frames_ % 4 == 0) link_->send('C', blk_hl0_);
        // Both games use the block routine, so there is no byte-by-byte fallback: giving up here
        // would read the partner's later block as the next one and scramble the battle. Wait.
        if (blk_ready_.empty()) { ++blk_wait_frames_; return; }
    }
    frame_done_ = false;
    uint64_t limit = total_cycles + (uint64_t)17556 * (double_speed_ ? 2 : 1) + 200;
    while (!frame_done_ && total_cycles < limit) {
        if (r_.pc == blk_addr_ && blk_addr_ && blk_peer_ok_ && link_ && link_->connected() && !halted_) {
            if (!link_block_step()) return; // wait for the partner's block
            continue;
        }
        step();
        if (link_ && total_cycles - link_last_poll_ >= 32) {
            link_last_poll_ = total_cycles; link_->poll(*this);
            if (link_master_due_ && total_cycles >= link_master_due_) link_master_now();
            if (link_wait_reply_ && !link_master_due_) return; // pause here until the reply arrives
        }
    }
    apply_cheats();
    if (!frame_done_) {
        // LCD off (or never reached vblank): show a blank screen
        if (!(lcdc_ & 0x80)) {
            uint32_t white = cgb_ && !compat_ ? 0xFFFFFFFF : dmg_pal_[0];
            for (auto& p : front_) p = white;
        }
    }
}

// ---------------- cheats ----------------

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool GameBoy::add_cheat_code(const std::string& code) {
    std::string h;
    for (char c : code) if (hexv(c) >= 0) h += c; else if (c != '-' && c != ' ') return false;
    std::vector<int> d; for (char c : h) d.push_back(hexv(c));
    if (h.size() == 8 && code.find('-') == std::string::npos) { // GameShark
        int type = d[0] << 4 | d[1];
        GsCheat g;
        g.val = (uint8_t)(d[2] << 4 | d[3]);
        g.addr = (uint16_t)((d[6] << 12) | (d[7] << 8) | (d[4] << 4) | d[5]);
        g.bank = (type & 0xF0) == 0x80 || (type & 0xF0) == 0x90 ? (uint8_t)(type & 7) : 0;
        if (type != 0x01 && type != 0x00 && !(type >= 0x80 && type <= 0x9F)) return false;
        gs_.push_back(g);
        return true;
    }
    if (h.size() == 6 || h.size() == 9) { // Game Genie
        GgCheat g;
        g.val = (uint8_t)(d[0] << 4 | d[1]);
        g.addr = (uint16_t)(((d[5] ^ 0xF) << 12) | (d[2] << 8) | (d[3] << 4) | d[4]);
        g.cmp = -1;
        if (h.size() == 9) {
            int v = (d[6] << 4) | d[8];
            v = ((v >> 2) | (v << 6)) & 0xFF;
            g.cmp = v ^ 0xBA;
        }
        gg_.push_back(g);
        return true;
    }
    return false;
}

void GameBoy::apply_cheats() {
    for (auto& g : gs_) {
        if (g.addr >= 0xD000 && g.addr < 0xE000 && cgb_ && g.bank) wram_[(g.bank & 7) * 0x1000 + (g.addr - 0xD000)] = g.val;
        else if (g.addr >= 0xA000 && g.addr < 0xC000) cart.write_ram(g.addr, g.val);
        else if (g.addr >= 0xC000) bus_write(g.addr, g.val);
    }
}

// ---------------- link cable ----------------

void GameBoy::serial_complete(uint8_t in) {
    serial_log += (char)sb_;
    sb_ = in;
    sc_ &= 0x7F;
    if_ |= 0x08;
}

// Over the internet both Game Boys can try to drive the clock at once (Pokémon's handshake does
// exactly that), and each would then read the other's "I'm the master" byte. So the host (the
// player who made the room) drives the clock; the joiner only starts a transfer itself after
// holding an internal-clock transfer for half a second with nothing from the host, it reads $FF.
static constexpr uint64_t kJoinerMasterDelay = 17556ull * 30;
// A game in a link handshake (armed as receiver, then trying to drive) says so with an 'L' note.
// The host only drives a handshake once the partner said it is in one too: a partner still walking
// around would otherwise answer (its port is armed) and the two games end up out of step.
static constexpr uint64_t kPeerReadyWindow = 17556ull * 120;

void GameBoy::link_master_now() {
    link_master_due_ = 0;
    if (!link_ || !link_wait_reply_) return;
    link_wait_reply_ = false;
    if (link_pending_ >= 0) { uint8_t in = (uint8_t)link_pending_; link_pending_ = -1; link_->send('R', sb_); serial_complete(in); }
    else serial_complete(0xFF); // like real hardware with nobody clocking back: nothing goes over the wire
}

void GameBoy::link_receive(uint8_t type, uint8_t b) {
    if (type == 'R') {
        if (link_wait_reply_ && !link_master_due_) { link_wait_reply_ = false; serial_complete(b); }
        return;
    }
    if (type == 'L') { link_peer_ready_until_ = total_cycles + kPeerReadyWindow; return; }
    if (type == 'K') { // 1 = hello (answer it: the partner may have reconnected and forgotten us), 2 = answer
        blk_peer_ok_ = true;
        if (b == 1 && link_) link_->send('K', 2);
        return;
    }
    if (type == 'c') return;
    if (type == 'C') { // partner waits at its block and clocks its preamble for us
        if (blk_sent_ || link_wait_reply_) return;
        if ((sc_ & 0x81) == 0x80) { link_->send('c', sb_); serial_complete(b); }
        return;
    }
    if (type == 'M' && blk_sent_) { link_->send('R', blk_hl0_); return; } // we wait at our block: answer with its preamble
    if (type == 'B') { if (blk_hdr_ == 0) { blk_in_len_ = b; blk_hdr_ = 1; } else { blk_in_len_ |= b << 8; blk_hdr_ = 0; blk_in_.clear(); if (!blk_in_len_) blk_ready_.push_back({}); } return; }
    if (type == 'b') { if (blk_in_len_ > 0) { blk_in_.push_back(b); if ((int)blk_in_.size() == blk_in_len_) { blk_ready_.push_back(std::move(blk_in_)); blk_in_.clear(); blk_in_len_ = -1; } } return; }
    if (type != 'M') return;
    if (link_wait_reply_) {
        if (link_ && link_->is_host()) return;     // both drove the clock at once: the host keeps the role
        if (link_master_due_) { link_pending_ = b; return; } // joiner hasn't sent yet: answer when it arms as receiver
        link_wait_reply_ = false;
        link_->send('R', sb_);
        serial_complete(b);
        return;
    }
    if ((sc_ & 0x81) == 0x80) { link_->send('R', sb_); serial_complete(b); }
    else link_pending_ = b; // answered when this side arms an external-clock transfer
}

void GameBoy::link_disconnected() {
    link_pending_ = -1; link_master_due_ = 0;
    blk_k_sent_ = blk_peer_ok_ = blk_sent_ = false; blk_ready_.clear(); blk_in_.clear(); blk_in_len_ = -1; blk_hdr_ = 0;
    if (link_wait_reply_) { link_wait_reply_ = false; serial_complete(0xFF); }
}

// ---------------- timer ----------------

bool GameBoy::timer_bit() const {
    static const int bits[4] = {9, 3, 5, 7};
    return (tac_ & 4) && ((div_ >> bits[tac_ & 3]) & 1);
}

void GameBoy::inc_tima() {
    if (++tima_ == 0) tima_overflow_ = true;
}

void GameBoy::div_changed(uint16_t old) {
    static const int bits[4] = {9, 3, 5, 7};
    int b = bits[tac_ & 3];
    if ((tac_ & 4) && ((old >> b) & 1) && !((div_ >> b) & 1)) inc_tima();
    int ab = double_speed_ ? 13 : 12;
    if (((old >> ab) & 1) && !((div_ >> ab) & 1)) apu.frame_sequencer();
}

// ---------------- the master clock ----------------

void GameBoy::tick() {
    total_cycles++;
    tima_reloading_ = false;
    if (tima_overflow_) {
        tima_overflow_ = false;
        tima_ = tma_;
        if_ |= 0x04;
        tima_reloading_ = true;
    }
    uint16_t old = div_;
    div_ += 4;
    div_changed(old);

    if (serial_cycles_ > 0 && --serial_cycles_ == 0) {
        serial_log += (char)sb_;
        sb_ = 0xFF;
        sc_ &= 0x7F;
        if_ |= 0x08;
    }

    if (dma_delay_ > 0 && --dma_delay_ == 0) { dma_active_ = true; dma_pos_ = 0; dma_src_ = dma_next_src_; }
    else if (dma_active_ && dma_pos_ >= 160) dma_active_ = false;
    if (dma_active_) {
        dma_last_ = dma_read(dma_src_ + dma_pos_);
        oam_[dma_pos_] = dma_last_;
        dma_pos_++;
    }

    int dots = double_speed_ ? 2 : 4;
    ppu_tick(dots);
    apu.tick(dots);
}

uint8_t GameBoy::dma_read(uint16_t a) {
    if (a < 0x8000) return cart.read_rom(a);
    if (a < 0xA000) return vram_[vram_bank_ * 0x2000 + (a - 0x8000)];
    if (a < 0xC000) return cart.read_ram(a);
    if (a >= 0xE000) a -= 0x2000;
    if (a < 0xD000) return wram_[a - 0xC000];
    return wram_[wram_bank_ * 0x1000 + (a - 0xD000)];
}

// ---------------- bus ----------------

uint8_t GameBoy::bus_read(uint16_t a) {
    if (dma_active_ && a < 0xFF00) {
        // OAM is locked during OAM DMA; the bus the DMA reads from is busy too
        if (a >= 0xFE00) return 0xFF;
        bool src_vram = dma_src_ >= 0x8000 && dma_src_ < 0xA000;
        bool a_vram = a >= 0x8000 && a < 0xA000;
        if (src_vram == a_vram && !(cgb_ && !a_vram && a >= 0xC000 && dma_src_ < 0xC000) ) return dma_last_;
    }
    if (a < 0x8000) {
        uint8_t v = cart.read_rom(a);
        for (auto& g : gg_) if (g.addr == a && (g.cmp < 0 || g.cmp == v)) return g.val;
        return v;
    }
    if (a < 0xA000) {
        if (mode_ == 3 && (lcdc_ & 0x80)) return 0xFF;
        return vram_[vram_bank_ * 0x2000 + (a - 0x8000)];
    }
    if (a < 0xC000) return cart.read_ram(a);
    if (a < 0xD000) return wram_[a - 0xC000];
    if (a < 0xE000) return wram_[wram_bank_ * 0x1000 + (a - 0xD000)];
    if (a < 0xF000) return wram_[a - 0xE000];
    if (a < 0xFE00) return wram_[wram_bank_ * 0x1000 + (a - 0xF000)];
    if (a < 0xFEA0) {
        if ((lcdc_ & 0x80) && (mode_ == 2 || mode_ == 3)) return 0xFF;
        return oam_[a - 0xFE00];
    }
    if (a < 0xFF00) return cgb_ ? 0x00 : 0x00;
    if (a < 0xFF80) return io_read(a);
    if (a < 0xFFFF) return hram_[a - 0xFF80];
    return ie_;
}

void GameBoy::bus_write(uint16_t a, uint8_t v) {
    if (dma_active_ && a < 0xFF00) {
        if (a >= 0xFE00) return;
        bool src_vram = dma_src_ >= 0x8000 && dma_src_ < 0xA000;
        bool a_vram = a >= 0x8000 && a < 0xA000;
        if (src_vram == a_vram && !(cgb_ && !a_vram && a >= 0xC000 && dma_src_ < 0xC000)) return;
    }
    if (a < 0x8000) { cart.write_rom(a, v); return; }
    if (a < 0xA000) {
        if (mode_ == 3 && (lcdc_ & 0x80)) return;
        vram_[vram_bank_ * 0x2000 + (a - 0x8000)] = v; return;
    }
    if (a < 0xC000) { cart.write_ram(a, v); return; }
    if (a < 0xD000) { wram_[a - 0xC000] = v; return; }
    if (a < 0xE000) { wram_[wram_bank_ * 0x1000 + (a - 0xD000)] = v; return; }
    if (a < 0xF000) { wram_[a - 0xE000] = v; return; }
    if (a < 0xFE00) { wram_[wram_bank_ * 0x1000 + (a - 0xF000)] = v; return; }
    if (a < 0xFEA0) {
        if ((lcdc_ & 0x80) && (mode_ == 2 || mode_ == 3)) return;
        oam_[a - 0xFE00] = v; return;
    }
    if (a < 0xFF00) return;
    if (a < 0xFF80) { io_write(a, v); return; }
    if (a < 0xFFFF) { hram_[a - 0xFF80] = v; return; }
    ie_ = v;
}

uint8_t GameBoy::io_read(uint16_t a) {
    if (a >= 0xFF10 && a <= 0xFF3F) return apu.read(a);
    switch (a) {
    case 0xFF00: {
        uint8_t lo = 0x0F;
        if (!(p1_ & 0x10)) lo &= ~(buttons_ & 0x0F);
        if (!(p1_ & 0x20)) lo &= ~((buttons_ >> 4) & 0x0F);
        return 0xC0 | (p1_ & 0x30) | lo;
    }
    case 0xFF01: return sb_;
    case 0xFF02: return sc_ | (cgb_ ? 0x7C : 0x7E);
    case 0xFF04: return div_ >> 8;
    case 0xFF05: return tima_;
    case 0xFF06: return tma_;
    case 0xFF07: return tac_ | 0xF8;
    case 0xFF0F: return if_ | 0xE0;
    case 0xFF40: return lcdc_;
    case 0xFF41: {
        uint8_t m = (lcdc_ & 0x80) ? mode_ : 0;
        return 0x80 | (stat_ & 0x7C) | m;
    }
    case 0xFF42: return scy_;
    case 0xFF43: return scx_;
    case 0xFF44: return ly_;
    case 0xFF45: return lyc_;
    case 0xFF46: return dma_reg_;
    case 0xFF47: return bgp_;
    case 0xFF48: return obp0_;
    case 0xFF49: return obp1_;
    case 0xFF4A: return wy_;
    case 0xFF4B: return wx_;
    default: break;
    }
    if (cgb_) {
        switch (a) {
        case 0xFF4C: return key0_;
        case 0xFF4D: return compat_ ? 0xFF : (0x7E | (double_speed_ ? 0x80 : 0) | (key1_prep_ ? 1 : 0));
        case 0xFF4F: return compat_ ? 0xFE : (0xFE | vram_bank_);
        case 0xFF55: return (hdma_active_ ? 0x00 : 0x80) | ((hdma_len_ - 1) & 0x7F);
        case 0xFF68: return compat_ ? 0xFF : (bgpi_ | 0x40);
        case 0xFF69: return compat_ ? 0xFF : ((mode_ == 3 && (lcdc_ & 0x80)) ? 0xFF : bg_pal_[bgpi_ & 0x3F]);
        case 0xFF6A: return compat_ ? 0xFF : (obpi_ | 0x40);
        case 0xFF6B: return compat_ ? 0xFF : ((mode_ == 3 && (lcdc_ & 0x80)) ? 0xFF : ob_pal_[obpi_ & 0x3F]);
        case 0xFF6C: return compat_ ? 0xFF : (opri_ | 0xFE);
        case 0xFF70: return compat_ ? 0xFF : (wram_bank_ | 0xF8);
        case 0xFF72: return ff72_;
        case 0xFF73: return ff73_;
        case 0xFF74: return compat_ ? 0xFF : ff74_;
        case 0xFF75: return ff75_ | 0x8F;
        case 0xFF76: return apu.pcm12();
        case 0xFF77: return apu.pcm34();
        default: break;
        }
    }
    return 0xFF;
}

void GameBoy::io_write(uint16_t a, uint8_t v) {
    if (a >= 0xFF10 && a <= 0xFF3F) { apu.write(a, v); return; }
    switch (a) {
    case 0xFF00: p1_ = v & 0x30; return;
    case 0xFF01: sb_ = v; return;
    case 0xFF02:
        sc_ = v & (cgb_ ? 0x83 : 0x81);
        if (link_ && link_->connected()) {
            serial_cycles_ = 0;
            const bool host = link_->is_host(), internal = (v & 0x81) == 0x81;
            if (v & 0x80) link_role_master_ = internal;
            const bool handshake = internal && total_cycles - link_last_ext_arm_ < 4000;
            if (handshake && total_cycles - link_last_ready_note_ > 17556ull * 8) { link_last_ready_note_ = total_cycles; link_->send('L', 0); }
            if ((v & 0x81) == 0x80) {
                link_last_ext_arm_ = total_cycles;
                if (link_master_due_) { link_master_due_ = 0; link_wait_reply_ = false; } // joiner gave up driving: now a receiver
                if (link_pending_ >= 0) { // the partner's byte arrived before this side armed
                    uint8_t in = (uint8_t)link_pending_; link_pending_ = -1;
                    link_->send('R', sb_);
                    serial_complete(in);
                }
            } else if (internal && host && handshake && !link_wait_reply_ && link_pending_ < 0 && total_cycles >= link_peer_ready_until_) {
                serial_complete(0xFF); // partner not in a handshake yet: like a cable with nobody answering
            } else if (internal && host) {
                if (link_pending_ >= 0) { uint8_t in = (uint8_t)link_pending_; link_pending_ = -1; link_->send('R', sb_); serial_complete(in); }
                else if (!link_wait_reply_) { link_->send('M', sb_); link_wait_reply_ = true; } // one byte in flight at a time
            } else if (internal && !link_wait_reply_) {
                // Joiner: hold back only during a handshake (the game just armed as receiver and now
                // tries to drive, as Pokémon's "please wait" loop does). Otherwise drive right away.
                link_wait_reply_ = true;
                if (handshake) link_master_due_ = total_cycles + kJoinerMasterDelay;
                else if (link_pending_ >= 0) { uint8_t in = (uint8_t)link_pending_; link_pending_ = -1; link_wait_reply_ = false; link_->send('R', sb_); serial_complete(in); }
                else link_->send('M', sb_);
            }
            return;
        }
        if ((v & 0x81) == 0x81) serial_cycles_ = (cgb_ && (v & 2)) ? 32 : 1024;
        else if (v & 0x80) { serial_cycles_ = 0; } // external clock: no partner, never completes
        return;
    case 0xFF04: { uint16_t old = div_; div_ = 0; div_changed(old); return; }
    case 0xFF05:
        if (tima_reloading_) return;
        tima_ = v; tima_overflow_ = false; return;
    case 0xFF06:
        tma_ = v; if (tima_reloading_) tima_ = v; return;
    case 0xFF07: {
        bool old = timer_bit();
        tac_ = v & 7;
        if (old && !timer_bit()) inc_tima();
        return;
    }
    case 0xFF0F: if_ = v & 0x1F; return;
    case 0xFF40: {
        bool was = lcdc_ & 0x80;
        lcdc_ = v;
        if (was && !(v & 0x80)) {
            ly_ = 0; line_ = 0; dot_ = 0; mode_ = 0; stat_line_ = false;
        } else if (!was && (v & 0x80)) {
            ly_ = 0; line_ = 0; dot_ = 0; mode_ = 0; lcd_first_line_ = true; wy_hit_ = false; win_line_ = 0;
            update_stat_irq();
        }
        return;
    }
    case 0xFF41: stat_ = (stat_ & 0x07) | (v & 0x78); update_stat_irq(); return;
    case 0xFF42: scy_ = v; return;
    case 0xFF43: scx_ = v; return;
    case 0xFF44: return;
    case 0xFF45: lyc_ = v; update_stat_irq(); return;
    case 0xFF46:
        dma_reg_ = v;
        dma_next_src_ = (uint16_t)(v << 8);
        if (dma_next_src_ >= 0xE000) dma_next_src_ -= 0x2000;
        dma_delay_ = 2;
        return;
    case 0xFF47: bgp_ = v; return;
    case 0xFF48: obp0_ = v; return;
    case 0xFF49: obp1_ = v; return;
    case 0xFF4A: wy_ = v; return;
    case 0xFF4B: wx_ = v; return;
    default: break;
    }
    if (!cgb_) return;
    switch (a) {
    case 0xFF4C: return; // KEY0 is locked after boot
    case 0xFF4D: if (!compat_) key1_prep_ = v & 1; return;
    case 0xFF4F: if (!compat_) vram_bank_ = v & 1; return;
    case 0xFF51: hdma_regs_[0] = v; return;
    case 0xFF52: hdma_regs_[1] = v & 0xF0; return;
    case 0xFF53: hdma_regs_[2] = v & 0x1F; return;
    case 0xFF54: hdma_regs_[3] = v & 0xF0; return;
    case 0xFF55: {
        if (compat_) return;
        if (hdma_active_ && !(v & 0x80)) { hdma_active_ = false; return; }
        hdma_src_ = (uint16_t)((hdma_regs_[0] << 8) | hdma_regs_[1]);
        hdma_dst_ = (uint16_t)(0x8000 | (hdma_regs_[2] << 8) | hdma_regs_[3]);
        hdma_len_ = (v & 0x7F) + 1;
        if (v & 0x80) {
            hdma_active_ = true;
            // If already in HBlank, the first block goes right away
            if ((lcdc_ & 0x80) && mode_ == 0 && ly_ < 144) hdma_pending_ = true;
            if (!(lcdc_ & 0x80)) hdma_pending_ = true;
        } else {
            hdma_active_ = false;
            while (hdma_len_ > 0) hdma_block();
        }
        return;
    }
    case 0xFF68: if (!compat_) bgpi_ = v & 0xBF; return;
    case 0xFF69:
        if (compat_) return;
        if (!(mode_ == 3 && (lcdc_ & 0x80))) bg_pal_[bgpi_ & 0x3F] = v;
        if (bgpi_ & 0x80) bgpi_ = 0x80 | ((bgpi_ + 1) & 0x3F);
        return;
    case 0xFF6A: if (!compat_) obpi_ = v & 0xBF; return;
    case 0xFF6B:
        if (compat_) return;
        if (!(mode_ == 3 && (lcdc_ & 0x80))) ob_pal_[obpi_ & 0x3F] = v;
        if (obpi_ & 0x80) obpi_ = 0x80 | ((obpi_ + 1) & 0x3F);
        return;
    case 0xFF6C: if (!compat_) opri_ = v & 1; return;
    case 0xFF70: if (!compat_) { wram_bank_ = v & 7; if (!wram_bank_) wram_bank_ = 1; } return;
    case 0xFF72: ff72_ = v; return;
    case 0xFF73: ff73_ = v; return;
    case 0xFF74: if (!compat_) ff74_ = v; return;
    case 0xFF75: ff75_ = v & 0x70; return;
    default: return;
    }
}

void GameBoy::hdma_block() {
    for (int i = 0; i < 16; i++) {
        uint16_t s = hdma_src_ + i;
        uint8_t b = (s >= 0x8000 && s < 0xA000) ? 0xFF : dma_read(s);
        vram_[vram_bank_ * 0x2000 + ((hdma_dst_ + i) & 0x1FFF)] = b;
    }
    hdma_src_ += 16;
    hdma_dst_ = 0x8000 | ((hdma_dst_ + 16) & 0x1FFF);
    hdma_len_--;
    if (hdma_len_ <= 0) { hdma_active_ = false; hdma_len_ = 0; }
    int n = double_speed_ ? 16 : 8;
    for (int i = 0; i < n; i++) tick();
}

// ---------------- save states ----------------

namespace {
struct W {
    std::vector<uint8_t>& o;
    template <class T> void operator()(const T& v) { const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T)); }
    void vec(const std::vector<uint8_t>& v) { (*this)((uint32_t)v.size()); o.insert(o.end(), v.begin(), v.end()); }
};
struct R {
    const uint8_t*& p; const uint8_t* e; bool ok = true;
    template <class T> void operator()(T& v) {
        if (!ok || (size_t)(e - p) < sizeof(T)) { ok = false; return; }
        memcpy(&v, p, sizeof(T)); p += sizeof(T);
    }
    void vec(std::vector<uint8_t>& v) {
        uint32_t n = 0; (*this)(n);
        if (!ok || n != v.size() || (size_t)(e - p) < n) { ok = false; return; }
        memcpy(v.data(), p, n); p += n;
    }
};
} // namespace

#define GB_STATE_FIELDS(X) \
    X(r_) X(ime_) X(ei_delay_) X(halted_) X(halt_bug_) X(locked_) X(stopped_) \
    X(div_) X(tima_) X(tma_) X(tac_) X(tima_overflow_) X(tima_reloading_) X(if_) X(ie_) \
    X(oam_) X(hram_) X(wram_bank_) X(vram_bank_) X(p1_) X(sb_) X(sc_) X(serial_cycles_) \
    X(dma_active_) X(dma_delay_) X(dma_src_) X(dma_next_src_) X(dma_last_) X(dma_pos_) X(dma_reg_) \
    X(double_speed_) X(key1_prep_) X(hdma_src_) X(hdma_dst_) X(hdma_len_) X(hdma_active_) X(hdma_pending_) X(hdma_regs_) \
    X(bgpi_) X(obpi_) X(opri_) X(key0_) X(bg_pal_) X(ob_pal_) X(ff72_) X(ff73_) X(ff74_) X(ff75_) \
    X(lcdc_) X(stat_) X(scy_) X(scx_) X(ly_) X(lyc_) X(bgp_) X(obp0_) X(obp1_) X(wy_) X(wx_) \
    X(dot_) X(mode_) X(line_) X(mode3_len_) X(stat_line_) X(wy_hit_) X(win_line_) X(lcd_first_line_) X(oam_irq_early_)

static const uint32_t kStateMagic = 0x4B534742; // "BGSK"

std::vector<uint8_t> GameBoy::save_state() const {
    std::vector<uint8_t> o;
    W w{o};
    w(kStateMagic); w((uint32_t)2); w(cgb_); w(compat_);
#define X(f) w(f);
    GB_STATE_FIELDS(X)
#undef X
    w.vec(wram_); w.vec(vram_);
    cart.serialize(o);
    apu.serialize(o);
    return o;
}

bool GameBoy::load_state(const std::vector<uint8_t>& s) {
    const uint8_t* p = s.data();
    R r{p, s.data() + s.size()};
    uint32_t magic = 0, ver = 0; bool cgb = false, compat = false;
    r(magic); r(ver); r(cgb); r(compat);
    if (!r.ok || magic != kStateMagic || ver != 2 || cgb != cgb_ || compat != compat_) return false;
    GameBoy backup = *this;
#define X(f) r(f);
    GB_STATE_FIELDS(X)
#undef X
    r.vec(wram_); r.vec(vram_);
    if (!r.ok || !cart.deserialize(p, s.data() + s.size()) || !apu.deserialize(p, s.data() + s.size())) {
        *this = backup;
        return false;
    }
    return true;
}

} // namespace gb
