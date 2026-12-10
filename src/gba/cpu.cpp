// ARM7TDMI interpreter (ARMv4T: ARM + Thumb), written from GBATEK's ARM CPU reference.
#include "gba.h"

namespace gba {

enum { MODE_USR = 0x10, MODE_FIQ = 0x11, MODE_IRQ = 0x12, MODE_SVC = 0x13, MODE_ABT = 0x17, MODE_UND = 0x1B, MODE_SYS = 0x1F };
enum : uint32_t { FN = 0x80000000u, FZ = 0x40000000u, FC = 0x20000000u, FV = 0x10000000u, FI = 0x80, FT = 0x20 };

int GBA::mode_slot(uint32_t m) const {
    switch (m & 0x1F) {
    case MODE_FIQ: return 1;
    case MODE_IRQ: return 2;
    case MODE_SVC: return 3;
    case MODE_ABT: return 4;
    case MODE_UND: return 5;
    default: return 0; // usr/sys
    }
}

uint32_t& GBA::spsr() {
    static uint32_t dummy;
    int s = mode_slot(cpsr_);
    if (!s) { dummy = cpsr_; return dummy; }
    return spsr_[s];
}

void GBA::switch_mode(uint32_t nm) {
    uint32_t om = cpsr_ & 0x1F;
    nm &= 0x1F;
    if (om == nm) return;
    int os = mode_slot(om), ns = mode_slot(nm);
    if (os != ns) {
        bank_r13_[os] = r_[13]; bank_r14_[os] = r_[14];
        r_[13] = bank_r13_[ns]; r_[14] = bank_r14_[ns];
        if (os == 1) { for (int i = 0; i < 5; i++) { fiq_r8_12_[i] = r_[8 + i]; r_[8 + i] = usr_r8_12_[i]; } }
        if (ns == 1) { for (int i = 0; i < 5; i++) { usr_r8_12_[i] = r_[8 + i]; r_[8 + i] = fiq_r8_12_[i]; } }
    }
    cpsr_ = (cpsr_ & ~0x1Fu) | nm;
}

bool GBA::cond(uint32_t c) const {
    bool n = cpsr_ & FN, z = cpsr_ & FZ, cy = cpsr_ & FC, v = cpsr_ & FV;
    switch (c) {
    case 0x0: return z;
    case 0x1: return !z;
    case 0x2: return cy;
    case 0x3: return !cy;
    case 0x4: return n;
    case 0x5: return !n;
    case 0x6: return v;
    case 0x7: return !v;
    case 0x8: return cy && !z;
    case 0x9: return !cy || z;
    case 0xA: return n == v;
    case 0xB: return n != v;
    case 0xC: return !z && n == v;
    case 0xD: return z || n != v;
    case 0xE: return true;
    default: return false;
    }
}

uint32_t GBA::shift(uint32_t v, int type, int amt, bool& carry, bool imm) {
    carry = flag_c();
    switch (type) {
    case 0: // LSL
        if (amt == 0) return v;
        if (amt < 32) { carry = (v >> (32 - amt)) & 1; return v << amt; }
        carry = amt == 32 ? (v & 1) : 0;
        return 0;
    case 1: // LSR
        if (amt == 0) { if (!imm) return v; amt = 32; }
        if (amt < 32) { carry = (v >> (amt - 1)) & 1; return v >> amt; }
        carry = amt == 32 ? (v >> 31) : 0;
        return 0;
    case 2: // ASR
        if (amt == 0) { if (!imm) return v; amt = 32; }
        if (amt < 32) { carry = (v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt); }
        carry = v >> 31;
        return (v >> 31) ? 0xFFFFFFFF : 0;
    default: // ROR / RRX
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

uint32_t GBA::add(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint64_t r = (uint64_t)a + b + c;
    uint32_t res = (uint32_t)r;
    if (s) { set_nz(res); set_c(r >> 32); set_v(~(a ^ b) & (a ^ res) & 0x80000000); }
    return res;
}

uint32_t GBA::sub(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint64_t r = (uint64_t)a - b - (1 - c);
    uint32_t res = (uint32_t)r;
    if (s) { set_nz(res); set_c(((uint64_t)a) >= ((uint64_t)b + (1 - c))); set_v((a ^ b) & (a ^ res) & 0x80000000); }
    return res;
}

void GBA::branch_to(uint32_t addr) {
    if (thumb()) r_[15] = addr & ~1u;
    else r_[15] = addr & ~3u;
    flushed_ = true;
    cycles_ += access_cycles(r_[15], thumb() ? 2 : 4, false) + access_cycles(r_[15], thumb() ? 2 : 4, true);
}

void GBA::exception(uint32_t vector, uint32_t mode, uint32_t ret) {
    uint32_t old = cpsr_;
    switch_mode(mode);
    spsr() = old;
    r_[14] = ret;
    cpsr_ &= ~FT;
    cpsr_ |= FI;
    if (mode == MODE_FIQ) cpsr_ |= 0x40;
    branch_to(vector);
}

int GBA::mul_cycles(uint32_t rs, bool sign) const {
    if (sign) {
        if ((rs & 0xFFFFFF00) == 0 || (rs & 0xFFFFFF00) == 0xFFFFFF00) return 1;
        if ((rs & 0xFFFF0000) == 0 || (rs & 0xFFFF0000) == 0xFFFF0000) return 2;
        if ((rs & 0xFF000000) == 0 || (rs & 0xFF000000) == 0xFF000000) return 3;
        return 4;
    }
    if ((rs & 0xFFFFFF00) == 0) return 1;
    if ((rs & 0xFFFF0000) == 0) return 2;
    if ((rs & 0xFF000000) == 0) return 3;
    return 4;
}

void GBA::check_irq() {
    if (ime_ & 1 && (ie_ & if_ & 0x3FFF) && !(cpsr_ & FI)) {
        // r15 holds instr+8 (ARM) / instr+4 (Thumb) of the NEXT instruction to execute; LR = next + 4
        uint32_t next = r_[15] - (thumb() ? 4 : 8);
        if (dbg_irqlog) fprintf(stderr, "  [%d] IRQ ie&if=%04X line=%d cyc=%d pc=%08X\n", link_id_, ie_ & if_, line_, line_cycle_, next);
        exception(0x18, MODE_IRQ, next + 4);
        // jump into our pipeline convention
        r_[15] += 8;
        flushed_ = false;
    }
}

void GBA::cpu_step() {
    cycles_ = 0;
    if (halted_) {
        if (ie_ & if_ & 0x3FFF) halted_ = false;
        else { cycles_ = 4; return; }
    }
    check_irq();
    flushed_ = false;
    if (thumb()) {
        uint32_t pc = r_[15] - 4;
        uint16_t op = cread16(pc, true);
        if (pc < 0x4000) last_bios_op_ = bios_[(pc + 4) & 0x3FFE] | bios_[((pc + 4) & 0x3FFE) + 1] << 8;
        open_bus_ = op | (op << 16);
        thumb_exec(op);
        // after a branch the pipeline refills in the NEW state: BX to ARM code needs PC = target + 8
        if (flushed_) r_[15] += thumb() ? 4 : 8;
        else r_[15] += 2;
    } else {
        uint32_t pc = r_[15] - 8;
        uint32_t op = cread32(pc, true);
        if (pc < 0x4000) { uint32_t q = (pc + 8) & 0x3FFC; last_bios_op_ = bios_[q] | bios_[q + 1] << 8 | bios_[q + 2] << 16 | (uint32_t)bios_[q + 3] << 24; }
        open_bus_ = op;
        if (cond(op >> 28)) arm_exec(op);
        if (flushed_) r_[15] += thumb() ? 4 : 8;
        else r_[15] += 4;
    }
    if (cycles_ <= 0) cycles_ = 1;
}

// ---------------------------------------------------------------- ARM

void GBA::arm_data_proc(uint32_t op) {
    int opc = (op >> 21) & 0xF;
    bool s = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
    uint32_t op2; bool carry = flag_c();
    uint32_t a = r_[rn];
    if (op & (1 << 25)) {
        uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2;
        op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        if (rot) carry = op2 >> 31;
    } else {
        int rm = op & 0xF, type = (op >> 5) & 3;
        uint32_t v = r_[rm];
        if (op & 0x10) { // shift by register: PC reads +12
            int rs = (op >> 8) & 0xF;
            int amt = r_[rs] & 0xFF;
            if (rm == 15) v += 4;
            if (rn == 15) a += 4;
            cycles_ += 1;
            op2 = shift(v, type, amt, carry, false);
        } else {
            op2 = shift(v, type, (op >> 7) & 0x1F, carry, true);
        }
    }
    bool logical = false;
    uint32_t res = 0;
    bool cf = flag_c();
    switch (opc) {
    case 0x0: res = a & op2; logical = true; break;                 // AND
    case 0x1: res = a ^ op2; logical = true; break;                 // EOR
    case 0x2: res = sub(a, op2, 1, s && rd != 15); break;           // SUB
    case 0x3: res = sub(op2, a, 1, s && rd != 15); break;           // RSB
    case 0x4: res = add(a, op2, 0, s && rd != 15); break;           // ADD
    case 0x5: res = add(a, op2, cf, s && rd != 15); break;          // ADC
    case 0x6: res = sub(a, op2, cf, s && rd != 15); break;          // SBC
    case 0x7: res = sub(op2, a, cf, s && rd != 15); break;          // RSC
    case 0x8: res = a & op2; logical = true; break;                 // TST
    case 0x9: res = a ^ op2; logical = true; break;                 // TEQ
    case 0xA: res = sub(a, op2, 1, true); break;                    // CMP
    case 0xB: res = add(a, op2, 0, true); break;                    // CMN
    case 0xC: res = a | op2; logical = true; break;                 // ORR
    case 0xD: res = op2; logical = true; break;                     // MOV
    case 0xE: res = a & ~op2; logical = true; break;                // BIC
    default: res = ~op2; logical = true; break;                     // MVN
    }
    bool test = opc >= 0x8 && opc <= 0xB;
    if (logical && s && !(rd == 15 && !test)) { set_nz(res); set_c(carry); }
    if (test) {
        if (rd == 15 && s && mode_slot(cpsr_)) { // TSTP/CMPP: CPSR = SPSR, no pipeline flush
            uint32_t sp = spsr();
            switch_mode(sp & 0x1F);
            cpsr_ = sp;
        }
        return;
    }
    if (rd == 15) {
        if (s) {
            uint32_t sp = spsr();
            switch_mode(sp & 0x1F);
            cpsr_ = sp;
        }
        branch_to(res);
    } else {
        r_[rd] = res;
    }
}

void GBA::arm_block(uint32_t op) {
    bool pre = (op >> 24) & 1, up = (op >> 23) & 1, sbit = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF;
    uint16_t list = op & 0xFFFF;
    int n = __builtin_popcount(list);
    uint32_t base = r_[rn];
    bool empty = list == 0;
    if (empty) { list = 0x8000; n = 16; }
    uint32_t start;
    if (up) start = pre ? base + 4 : base;
    else start = pre ? base - 4 * n : base - 4 * n + 4;
    uint32_t newbase = up ? base + 4 * n : base - 4 * n;
    bool user_bank = sbit && !(load && (list & 0x8000));
    uint32_t oldmode = cpsr_ & 0x1F;
    if (user_bank) switch_mode(MODE_USR);
    uint32_t addr = start;
    bool first = true;
    if (load) {
        if (wb) r_[rn] = newbase;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            uint32_t v = cread32(addr & ~3u, !first);
            first = false;
            if (i == 15) {
                if (sbit) { uint32_t sp = spsr(); switch_mode(sp & 0x1F); cpsr_ = sp; }
                branch_to(v);
            } else r_[i] = v;
            addr += 4;
        }
        cycles_ += 1;
    } else {
        int lowest = __builtin_ctz(list);
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            uint32_t v = r_[i];
            if (i == 15) v += 4;
            if (i == rn && wb) v = (i == lowest) ? base : newbase;
            cwrite32(addr & ~3u, v, !first);
            first = false;
            addr += 4;
        }
        if (wb) r_[rn] = newbase;
    }
    if (user_bank) switch_mode(oldmode);
    if (empty && wb) r_[rn] = up ? base + 0x40 : base - 0x40;
}

void GBA::arm_exec(uint32_t op) {
    // Branch and exchange
    if ((op & 0x0FFFFFF0) == 0x012FFF10) {
        uint32_t t = r_[op & 0xF];
        if (t & 1) cpsr_ |= FT; else cpsr_ &= ~FT;
        branch_to(t);
        return;
    }
    // Multiply / multiply-long
    if ((op & 0x0FC000F0) == 0x00000090) {
        int rd = (op >> 16) & 0xF, rn = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
        uint32_t res = r_[rm] * r_[rs];
        cycles_ += mul_cycles(r_[rs], true);
        if (op & (1 << 21)) { res += r_[rn]; cycles_ += 1; }
        r_[rd] = res;
        if (op & (1 << 20)) set_nz(res);
        return;
    }
    if ((op & 0x0F8000F0) == 0x00800090) {
        int hi = (op >> 16) & 0xF, lo = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
        bool sign = (op >> 22) & 1;
        uint64_t res;
        if (sign) res = (uint64_t)((int64_t)(int32_t)r_[rm] * (int64_t)(int32_t)r_[rs]);
        else res = (uint64_t)r_[rm] * (uint64_t)r_[rs];
        cycles_ += mul_cycles(r_[rs], sign) + 1;
        if (op & (1 << 21)) { res += ((uint64_t)r_[hi] << 32) | r_[lo]; cycles_ += 1; }
        r_[lo] = (uint32_t)res; r_[hi] = (uint32_t)(res >> 32);
        if (op & (1 << 20)) { cpsr_ = (cpsr_ & 0x3FFFFFFF) | ((res >> 63) ? FN : 0) | (res == 0 ? FZ : 0); }
        return;
    }
    // Single data swap
    if ((op & 0x0FB00FF0) == 0x01000090) {
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, rm = op & 0xF;
        uint32_t a = r_[rn];
        if (op & (1 << 22)) { uint8_t t = cread8(a); cwrite8(a, (uint8_t)r_[rm]); r_[rd] = t; }
        else { cycles_ += access_cycles(a, 4, false); uint32_t t = ldr_rot(a); cwrite32(a & ~3u, r_[rm]); r_[rd] = t; }
        cycles_ += 1;
        return;
    }
    // Halfword / signed transfers
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {
        bool pre = (op >> 24) & 1, up = (op >> 23) & 1, imm = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, sh = (op >> 5) & 3;
        uint32_t off = imm ? (((op >> 4) & 0xF0) | (op & 0xF)) : r_[op & 0xF];
        uint32_t base = r_[rn];
        uint32_t addr = pre ? (up ? base + off : base - off) : base;
        uint32_t post = up ? base + off : base - off;
        if (load) {
            uint32_t v;
            if (sh == 1) { // LDRH
                v = cread16(addr & ~1u);
                if (addr & 1) v = (v >> 8) | (v << 24);
            } else if (sh == 2) { // LDRSB
                v = (uint32_t)(int32_t)(int8_t)cread8(addr);
            } else { // LDRSH
                if (addr & 1) v = (uint32_t)(int32_t)(int8_t)cread8(addr);
                else v = (uint32_t)(int32_t)(int16_t)cread16(addr);
            }
            cycles_ += 1;
            if (!pre) r_[rn] = post;
            else if (wb) r_[rn] = addr;
            if (rd == 15) branch_to(v); else r_[rd] = v;
        } else {
            uint32_t v = r_[rd]; if (rd == 15) v += 4;
            if (sh == 1) cwrite16(addr, (uint16_t)v);
            if (!pre) r_[rn] = post;
            else if (wb) r_[rn] = addr;
        }
        return;
    }
    // MRS
    if ((op & 0x0FBF0FFF) == 0x010F0000) {
        r_[(op >> 12) & 0xF] = (op & (1 << 22)) ? spsr() : cpsr_;
        return;
    }
    // MSR
    if ((op & 0x0DB0F000) == 0x0120F000) {
        uint32_t v;
        if (op & (1 << 25)) { uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2; v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm; }
        else v = r_[op & 0xF];
        uint32_t mask = 0;
        if (op & (1 << 16)) mask |= 0x000000FF;
        if (op & (1 << 17)) mask |= 0x0000FF00;
        if (op & (1 << 18)) mask |= 0x00FF0000;
        if (op & (1 << 19)) mask |= 0xFF000000;
        if (op & (1 << 22)) {
            if (mode_slot(cpsr_)) { uint32_t& sp = spsr(); sp = (sp & ~mask) | (v & mask); }
        } else {
            if ((cpsr_ & 0x1F) == MODE_USR) mask &= 0xFF000000;
            uint32_t nv = (cpsr_ & ~mask) | (v & mask);
            if (mask & 0xFF) switch_mode(nv & 0x1F);
            cpsr_ = (nv & ~0x1Fu) | (cpsr_ & 0x1F);
            cpsr_ = (cpsr_ & ~FT) | (nv & FT & 0); // T bit can't be changed by MSR
        }
        return;
    }
    switch ((op >> 25) & 7) {
    case 0: case 1:
        arm_data_proc(op);
        return;
    case 2: case 3: { // LDR/STR
        if ((op & (1 << 25)) && (op & 0x10)) { exception(0x04, MODE_UND, r_[15] - 4); return; }
        bool pre = (op >> 24) & 1, up = (op >> 23) & 1, byte = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
        uint32_t off;
        if (op & (1 << 25)) { bool c; off = shift(r_[op & 0xF], (op >> 5) & 3, (op >> 7) & 0x1F, c, true); }
        else off = op & 0xFFF;
        uint32_t base = r_[rn];
        uint32_t addr = pre ? (up ? base + off : base - off) : base;
        uint32_t post = up ? base + off : base - off;
        if (load) {
            uint32_t v;
            if (byte) v = cread8(addr);
            else { cycles_ += access_cycles(addr, 4, false); v = ldr_rot(addr); }
            cycles_ += 1;
            if (!pre) r_[rn] = post;
            else if (wb) r_[rn] = addr;
            if (rd == 15) branch_to(v); else r_[rd] = v;
        } else {
            uint32_t v = r_[rd]; if (rd == 15) v += 4;
            if (byte) cwrite8(addr, (uint8_t)v); else cwrite32(addr, v);
            if (!pre) r_[rn] = post;
            else if (wb) r_[rn] = addr;
        }
        return;
    }
    case 4:
        arm_block(op);
        return;
    case 5: { // B / BL
        int32_t off = (int32_t)(op << 8) >> 6;
        if (op & (1 << 24)) r_[14] = r_[15] - 4;
        branch_to(r_[15] + off);
        return;
    }
    case 7:
        if ((op & 0x0F000000) == 0x0F000000) { swi((op >> 16) & 0xFF); return; }
        // coprocessor ops: undefined on the GBA
        exception(0x04, MODE_UND, r_[15] - 4);
        return;
    default:
        exception(0x04, MODE_UND, r_[15] - 4);
        return;
    }
}

// ---------------------------------------------------------------- Thumb

void GBA::thumb_block_ldm_stm(uint16_t op) {
    bool load = (op >> 11) & 1;
    int rb = (op >> 8) & 7;
    uint8_t list = op & 0xFF;
    uint32_t addr = r_[rb];
    if (!list) { // empty list: R15 transferred, base += 0x40
        if (load) { uint32_t v = cread32(addr & ~3u); r_[rb] = addr + 0x40; branch_to(v); }
        else { cwrite32(addr & ~3u, r_[15] + 2); r_[rb] = addr + 0x40; }
        return;
    }
    int n = __builtin_popcount(list);
    uint32_t newbase = addr + 4 * n;
    bool first = true;
    int lowest = __builtin_ctz(list);
    for (int i = 0; i < 8; i++) {
        if (!(list & (1 << i))) continue;
        if (load) r_[i] = cread32(addr & ~3u, !first);
        else cwrite32(addr & ~3u, (i == rb && i != lowest) ? newbase : r_[i], !first);
        first = false;
        addr += 4;
    }
    if (load) { cycles_ += 1; if (!(list & (1 << rb))) r_[rb] = newbase; }
    else r_[rb] = newbase;
}

void GBA::thumb_exec(uint16_t op) {
    switch (op >> 13) {
    case 0: {
        if ((op >> 11) == 3) { // add/sub
            int rd = op & 7, rs = (op >> 3) & 7; uint32_t v = (op & 0x400) ? ((op >> 6) & 7) : r_[(op >> 6) & 7];
            r_[rd] = (op & 0x200) ? sub(r_[rs], v, 1, true) : add(r_[rs], v, 0, true);
        } else { // shift by immediate
            int rd = op & 7, rs = (op >> 3) & 7, amt = (op >> 6) & 0x1F; bool c;
            r_[rd] = shift(r_[rs], (op >> 11) & 3, amt, c, true);
            set_nz(r_[rd]); set_c(c);
        }
        return;
    }
    case 1: { // mov/cmp/add/sub immediate
        int rd = (op >> 8) & 7; uint32_t imm = op & 0xFF;
        switch ((op >> 11) & 3) {
        case 0: r_[rd] = imm; set_nz(imm); break;
        case 1: sub(r_[rd], imm, 1, true); break;
        case 2: r_[rd] = add(r_[rd], imm, 0, true); break;
        default: r_[rd] = sub(r_[rd], imm, 1, true); break;
        }
        return;
    }
    case 2: {
        if ((op >> 10) == 0x10) { // ALU operations
            int rd = op & 7, rs = (op >> 3) & 7; uint32_t a = r_[rd], b = r_[rs]; bool c;
            switch ((op >> 6) & 0xF) {
            case 0x0: r_[rd] = a & b; set_nz(r_[rd]); break;
            case 0x1: r_[rd] = a ^ b; set_nz(r_[rd]); break;
            case 0x2: r_[rd] = shift(a, 0, b & 0xFF, c, false); set_nz(r_[rd]); set_c(c); cycles_++; break;
            case 0x3: r_[rd] = shift(a, 1, b & 0xFF, c, false); set_nz(r_[rd]); set_c(c); cycles_++; break;
            case 0x4: r_[rd] = shift(a, 2, b & 0xFF, c, false); set_nz(r_[rd]); set_c(c); cycles_++; break;
            case 0x5: r_[rd] = add(a, b, flag_c(), true); break;
            case 0x6: r_[rd] = sub(a, b, flag_c(), true); break;
            case 0x7: r_[rd] = shift(a, 3, b & 0xFF, c, false); set_nz(r_[rd]); set_c(c); cycles_++; break;
            case 0x8: set_nz(a & b); break;
            case 0x9: r_[rd] = sub(0, b, 1, true); break;
            case 0xA: sub(a, b, 1, true); break;
            case 0xB: add(a, b, 0, true); break;
            case 0xC: r_[rd] = a | b; set_nz(r_[rd]); break;
            case 0xD: cycles_ += mul_cycles(a, true); r_[rd] = a * b; set_nz(r_[rd]); break;
            case 0xE: r_[rd] = a & ~b; set_nz(r_[rd]); break;
            default: r_[rd] = ~b; set_nz(r_[rd]); break;
            }
            return;
        }
        if ((op >> 10) == 0x11) { // hi register ops / BX
            int rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 0xF;
            uint32_t v = r_[rs];
            switch ((op >> 8) & 3) {
            case 0: if (rd == 15) branch_to(r_[15] + v); else r_[rd] += v; break;
            case 1: sub(r_[rd], v, 1, true); break;
            case 2: if (rd == 15) branch_to(v); else r_[rd] = v; break;
            default:
                if (v & 1) cpsr_ |= FT; else cpsr_ &= ~FT;
                branch_to(v);
                break;
            }
            return;
        }
        if ((op >> 11) == 0x09) { // LDR PC-relative
            uint32_t a = ((r_[15] & ~2u) + ((op & 0xFF) << 2));
            r_[(op >> 8) & 7] = cread32(a); cycles_++;
            return;
        }
        // load/store with register offset / sign-extended
        int rd = op & 7; uint32_t a = r_[(op >> 3) & 7] + r_[(op >> 6) & 7];
        switch ((op >> 9) & 7) {
        case 0: cwrite32(a, r_[rd]); break;                                   // STR
        case 1: cwrite16(a, (uint16_t)r_[rd]); break;                         // STRH
        case 2: cwrite8(a, (uint8_t)r_[rd]); break;                                 // STRB
        case 3: r_[rd] = (uint32_t)(int32_t)(int8_t)cread8(a); cycles_++; break;    // LDSB
        case 4: cycles_ += access_cycles(a, 4, false); r_[rd] = ldr_rot(a); cycles_++; break; // LDR
        case 5: { uint32_t v = cread16(a & ~1u); if (a & 1) v = (v >> 8) | (v << 24); r_[rd] = v; cycles_++; break; } // LDRH
        case 6: r_[rd] = cread8(a); cycles_++; break;                               // LDRB
        default:                                                                   // LDSH
            r_[rd] = (a & 1) ? (uint32_t)(int32_t)(int8_t)cread8(a) : (uint32_t)(int32_t)(int16_t)cread16(a);
            cycles_++; break;
        }
        return;
    }
    case 3: { // load/store immediate offset
        int rd = op & 7; uint32_t base = r_[(op >> 3) & 7]; uint32_t off = (op >> 6) & 0x1F;
        bool byte = (op >> 12) & 1, load = (op >> 11) & 1;
        if (byte) { uint32_t a = base + off; if (load) { r_[rd] = cread8(a); cycles_++; } else cwrite8(a, (uint8_t)r_[rd]); }
        else { uint32_t a = base + off * 4; if (load) { cycles_ += access_cycles(a, 4, false); r_[rd] = ldr_rot(a); cycles_++; } else cwrite32(a, r_[rd]); }
        return;
    }
    case 4: {
        if (!(op & 0x1000)) { // halfword immediate
            int rd = op & 7; uint32_t a = r_[(op >> 3) & 7] + ((op >> 6) & 0x1F) * 2;
            if (op & 0x800) { uint32_t v = cread16(a & ~1u); if (a & 1) v = (v >> 8) | (v << 24); r_[rd] = v; cycles_++; }
            else cwrite16(a, (uint16_t)r_[rd]);
        } else { // SP-relative
            int rd = (op >> 8) & 7; uint32_t a = r_[13] + ((op & 0xFF) << 2);
            if (op & 0x800) { cycles_ += access_cycles(a, 4, false); r_[rd] = ldr_rot(a); cycles_++; }
            else cwrite32(a, r_[rd]);
        }
        return;
    }
    case 5: {
        if (!(op & 0x1000)) { // load address
            int rd = (op >> 8) & 7; uint32_t imm = (op & 0xFF) << 2;
            r_[rd] = (op & 0x800) ? r_[13] + imm : (r_[15] & ~2u) + imm;
            return;
        }
        if ((op & 0xFF00) == 0xB000) { // add offset to SP
            uint32_t imm = (op & 0x7F) << 2;
            r_[13] = (op & 0x80) ? r_[13] - imm : r_[13] + imm;
            return;
        }
        if ((op & 0xF600) == 0xB400) { // push/pop
            bool load = (op >> 11) & 1, extra = (op >> 8) & 1;
            uint8_t list = op & 0xFF;
            int n = __builtin_popcount(list) + (extra ? 1 : 0);
            if (!load) {
                uint32_t addr = r_[13] - 4 * n; r_[13] = addr;
                bool first = true;
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { cwrite32(addr, r_[i], !first); first = false; addr += 4; }
                if (extra) cwrite32(addr, r_[14], !first);
                if (n == 0) { r_[13] -= 0x40; cwrite32(r_[13], r_[15] + 2); }
            } else {
                uint32_t addr = r_[13];
                if (n == 0) { uint32_t v = cread32(addr); r_[13] += 0x40; branch_to(v); return; }
                bool first = true;
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { r_[i] = cread32(addr, !first); first = false; addr += 4; }
                uint32_t pcv = 0;
                if (extra) { pcv = cread32(addr, !first); addr += 4; }
                r_[13] = addr;
                cycles_++;
                if (extra) branch_to(pcv);
            }
            return;
        }
        return; // undefined
    }
    case 6: {
        if (!(op & 0x1000)) { thumb_block_ldm_stm(op); return; }
        int c = (op >> 8) & 0xF;
        if (c == 0xF) { swi(op & 0xFF); return; }
        if (c == 0xE) return; // undefined
        if (cond(c)) branch_to(r_[15] + ((int32_t)(int8_t)(op & 0xFF) << 1));
        return;
    }
    default: {
        int h = (op >> 11) & 3;
        if (h == 0) { // unconditional branch
            int32_t off = (int32_t)((uint32_t)(op & 0x7FF) << 21) >> 20;
            branch_to(r_[15] + off);
        } else if (h == 2) { // BL prefix
            int32_t off = (int32_t)((uint32_t)(op & 0x7FF) << 21) >> 9;
            r_[14] = r_[15] + off;
        } else if (h == 3) { // BL suffix
            uint32_t next = r_[15] - 2;
            uint32_t target = r_[14] + ((op & 0x7FF) << 1);
            r_[14] = next | 1;
            branch_to(target);
        }
        return;
    }
    }
}

} // namespace gba
