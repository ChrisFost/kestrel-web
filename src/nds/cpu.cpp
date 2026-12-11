// ARM interpreter for the DS: ARM946E-S (ARMv5TE) and ARM7TDMI (ARMv4T), written from GBATEK's ARM CPU
// reference. Shares its structure with Kestrel's GBA core.
#include <cstdlib>
#include "nds.h"
#include <cstring>

namespace nds {

enum { MODE_USR = 0x10, MODE_FIQ = 0x11, MODE_IRQ = 0x12, MODE_SVC = 0x13, MODE_ABT = 0x17, MODE_UND = 0x1B, MODE_SYS = 0x1F };
enum : uint32_t { FN = 0x80000000u, FZ = 0x40000000u, FC = 0x20000000u, FV = 0x10000000u, FQ = 0x08000000u, FI = 0x80, FT = 0x20 };

uint32_t Cpu::rd32(uint32_t a) { cycles++; return v5 ? sys->a9_read32(a) : sys->a7_read32(a); }
uint16_t Cpu::rd16(uint32_t a) { cycles++; return v5 ? sys->a9_read16(a) : sys->a7_read16(a); }
uint8_t Cpu::rd8(uint32_t a) { cycles++; return v5 ? sys->a9_read8(a) : sys->a7_read8(a); }
void Cpu::wr32(uint32_t a, uint32_t v) { cycles++; if (v5) sys->a9_write32(a, v); else sys->a7_write32(a, v); }
void Cpu::wr16(uint32_t a, uint16_t v) { cycles++; if (v5) sys->a9_write16(a, v); else sys->a7_write16(a, v); }
void Cpu::wr8(uint32_t a, uint8_t v) { cycles++; if (v5) sys->a9_write8(a, v); else sys->a7_write8(a, v); }
uint32_t Cpu::fetch32(uint32_t a) { return v5 ? sys->a9_fetch32(a) : sys->a7_read32(a); }
uint16_t Cpu::fetch16(uint32_t a) { return v5 ? sys->a9_fetch16(a) : sys->a7_read16(a); }

void Cpu::reset() {
    std::memset(r, 0, sizeof r); cpsr = MODE_SVC | 0xC0;
    std::memset(spsr_, 0, sizeof spsr_); std::memset(bank13, 0, sizeof bank13); std::memset(bank14, 0, sizeof bank14);
    std::memset(fiq8, 0, sizeof fiq8); std::memset(usr8, 0, sizeof usr8);
    halted = intrwait = flushed = false; cycles = 0; time = 0;
}

int Cpu::mode_slot(uint32_t m) const {
    switch (m & 0x1F) {
    case MODE_FIQ: return 1; case MODE_IRQ: return 2; case MODE_SVC: return 3; case MODE_ABT: return 4; case MODE_UND: return 5;
    default: return 0;
    }
}

uint32_t& Cpu::spsr() {
    thread_local uint32_t dummy;
    int s = mode_slot(cpsr);
    if (!s) { dummy = cpsr; return dummy; }
    return spsr_[s];
}

void Cpu::switch_mode(uint32_t nm) {
    uint32_t om = cpsr & 0x1F; nm &= 0x1F;
    if (om == nm) return;
    int os = mode_slot(om), ns = mode_slot(nm);
    if (os != ns) {
        bank13[os] = r[13]; bank14[os] = r[14];
        r[13] = bank13[ns]; r[14] = bank14[ns];
        if (os == 1) for (int i = 0; i < 5; i++) { fiq8[i] = r[8 + i]; r[8 + i] = usr8[i]; }
        if (ns == 1) for (int i = 0; i < 5; i++) { usr8[i] = r[8 + i]; r[8 + i] = fiq8[i]; }
    }
    cpsr = (cpsr & ~0x1Fu) | nm;
}

bool Cpu::cond(uint32_t c) const {
    bool n = cpsr & FN, z = cpsr & FZ, cy = cpsr & FC, v = cpsr & FV;
    switch (c) {
    case 0x0: return z; case 0x1: return !z; case 0x2: return cy; case 0x3: return !cy;
    case 0x4: return n; case 0x5: return !n; case 0x6: return v; case 0x7: return !v;
    case 0x8: return cy && !z; case 0x9: return !cy || z; case 0xA: return n == v; case 0xB: return n != v;
    case 0xC: return !z && n == v; case 0xD: return z || n != v; case 0xE: return true;
    default: return false;
    }
}

uint32_t Cpu::shift(uint32_t v, int type, int amt, bool& carry, bool imm) {
    carry = flag_c();
    switch (type) {
    case 0:
        if (amt == 0) return v;
        if (amt < 32) { carry = (v >> (32 - amt)) & 1; return v << amt; }
        carry = amt == 32 ? (v & 1) : 0; return 0;
    case 1:
        if (amt == 0) { if (!imm) return v; amt = 32; }
        if (amt < 32) { carry = (v >> (amt - 1)) & 1; return v >> amt; }
        carry = amt == 32 ? (v >> 31) : 0; return 0;
    case 2:
        if (amt == 0) { if (!imm) return v; amt = 32; }
        if (amt < 32) { carry = (v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt); }
        carry = v >> 31; return (v >> 31) ? 0xFFFFFFFF : 0;
    default:
        if (amt == 0) {
            if (!imm) return v;
            bool c = flag_c(); carry = v & 1; return (v >> 1) | (c ? 0x80000000 : 0);
        }
        amt &= 31;
        if (amt == 0) { carry = v >> 31; return v; }
        carry = (v >> (amt - 1)) & 1;
        return (v >> amt) | (v << (32 - amt));
    }
}

uint32_t Cpu::add(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint64_t rr = (uint64_t)a + b + c; uint32_t res = (uint32_t)rr;
    if (s) { set_nz(res); set_c(rr >> 32); set_v(~(a ^ b) & (a ^ res) & 0x80000000); }
    return res;
}

uint32_t Cpu::sub(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint32_t res = (uint32_t)((uint64_t)a - b - (1 - c));
    if (s) { set_nz(res); set_c(((uint64_t)a) >= ((uint64_t)b + (1 - c))); set_v((a ^ b) & (a ^ res) & 0x80000000); }
    return res;
}

void Cpu::branch_to(uint32_t addr) {
    r[15] = thumb() ? (addr & ~1u) : (addr & ~3u);
    flushed = true;
    cycles += 2;
}

void Cpu::load_pc(uint32_t v) {
    if (v5) { if (v & 1) cpsr |= FT; else cpsr &= ~FT; }
    branch_to(v);
}

void Cpu::exception(uint32_t vector, uint32_t mode, uint32_t ret) {
    uint32_t old = cpsr;
    switch_mode(mode);
    spsr() = old;
    r[14] = ret;
    cpsr &= ~FT; cpsr |= FI;
    if (mode == MODE_FIQ) cpsr |= 0x40;
    branch_to(exc_base + vector);
}

void Cpu::irq() {
    uint32_t next = r[15] - (thumb() ? 4 : 8);
    exception(0x18, MODE_IRQ, next + 4);
    r[15] += 8; flushed = false;
}

int Cpu::step() {
    cycles = 0;
    if (halted) {
        if (sys->irq_wake(v5)) halted = false;
        else return 0; // caller skips ahead
    }
    if (!(cpsr & FI) && sys->irq_pending(v5)) irq();
    flushed = false;
    if (thumb()) {
        uint32_t pc = r[15] - 4;
        uint16_t op = fetch16(pc);
        thumb_exec(op);
        if (flushed) { r[15] += thumb() ? 4 : 8; idle = r[15] == pc + 4 && thumb(); } else r[15] += 2;
    } else {
        uint32_t pc = r[15] - 8;
        uint32_t op = fetch32(pc);
        uint32_t c = op >> 28;
        if (c == 0xE || cond(c)) arm_exec(op);
        else if (c == 0xF && v5) {
            if ((op & 0x0E000000) == 0x0A000000) { // BLX immediate
                int32_t off = ((int32_t)(op << 8) >> 6) | ((op >> 23) & 2);
                r[14] = r[15] - 4; cpsr |= FT; branch_to(r[15] + off);
            } // PLD and others: no-op
        }
        if (flushed) { r[15] += thumb() ? 4 : 8; idle = r[15] == pc + 8 && !thumb(); } else r[15] += 4;
    }
    return cycles + 1;
}

// ---------------------------------------------------------------- ARM

void Cpu::arm_data_proc(uint32_t op) {
    int opc = (op >> 21) & 0xF; bool s = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
    uint32_t op2; bool carry = flag_c();
    uint32_t a = r[rn];
    if (op & (1 << 25)) {
        uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2;
        op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        if (rot) carry = op2 >> 31;
    } else {
        int rm = op & 0xF, type = (op >> 5) & 3;
        uint32_t v = r[rm];
        if (op & 0x10) {
            int amt = r[(op >> 8) & 0xF] & 0xFF;
            if (rm == 15) v += 4;
            if (rn == 15) a += 4;
            cycles++;
            op2 = shift(v, type, amt, carry, false);
        } else op2 = shift(v, type, (op >> 7) & 0x1F, carry, true);
    }
    bool logical = false; uint32_t res = 0; bool cf = flag_c();
    bool sf = s && rd != 15;
    switch (opc) {
    case 0x0: res = a & op2; logical = true; break;
    case 0x1: res = a ^ op2; logical = true; break;
    case 0x2: res = sub(a, op2, 1, sf); break;
    case 0x3: res = sub(op2, a, 1, sf); break;
    case 0x4: res = add(a, op2, 0, sf); break;
    case 0x5: res = add(a, op2, cf, sf); break;
    case 0x6: res = sub(a, op2, cf, sf); break;
    case 0x7: res = sub(op2, a, cf, sf); break;
    case 0x8: res = a & op2; logical = true; break;
    case 0x9: res = a ^ op2; logical = true; break;
    case 0xA: res = sub(a, op2, 1, true); break;
    case 0xB: res = add(a, op2, 0, true); break;
    case 0xC: res = a | op2; logical = true; break;
    case 0xD: res = op2; logical = true; break;
    case 0xE: res = a & ~op2; logical = true; break;
    default: res = ~op2; logical = true; break;
    }
    bool test = opc >= 0x8 && opc <= 0xB;
    if (logical && s && !(rd == 15 && !test)) { set_nz(res); set_c(carry); }
    if (test) {
        if (rd == 15 && s && mode_slot(cpsr)) { uint32_t sp = spsr(); switch_mode(sp & 0x1F); cpsr = sp; }
        return;
    }
    if (rd == 15) {
        if (s) { uint32_t sp = spsr(); switch_mode(sp & 0x1F); cpsr = sp; }
        branch_to(res);
    } else r[rd] = res;
}

void Cpu::arm_block(uint32_t op) {
    bool pre = (op >> 24) & 1, up = (op >> 23) & 1, sbit = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF;
    uint16_t list = op & 0xFFFF;
    int n = __builtin_popcount(list);
    uint32_t base = r[rn];
    bool empty = list == 0;
    if (empty) { list = 0x8000; n = 16; }
    uint32_t start = up ? (pre ? base + 4 : base) : (pre ? base - 4 * n : base - 4 * n + 4);
    uint32_t newbase = up ? base + 4 * n : base - 4 * n;
    bool user_bank = sbit && !(load && (list & 0x8000));
    uint32_t oldmode = cpsr & 0x1F;
    if (user_bank) switch_mode(MODE_USR);
    uint32_t addr = start;
    if (load) {
        bool rn_in = list & (1 << rn);
        // ARMv4: writeback then loaded value wins. ARMv5: base written back only if Rn is not the last register or the only one
        bool do_wb = wb;
        if (rn_in && v5) { int last = 31 - __builtin_clz(list); do_wb = wb && (last != rn || (list == (1 << rn))) ; if (list == (1u << rn)) do_wb = false; }
        else if (rn_in) do_wb = false;
        uint32_t pcv = 0; bool pc = false;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            uint32_t v = rd32(addr & ~3u);
            if (i == 15) { pcv = v; pc = true; } else r[i] = v;
            addr += 4;
        }
        if (do_wb || (wb && !rn_in)) r[rn] = newbase;
        if (pc) {
            if (sbit) { uint32_t sp = spsr(); switch_mode(sp & 0x1F); cpsr = sp; branch_to(pcv); }
            else load_pc(pcv);
        }
    } else {
        int lowest = __builtin_ctz(list);
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            uint32_t v = r[i];
            if (i == 15) v += 4;
            if (i == rn && wb && !v5) v = (i == lowest) ? base : newbase;
            wr32(addr & ~3u, v);
            addr += 4;
        }
        if (wb) r[rn] = newbase;
    }
    if (user_bank) switch_mode(oldmode);
    if (empty && wb && !v5) r[rn] = up ? base + 0x40 : base - 0x40;
}

static inline int32_t sat32(int64_t v, bool& q) {
    if (v > INT32_MAX) { q = true; return INT32_MAX; }
    if (v < INT32_MIN) { q = true; return INT32_MIN; }
    return (int32_t)v;
}

void Cpu::arm_v5_misc(uint32_t op) {
    // CLZ
    if ((op & 0x0FFF0FF0) == 0x016F0F10) { uint32_t v = r[op & 0xF]; r[(op >> 12) & 0xF] = v ? __builtin_clz(v) : 32; return; }
    // QADD/QSUB/QDADD/QDSUB
    if ((op & 0x0F900FF0) == 0x01000050) {
        int rd = (op >> 12) & 0xF, rn = (op >> 16) & 0xF, rm = op & 0xF;
        bool q = false; int64_t b = (int32_t)r[rn];
        if (op & (1 << 22)) b = sat32(b * 2, q);
        int64_t res = (op & (1 << 21)) ? (int64_t)(int32_t)r[rm] - b : (int64_t)(int32_t)r[rm] + b;
        r[rd] = (uint32_t)sat32(res, q);
        if (q) cpsr |= FQ;
        return;
    }
    // signed halfword multiplies
    int opx = (op >> 21) & 3;
    int rd = (op >> 16) & 0xF, rn = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
    bool x = op & 0x20, y = op & 0x40;
    int32_t a = x ? (int16_t)(r[rm] >> 16) : (int16_t)r[rm];
    int32_t b = y ? (int16_t)(r[rs] >> 16) : (int16_t)r[rs];
    switch (opx) {
    case 0: { // SMLAxy
        int64_t res = (int64_t)(a * b) + (int32_t)r[rn];
        if (res > INT32_MAX || res < INT32_MIN) cpsr |= FQ;
        r[rd] = (uint32_t)res; break;
    }
    case 1: { // SMLAWy / SMULWy
        int64_t m = ((int64_t)(int32_t)r[rm] * b) >> 16;
        if (!x) { int64_t res = m + (int32_t)r[rn]; if (res > INT32_MAX || res < INT32_MIN) cpsr |= FQ; r[rd] = (uint32_t)res; }
        else r[rd] = (uint32_t)m;
        break;
    }
    case 2: { // SMLALxy
        int64_t acc = (int64_t)(((uint64_t)r[rd] << 32) | r[rn]);
        acc += (int64_t)a * b;
        r[rn] = (uint32_t)acc; r[rd] = (uint32_t)((uint64_t)acc >> 32); cycles++; break;
    }
    default: r[rd] = (uint32_t)(a * b); break; // SMULxy
    }
}

void Cpu::arm_exec(uint32_t op) {
    // BX / BLX register
    if ((op & 0x0FFFFFD0) == 0x012FFF10) {
        uint32_t t = r[op & 0xF];
        if (op & 0x20) { if (!v5) return; r[14] = r[15] - 4; }
        if (t & 1) cpsr |= FT; else cpsr &= ~FT;
        branch_to(t);
        return;
    }
    if (v5 && (op & 0x0F900010) == 0x01000000 && (op & 0x80) && !(op & 0x10)) { arm_v5_misc(op); return; } // SMLAxy family
    if (v5 && ((op & 0x0FFF0FF0) == 0x016F0F10 || (op & 0x0F900FF0) == 0x01000050)) { arm_v5_misc(op); return; }
    // multiply
    if ((op & 0x0FC000F0) == 0x00000090) {
        int rd = (op >> 16) & 0xF, rn = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
        uint32_t res = r[rm] * r[rs];
        cycles += 2;
        if (op & (1 << 21)) res += r[rn];
        r[rd] = res;
        if (op & (1 << 20)) set_nz(res);
        return;
    }
    if ((op & 0x0F8000F0) == 0x00800090) {
        int hi = (op >> 16) & 0xF, lo = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
        bool sign = (op >> 22) & 1;
        uint64_t res = sign ? (uint64_t)((int64_t)(int32_t)r[rm] * (int64_t)(int32_t)r[rs]) : (uint64_t)r[rm] * r[rs];
        cycles += 3;
        if (op & (1 << 21)) res += ((uint64_t)r[hi] << 32) | r[lo];
        r[lo] = (uint32_t)res; r[hi] = (uint32_t)(res >> 32);
        if (op & (1 << 20)) cpsr = (cpsr & 0x3FFFFFFF) | ((res >> 63) ? FN : 0) | (res == 0 ? FZ : 0);
        return;
    }
    // swap
    if ((op & 0x0FB00FF0) == 0x01000090) {
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, rm = op & 0xF;
        uint32_t a = r[rn];
        if (op & (1 << 22)) { uint8_t t = rd8(a); wr8(a, (uint8_t)r[rm]); r[rd] = t; }
        else { uint32_t t = ldr_rot(a); wr32(a & ~3u, r[rm]); r[rd] = t; }
        return;
    }
    // halfword / signed / doubleword transfers
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {
        bool pre = (op >> 24) & 1, up = (op >> 23) & 1, imm = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, sh = (op >> 5) & 3;
        uint32_t off = imm ? (((op >> 4) & 0xF0) | (op & 0xF)) : r[op & 0xF];
        uint32_t base = r[rn];
        uint32_t addr = pre ? (up ? base + off : base - off) : base;
        uint32_t post = up ? base + off : base - off;
        if (!load && sh != 1) { // LDRD / STRD (ARMv5TE)
            if (!v5) return;
            if (sh == 2) { r[rd] = rd32(addr & ~3u); r[(rd + 1) & 15] = rd32((addr + 4) & ~3u); }
            else { wr32(addr & ~3u, r[rd]); wr32((addr + 4) & ~3u, r[(rd + 1) & 15]); }
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
            return;
        }
        if (load) {
            uint32_t v;
            if (sh == 1) { v = rd16(addr & ~1u); if ((addr & 1) && !v5) v = (v >> 8) | (v << 24); }
            else if (sh == 2) v = (uint32_t)(int32_t)(int8_t)rd8(addr);
            else {
                if ((addr & 1) && !v5) v = (uint32_t)(int32_t)(int8_t)rd8(addr);
                else v = (uint32_t)(int32_t)(int16_t)rd16(addr & ~1u);
            }
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
            if (rd == 15) branch_to(v); else r[rd] = v;
        } else {
            uint32_t v = r[rd]; if (rd == 15) v += 4;
            wr16(addr & ~1u, (uint16_t)v);
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
        }
        return;
    }
    // MRS
    if ((op & 0x0FBF0FFF) == 0x010F0000) { r[(op >> 12) & 0xF] = (op & (1 << 22)) ? spsr() : cpsr; return; }
    // MSR
    if ((op & 0x0DB0F000) == 0x0120F000) {
        uint32_t v;
        if (op & (1 << 25)) { uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2; v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm; }
        else v = r[op & 0xF];
        uint32_t mask = 0;
        if (op & (1 << 16)) mask |= 0x000000FF;
        if (op & (1 << 17)) mask |= 0x0000FF00;
        if (op & (1 << 18)) mask |= 0x00FF0000;
        if (op & (1 << 19)) mask |= 0xFF000000;
        if (op & (1 << 22)) {
            if (mode_slot(cpsr)) { uint32_t& sp = spsr(); sp = (sp & ~mask) | (v & mask); }
        } else {
            if ((cpsr & 0x1F) == MODE_USR) mask &= 0xFF000000;
            uint32_t nv = (cpsr & ~mask) | (v & mask);
            if (mask & 0xFF) switch_mode(nv & 0x1F);
            cpsr = (nv & ~(0x1Fu | FT)) | (cpsr & (0x1F | FT));
        }
        return;
    }
    switch ((op >> 25) & 7) {
    case 0: case 1: arm_data_proc(op); return;
    case 2: case 3: {
        if ((op & (1 << 25)) && (op & 0x10)) { exception(0x04, MODE_UND, r[15] - 4); return; }
        bool pre = (op >> 24) & 1, up = (op >> 23) & 1, byte = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
        uint32_t off;
        if (op & (1 << 25)) { bool c; off = shift(r[op & 0xF], (op >> 5) & 3, (op >> 7) & 0x1F, c, true); }
        else off = op & 0xFFF;
        uint32_t base = r[rn];
        uint32_t addr = pre ? (up ? base + off : base - off) : base;
        uint32_t post = up ? base + off : base - off;
        if (load) {
            uint32_t v = byte ? rd8(addr) : ldr_rot(addr);
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
            if (rd == 15) load_pc(v); else r[rd] = v;
        } else {
            uint32_t v = r[rd]; if (rd == 15) v += 4;
            if (byte) wr8(addr, (uint8_t)v); else wr32(addr & ~3u, v);
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
        }
        return;
    }
    case 4: arm_block(op); return;
    case 5: {
        int32_t off = (int32_t)(op << 8) >> 6;
        if (op & (1 << 24)) r[14] = r[15] - 4;
        branch_to(r[15] + off);
        return;
    }
    case 7:
        if ((op & 0x0F000000) == 0x0F000000) { sys->swi(*this, (op >> 16) & 0xFF); return; }
        if ((op & 0x0F000010) == 0x0E000010) { // MCR / MRC
            int cp = (op >> 8) & 0xF;
            if (cp == 15 && v5) {
                int crn = (op >> 16) & 0xF, crm = op & 0xF, op2 = (op >> 5) & 7, rd = (op >> 12) & 0xF;
                if (op & (1 << 20)) { uint32_t v = sys->cp15_mrc(crn, crm, op2); if (rd == 15) cpsr = (cpsr & 0x0FFFFFFF) | (v & 0xF0000000); else r[rd] = v; }
                else { if (sys->cp15_mcr(crn, crm, op2, r[rd])) halted = true; }
            }
            return;
        }
        return; // CDP etc: ignored
    case 6: return; // LDC/STC: ignored
    default:
        exception(0x04, MODE_UND, r[15] - 4);
        return;
    }
}

// ---------------------------------------------------------------- Thumb

void Cpu::thumb_exec(uint16_t op) {
    switch (op >> 13) {
    case 0: {
        if ((op >> 11) == 3) {
            int rd = op & 7, rs = (op >> 3) & 7; uint32_t v = (op & 0x400) ? ((op >> 6) & 7) : r[(op >> 6) & 7];
            r[rd] = (op & 0x200) ? sub(r[rs], v, 1, true) : add(r[rs], v, 0, true);
        } else {
            int rd = op & 7, rs = (op >> 3) & 7, amt = (op >> 6) & 0x1F; bool c;
            r[rd] = shift(r[rs], (op >> 11) & 3, amt, c, true);
            set_nz(r[rd]); set_c(c);
        }
        return;
    }
    case 1: {
        int rd = (op >> 8) & 7; uint32_t imm = op & 0xFF;
        switch ((op >> 11) & 3) {
        case 0: r[rd] = imm; set_nz(imm); break;
        case 1: sub(r[rd], imm, 1, true); break;
        case 2: r[rd] = add(r[rd], imm, 0, true); break;
        default: r[rd] = sub(r[rd], imm, 1, true); break;
        }
        return;
    }
    case 2: {
        if ((op >> 10) == 0x10) {
            int rd = op & 7, rs = (op >> 3) & 7; uint32_t a = r[rd], b = r[rs]; bool c;
            switch ((op >> 6) & 0xF) {
            case 0x0: r[rd] = a & b; set_nz(r[rd]); break;
            case 0x1: r[rd] = a ^ b; set_nz(r[rd]); break;
            case 0x2: r[rd] = shift(a, 0, b & 0xFF, c, false); set_nz(r[rd]); set_c(c); break;
            case 0x3: r[rd] = shift(a, 1, b & 0xFF, c, false); set_nz(r[rd]); set_c(c); break;
            case 0x4: r[rd] = shift(a, 2, b & 0xFF, c, false); set_nz(r[rd]); set_c(c); break;
            case 0x5: r[rd] = add(a, b, flag_c(), true); break;
            case 0x6: r[rd] = sub(a, b, flag_c(), true); break;
            case 0x7: r[rd] = shift(a, 3, b & 0xFF, c, false); set_nz(r[rd]); set_c(c); break;
            case 0x8: set_nz(a & b); break;
            case 0x9: r[rd] = sub(0, b, 1, true); break;
            case 0xA: sub(a, b, 1, true); break;
            case 0xB: add(a, b, 0, true); break;
            case 0xC: r[rd] = a | b; set_nz(r[rd]); break;
            case 0xD: cycles += 2; r[rd] = a * b; set_nz(r[rd]); break;
            case 0xE: r[rd] = a & ~b; set_nz(r[rd]); break;
            default: r[rd] = ~b; set_nz(r[rd]); break;
            }
            return;
        }
        if ((op >> 10) == 0x11) {
            int rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 0xF;
            uint32_t v = r[rs];
            switch ((op >> 8) & 3) {
            case 0: if (rd == 15) branch_to(r[15] + v); else r[rd] += v; break;
            case 1: sub(r[rd], v, 1, true); break;
            case 2: if (rd == 15) branch_to(v); else r[rd] = v; break;
            default:
                if ((op & 0x80) && v5) r[14] = (r[15] - 2) | 1; // BLX
                if (v & 1) cpsr |= FT; else cpsr &= ~FT;
                branch_to(v);
                break;
            }
            return;
        }
        if ((op >> 11) == 0x09) {
            uint32_t a = (r[15] & ~2u) + ((op & 0xFF) << 2);
            r[(op >> 8) & 7] = rd32(a);
            return;
        }
        int rd = op & 7; uint32_t a = r[(op >> 3) & 7] + r[(op >> 6) & 7];
        switch ((op >> 9) & 7) {
        case 0: wr32(a & ~3u, r[rd]); break;
        case 1: wr16(a & ~1u, (uint16_t)r[rd]); break;
        case 2: wr8(a, (uint8_t)r[rd]); break;
        case 3: r[rd] = (uint32_t)(int32_t)(int8_t)rd8(a); break;
        case 4: r[rd] = ldr_rot(a); break;
        case 5: { uint32_t v = rd16(a & ~1u); if ((a & 1) && !v5) v = (v >> 8) | (v << 24); r[rd] = v; break; }
        case 6: r[rd] = rd8(a); break;
        default:
            r[rd] = ((a & 1) && !v5) ? (uint32_t)(int32_t)(int8_t)rd8(a) : (uint32_t)(int32_t)(int16_t)rd16(a & ~1u);
            break;
        }
        return;
    }
    case 3: {
        int rd = op & 7; uint32_t base = r[(op >> 3) & 7]; uint32_t off = (op >> 6) & 0x1F;
        bool byte = (op >> 12) & 1, load = (op >> 11) & 1;
        if (byte) { uint32_t a = base + off; if (load) r[rd] = rd8(a); else wr8(a, (uint8_t)r[rd]); }
        else { uint32_t a = base + off * 4; if (load) r[rd] = ldr_rot(a); else wr32(a & ~3u, r[rd]); }
        return;
    }
    case 4: {
        if (!(op & 0x1000)) {
            int rd = op & 7; uint32_t a = r[(op >> 3) & 7] + ((op >> 6) & 0x1F) * 2;
            if (op & 0x800) { uint32_t v = rd16(a & ~1u); if ((a & 1) && !v5) v = (v >> 8) | (v << 24); r[rd] = v; }
            else wr16(a & ~1u, (uint16_t)r[rd]);
        } else {
            int rd = (op >> 8) & 7; uint32_t a = r[13] + ((op & 0xFF) << 2);
            if (op & 0x800) r[rd] = ldr_rot(a); else wr32(a & ~3u, r[rd]);
        }
        return;
    }
    case 5: {
        if (!(op & 0x1000)) {
            int rd = (op >> 8) & 7; uint32_t imm = (op & 0xFF) << 2;
            r[rd] = (op & 0x800) ? r[13] + imm : (r[15] & ~2u) + imm;
            return;
        }
        if ((op & 0xFF00) == 0xB000) { uint32_t imm = (op & 0x7F) << 2; r[13] = (op & 0x80) ? r[13] - imm : r[13] + imm; return; }
        if ((op & 0xF600) == 0xB400) {
            bool load = (op >> 11) & 1, extra = (op >> 8) & 1;
            uint8_t list = op & 0xFF;
            int n = __builtin_popcount(list) + (extra ? 1 : 0);
            if (!load) {
                uint32_t addr = r[13] - 4 * n; r[13] = addr;
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { wr32(addr & ~3u, r[i]); addr += 4; }
                if (extra) wr32(addr & ~3u, r[14]);
                if (n == 0 && !v5) { r[13] -= 0x40; wr32(r[13], r[15] + 2); }
            } else {
                uint32_t addr = r[13];
                if (n == 0) { if (!v5) { uint32_t v = rd32(addr); r[13] += 0x40; branch_to(v); } return; }
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { r[i] = rd32(addr & ~3u); addr += 4; }
                uint32_t pcv = 0;
                if (extra) { pcv = rd32(addr & ~3u); addr += 4; }
                r[13] = addr;
                if (extra) load_pc(pcv);
            }
            return;
        }
        if ((op & 0xFF00) == 0xBE00) return; // BKPT
        return;
    }
    case 6: {
        if (!(op & 0x1000)) { // LDMIA/STMIA
            bool load = (op >> 11) & 1; int rb = (op >> 8) & 7; uint8_t list = op & 0xFF;
            uint32_t addr = r[rb];
            if (!list) {
                if (!v5) { if (load) { uint32_t v = rd32(addr & ~3u); r[rb] = addr + 0x40; branch_to(v); } else { wr32(addr & ~3u, r[15] + 2); r[rb] = addr + 0x40; } }
                return;
            }
            int n = __builtin_popcount(list); uint32_t newbase = addr + 4 * n;
            int lowest = __builtin_ctz(list);
            for (int i = 0; i < 8; i++) {
                if (!(list & (1 << i))) continue;
                if (load) r[i] = rd32(addr & ~3u);
                else wr32(addr & ~3u, (i == rb && i != lowest && !v5) ? newbase : r[i]);
                addr += 4;
            }
            if (load) { if (!(list & (1 << rb)) || (v5 && (list >> rb) != 1)) { if (!(list & (1 << rb))) r[rb] = newbase; } }
            else r[rb] = newbase;
            return;
        }
        int c = (op >> 8) & 0xF;
        if (c == 0xF) { sys->swi(*this, op & 0xFF); return; }
        if (c == 0xE) return;
        if (cond(c)) branch_to(r[15] + ((int32_t)(int8_t)(op & 0xFF) << 1));
        return;
    }
    default: {
        int h = (op >> 11) & 3;
        if (h == 0) { int32_t off = (int32_t)((uint32_t)(op & 0x7FF) << 21) >> 20; branch_to(r[15] + off); }
        else if (h == 2) { int32_t off = (int32_t)((uint32_t)(op & 0x7FF) << 21) >> 9; r[14] = r[15] + off; }
        else if (h == 3) {
            uint32_t next = r[15] - 2; uint32_t target = r[14] + ((op & 0x7FF) << 1);
            r[14] = next | 1; branch_to(target);
        } else if (v5) { // BLX suffix: to ARM
            uint32_t next = r[15] - 2; uint32_t target = (r[14] + ((op & 0x7FF) << 1)) & ~3u;
            r[14] = next | 1; cpsr &= ~FT; branch_to(target);
        }
        return;
    }
    }
}

// ---------------------------------------------------------------- state

template <class T> static void put(std::vector<uint8_t>& o, const T& v) { const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T)); }
template <class T> static bool get(const uint8_t*& p, const uint8_t* e, T& v) { if (e - p < (long)sizeof(T)) return false; std::memcpy(&v, p, sizeof(T)); p += sizeof(T); return true; }

void Cpu::save(std::vector<uint8_t>& o) const {
    put(o, r); put(o, cpsr); put(o, spsr_); put(o, bank13); put(o, bank14); put(o, fiq8); put(o, usr8);
    put(o, halted); put(o, intrwait); put(o, time); put(o, exc_base);
}
bool Cpu::load(const uint8_t*& p, const uint8_t* e) {
    return get(p, e, r) && get(p, e, cpsr) && get(p, e, spsr_) && get(p, e, bank13) && get(p, e, bank14) && get(p, e, fiq8) &&
           get(p, e, usr8) && get(p, e, halted) && get(p, e, intrwait) && get(p, e, time) && get(p, e, exc_base);
}

} // namespace nds
