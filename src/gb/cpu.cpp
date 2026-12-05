// Sharp SM83 CPU core. Every memory access costs one M-cycle (tick()), internal delays tick explicitly.
#include "gb.h"

namespace gb {

enum { FZ = 0x80, FN = 0x40, FH = 0x20, FC = 0x10 };

uint8_t GameBoy::fetch() {
    uint8_t v = rd(r_.pc);
    if (halt_bug_) halt_bug_ = false;
    else r_.pc++;
    return v;
}

void GameBoy::push(uint16_t v) {
    r_.sp--; wr(r_.sp, v >> 8);
    r_.sp--; wr(r_.sp, v & 0xFF);
}

uint16_t GameBoy::pop() {
    uint8_t lo = rd(r_.sp++);
    uint8_t hi = rd(r_.sp++);
    return lo | (hi << 8);
}

uint8_t GameBoy::get_r8(int i) {
    switch (i) {
    case 0: return r_.b; case 1: return r_.c; case 2: return r_.d; case 3: return r_.e;
    case 4: return r_.h; case 5: return r_.l; case 6: return rd((r_.h << 8) | r_.l);
    default: return r_.a;
    }
}

void GameBoy::set_r8(int i, uint8_t v) {
    switch (i) {
    case 0: r_.b = v; break; case 1: r_.c = v; break; case 2: r_.d = v; break; case 3: r_.e = v; break;
    case 4: r_.h = v; break; case 5: r_.l = v; break; case 6: wr((r_.h << 8) | r_.l, v); break;
    default: r_.a = v;
    }
}

uint16_t GameBoy::get_rp(int i) const {
    switch (i) {
    case 0: return (r_.b << 8) | r_.c;
    case 1: return (r_.d << 8) | r_.e;
    case 2: return (r_.h << 8) | r_.l;
    default: return r_.sp;
    }
}

void GameBoy::set_rp(int i, uint16_t v) {
    switch (i) {
    case 0: r_.b = v >> 8; r_.c = v & 0xFF; break;
    case 1: r_.d = v >> 8; r_.e = v & 0xFF; break;
    case 2: r_.h = v >> 8; r_.l = v & 0xFF; break;
    default: r_.sp = v;
    }
}

bool GameBoy::cond(int c) const {
    switch (c) {
    case 0: return !(r_.f & FZ);
    case 1: return r_.f & FZ;
    case 2: return !(r_.f & FC);
    default: return r_.f & FC;
    }
}

void GameBoy::alu(int op, uint8_t v) {
    uint8_t a = r_.a;
    int res;
    switch (op) {
    case 0: // ADD
        res = a + v;
        r_.f = ((res & 0xFF) ? 0 : FZ) | (((a & 0xF) + (v & 0xF)) > 0xF ? FH : 0) | (res > 0xFF ? FC : 0);
        r_.a = (uint8_t)res; break;
    case 1: { // ADC
        int c = (r_.f & FC) ? 1 : 0;
        res = a + v + c;
        r_.f = ((res & 0xFF) ? 0 : FZ) | (((a & 0xF) + (v & 0xF) + c) > 0xF ? FH : 0) | (res > 0xFF ? FC : 0);
        r_.a = (uint8_t)res; break;
    }
    case 2: // SUB
        res = a - v;
        r_.f = FN | ((res & 0xFF) ? 0 : FZ) | ((a & 0xF) < (v & 0xF) ? FH : 0) | (res < 0 ? FC : 0);
        r_.a = (uint8_t)res; break;
    case 3: { // SBC
        int c = (r_.f & FC) ? 1 : 0;
        res = a - v - c;
        r_.f = FN | ((res & 0xFF) ? 0 : FZ) | (((a & 0xF) - (v & 0xF) - c) < 0 ? FH : 0) | (res < 0 ? FC : 0);
        r_.a = (uint8_t)res; break;
    }
    case 4: r_.a = a & v; r_.f = (r_.a ? 0 : FZ) | FH; break;
    case 5: r_.a = a ^ v; r_.f = r_.a ? 0 : FZ; break;
    case 6: r_.a = a | v; r_.f = r_.a ? 0 : FZ; break;
    default: // CP
        res = a - v;
        r_.f = FN | ((res & 0xFF) ? 0 : FZ) | ((a & 0xF) < (v & 0xF) ? FH : 0) | (res < 0 ? FC : 0);
        break;
    }
}

uint8_t GameBoy::cb_op(uint8_t y, uint8_t v) {
    uint8_t c = (r_.f & FC) ? 1 : 0, out = 0, res = 0;
    switch (y) {
    case 0: out = v >> 7; res = (uint8_t)((v << 1) | out); break;          // RLC
    case 1: out = v & 1; res = (uint8_t)((v >> 1) | (out << 7)); break;    // RRC
    case 2: out = v >> 7; res = (uint8_t)((v << 1) | c); break;            // RL
    case 3: out = v & 1; res = (uint8_t)((v >> 1) | (c << 7)); break;      // RR
    case 4: out = v >> 7; res = (uint8_t)(v << 1); break;                  // SLA
    case 5: out = v & 1; res = (uint8_t)((v >> 1) | (v & 0x80)); break;    // SRA
    case 6: out = 0; res = (uint8_t)((v >> 4) | (v << 4)); break;          // SWAP
    default: out = v & 1; res = v >> 1; break;                             // SRL
    }
    r_.f = (res ? 0 : FZ) | (out ? FC : 0);
    return res;
}

void GameBoy::execute_cb() {
    uint8_t op = fetch();
    int x = op >> 6, y = (op >> 3) & 7, z = op & 7;
    uint8_t v = get_r8(z);
    switch (x) {
    case 0: set_r8(z, cb_op(y, v)); break;
    case 1: r_.f = (r_.f & FC) | FH | ((v >> y) & 1 ? 0 : FZ); break;
    case 2: set_r8(z, v & ~(1 << y)); break;
    default: set_r8(z, v | (1 << y)); break;
    }
}

void GameBoy::service_interrupts() {
    tick(); tick();
    r_.sp--; wr(r_.sp, r_.pc >> 8);
    uint8_t pending = ie_ & if_ & 0x1F; // IE may have been overwritten by the push above
    r_.sp--; wr(r_.sp, r_.pc & 0xFF);
    ime_ = false;
    if (!pending) { r_.pc = 0; }
    else {
        for (int i = 0; i < 5; i++) if (pending & (1 << i)) { if_ &= ~(1 << i); r_.pc = (uint16_t)(0x40 + i * 8); break; }
    }
    tick();
}

void GameBoy::stop_instr() {
    fetch(); // STOP is followed by a padding byte
    if (cgb_ && key1_prep_) {
        double_speed_ = !double_speed_;
        key1_prep_ = false;
        uint16_t old = div_; div_ = 0; div_changed(old);
        for (int i = 0; i < 2050; i++) tick();
        return;
    }
    stopped_ = true;
    uint16_t old = div_; div_ = 0; div_changed(old);
}

void GameBoy::step() {
    if (locked_) { tick(); return; }
    if (stopped_) { tick(); if (buttons_) stopped_ = false; return; }
    if (hdma_pending_) {
        hdma_pending_ = false;
        if (hdma_active_) hdma_block();
    }
    if (halted_) {
        tick();
        if (!(ie_ & if_ & 0x1F)) return;
        halted_ = false;
        if (!ime_) return;
    }
    if (ime_ && (ie_ & if_ & 0x1F)) { service_interrupts(); return; }
    uint8_t op = fetch();
    execute(op);
    if (ei_delay_ && --ei_delay_ == 0) ime_ = true;
}

void GameBoy::execute(uint8_t op) {
    int x = op >> 6, y = (op >> 3) & 7, z = op & 7, p = y >> 1, q = y & 1;
    switch (x) {
    case 0:
        switch (z) {
        case 0:
            if (y == 0) {} // NOP
            else if (y == 1) { uint16_t a = fetch16(); wr(a, r_.sp & 0xFF); wr(a + 1, r_.sp >> 8); }
            else if (y == 2) { stop_instr(); }
            else {
                int8_t d = (int8_t)fetch();
                if (y == 3 || cond(y - 4)) { tick(); r_.pc = (uint16_t)(r_.pc + d); }
            }
            break;
        case 1:
            if (!q) set_rp(p, fetch16());
            else {
                uint16_t hl = get_rp(2), v = get_rp(p);
                int res = hl + v;
                r_.f = (r_.f & FZ) | (((hl & 0xFFF) + (v & 0xFFF)) > 0xFFF ? FH : 0) | (res > 0xFFFF ? FC : 0);
                set_rp(2, (uint16_t)res);
                tick();
            }
            break;
        case 2: {
            uint16_t addr;
            switch (p) {
            case 0: addr = get_rp(0); break;
            case 1: addr = get_rp(1); break;
            case 2: addr = get_rp(2); set_rp(2, addr + 1); break;
            default: addr = get_rp(2); set_rp(2, addr - 1); break;
            }
            if (!q) wr(addr, r_.a); else r_.a = rd(addr);
            break;
        }
        case 3:
            set_rp(p, (uint16_t)(get_rp(p) + (q ? -1 : 1)));
            tick();
            break;
        case 4: {
            uint8_t v = get_r8(y), r = v + 1;
            r_.f = (r_.f & FC) | (r ? 0 : FZ) | ((v & 0xF) == 0xF ? FH : 0);
            set_r8(y, r);
            break;
        }
        case 5: {
            uint8_t v = get_r8(y), r = v - 1;
            r_.f = (r_.f & FC) | FN | (r ? 0 : FZ) | ((v & 0xF) == 0 ? FH : 0);
            set_r8(y, r);
            break;
        }
        case 6: { uint8_t n = fetch(); set_r8(y, n); break; }
        default:
            switch (y) {
            case 0: { uint8_t c = r_.a >> 7; r_.a = (uint8_t)((r_.a << 1) | c); r_.f = c ? FC : 0; break; } // RLCA
            case 1: { uint8_t c = r_.a & 1; r_.a = (uint8_t)((r_.a >> 1) | (c << 7)); r_.f = c ? FC : 0; break; } // RRCA
            case 2: { uint8_t c = r_.a >> 7; r_.a = (uint8_t)((r_.a << 1) | ((r_.f & FC) ? 1 : 0)); r_.f = c ? FC : 0; break; } // RLA
            case 3: { uint8_t c = r_.a & 1; r_.a = (uint8_t)((r_.a >> 1) | ((r_.f & FC) ? 0x80 : 0)); r_.f = c ? FC : 0; break; } // RRA
            case 4: { // DAA
                uint8_t a = r_.a; bool c = r_.f & FC;
                if (!(r_.f & FN)) {
                    if (c || a > 0x99) { a += 0x60; c = true; }
                    if ((r_.f & FH) || (a & 0x0F) > 0x09) a += 0x06;
                } else {
                    if (c) a -= 0x60;
                    if (r_.f & FH) a -= 0x06;
                }
                r_.a = a;
                r_.f = (r_.f & FN) | (a ? 0 : FZ) | (c ? FC : 0);
                break;
            }
            case 5: r_.a = ~r_.a; r_.f |= FN | FH; break;            // CPL
            case 6: r_.f = (r_.f & FZ) | FC; break;                   // SCF
            default: r_.f = (r_.f & FZ) | ((r_.f & FC) ? 0 : FC); break; // CCF
            }
        }
        break;
    case 1:
        if (op == 0x76) { // HALT
            if (!ime_ && (ie_ & if_ & 0x1F)) halt_bug_ = true;
            else halted_ = true;
            break;
        }
        if (op == 0x40) { // LD B,B: mooneye test-suite debug breakpoint
            if (r_.b == 3 && r_.c == 5 && r_.d == 8 && r_.e == 13 && r_.h == 21 && r_.l == 34) mooneye_result = 1;
            else if (r_.b == 0x42 && r_.c == 0x42 && r_.d == 0x42 && r_.e == 0x42 && r_.h == 0x42 && r_.l == 0x42) mooneye_result = -1;
        }
        set_r8(y, get_r8(z));
        break;
    case 2:
        alu(y, get_r8(z));
        break;
    default:
        switch (z) {
        case 0:
            if (y < 4) { tick(); if (cond(y)) { r_.pc = pop(); tick(); } }
            else if (y == 4) { uint8_t n = fetch(); wr(0xFF00 | n, r_.a); }
            else if (y == 6) { uint8_t n = fetch(); r_.a = rd(0xFF00 | n); }
            else if (y == 5) { // ADD SP,d
                int8_t d = (int8_t)fetch(); uint16_t sp = r_.sp;
                r_.f = (((sp & 0xF) + (d & 0xF)) > 0xF ? FH : 0) | (((sp & 0xFF) + (uint8_t)d) > 0xFF ? FC : 0);
                r_.sp = (uint16_t)(sp + d);
                tick(); tick();
            } else { // LD HL,SP+d
                int8_t d = (int8_t)fetch(); uint16_t sp = r_.sp;
                r_.f = (((sp & 0xF) + (d & 0xF)) > 0xF ? FH : 0) | (((sp & 0xFF) + (uint8_t)d) > 0xFF ? FC : 0);
                set_rp(2, (uint16_t)(sp + d));
                tick();
            }
            break;
        case 1:
            if (!q) {
                uint16_t v = pop();
                if (p == 3) { r_.a = v >> 8; r_.f = v & 0xF0; }
                else set_rp(p, v);
            } else {
                switch (p) {
                case 0: r_.pc = pop(); tick(); break;                          // RET
                case 1: r_.pc = pop(); tick(); ime_ = true; ei_delay_ = 0; break; // RETI
                case 2: r_.pc = get_rp(2); break;                              // JP HL
                default: r_.sp = get_rp(2); tick(); break;                     // LD SP,HL
                }
            }
            break;
        case 2:
            if (y < 4) { uint16_t a = fetch16(); if (cond(y)) { tick(); r_.pc = a; } }
            else if (y == 4) wr(0xFF00 | r_.c, r_.a);
            else if (y == 5) { uint16_t a = fetch16(); wr(a, r_.a); }
            else if (y == 6) r_.a = rd(0xFF00 | r_.c);
            else { uint16_t a = fetch16(); r_.a = rd(a); }
            break;
        case 3:
            if (y == 0) { uint16_t a = fetch16(); tick(); r_.pc = a; }
            else if (y == 1) execute_cb();
            else if (y == 6) { ime_ = false; ei_delay_ = 0; }
            else if (y == 7) { if (!ime_ && !ei_delay_) ei_delay_ = 2; }
            else { locked_ = true; }
            break;
        case 4:
            if (y < 4) { uint16_t a = fetch16(); if (cond(y)) { tick(); push(r_.pc); r_.pc = a; } }
            else locked_ = true;
            break;
        case 5:
            if (!q) {
                uint16_t v = p == 3 ? (uint16_t)((r_.a << 8) | r_.f) : get_rp(p);
                tick(); push(v);
            } else if (p == 0) { uint16_t a = fetch16(); tick(); push(r_.pc); r_.pc = a; }
            else locked_ = true;
            break;
        case 6: alu(y, fetch()); break;
        default: tick(); push(r_.pc); r_.pc = (uint16_t)(y * 8); break;
        }
    }
}

} // namespace gb
