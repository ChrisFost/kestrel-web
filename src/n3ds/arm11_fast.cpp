// Decoded-block cache for the ARM11 interpreter: each guest code address is decoded once into a short run
// of (handler, opcode) pairs; hot instruction classes get specialised handlers so the run loop skips the
// decode tree, the fetch and the page lookup. Behaviour is identical to Arm11::run_slow (the plain
// interpreter), which still runs anything the cache can't hold (code outside mapped RAM).
#include "arm11.h"

namespace n3ds {

enum : uint32_t { FN = 0x80000000u, FZ = 0x40000000u, FC = 0x20000000u, FV = 0x10000000u, FT = 0x20 };

// cond_ok[c] bit f = condition c holds for NZCV value f
static const uint16_t* cond_table() {
    static uint16_t t[16];
    static bool init = false;
    if (!init) {
        for (int c = 0; c < 16; c++) {
            uint16_t m = 0;
            for (int f = 0; f < 16; f++) {
                bool n = f & 8, z = f & 4, cy = f & 2, v = f & 1, ok;
                switch (c) {
                case 0x0: ok = z; break; case 0x1: ok = !z; break; case 0x2: ok = cy; break; case 0x3: ok = !cy; break;
                case 0x4: ok = n; break; case 0x5: ok = !n; break; case 0x6: ok = v; break; case 0x7: ok = !v; break;
                case 0x8: ok = cy && !z; break; case 0x9: ok = !cy || z; break; case 0xA: ok = n == v; break; case 0xB: ok = n != v; break;
                case 0xC: ok = !z && n == v; break; case 0xD: ok = z || n != v; break; default: ok = true; break;
                }
                if (ok) m |= 1 << f;
            }
            t[c] = m;
        }
        init = true;
    }
    return t;
}

Arm11::~Arm11() { delete[] blocks; }

// ---------------------------------------------------------------- handlers

void Arm11::h_arm(Arm11& c, uint32_t op, uint32_t pc) { c.arm_exec(op, pc); }
void Arm11::h_uncond(Arm11& c, uint32_t op, uint32_t pc) { c.arm_uncond(op, pc); }
void Arm11::h_block(Arm11& c, uint32_t op, uint32_t pc) { c.arm_block(op, pc); }
void Arm11::h_thumb(Arm11& c, uint32_t op, uint32_t pc) { c.thumb_exec((uint16_t)op, pc); }

void Arm11::h_branch(Arm11& c, uint32_t op, uint32_t pc) {
    int32_t off = (int32_t)(op << 8) >> 6;
    if (op & (1 << 24)) c.r[14] = pc - 4;
    c.jump(pc + off);
}

// data processing, K = opcode(4 bits) << 1 | S. rd, rn, rm are never r15 here (the decoder checks).
template <uint32_t K>
static inline void dp_core(Arm11& c, uint32_t* r, uint32_t& cpsr, uint32_t op, uint32_t a, uint32_t b, bool shc) {
    constexpr uint32_t opc = K >> 1; constexpr bool S = K & 1;
    int rd = (op >> 12) & 0xF;
    uint32_t res;
    auto nz = [&](uint32_t v) { cpsr = (cpsr & 0x3FFFFFFF) | (v & 0x80000000) | (v == 0 ? FZ : 0); };
    auto logic = [&](uint32_t v) { if (S) { nz(v); cpsr = shc ? (cpsr | FC) : (cpsr & ~FC); } };
    auto addf = [&](uint32_t x, uint32_t y, uint32_t ci) {
        uint64_t rr = (uint64_t)x + y + ci; uint32_t v = (uint32_t)rr;
        if (S) cpsr = (cpsr & 0x0FFFFFFF) | (v & 0x80000000) | (v == 0 ? FZ : 0) | ((rr >> 32) ? FC : 0) | ((~(x ^ y) & (x ^ v) & 0x80000000) ? FV : 0);
        return v;
    };
    auto subf = [&](uint32_t x, uint32_t y, uint32_t ci) {
        uint32_t v = x - y - (1 - ci);
        if (S) cpsr = (cpsr & 0x0FFFFFFF) | (v & 0x80000000) | (v == 0 ? FZ : 0) | (((uint64_t)x >= (uint64_t)y + (1 - ci)) ? FC : 0) | (((x ^ y) & (x ^ v) & 0x80000000) ? FV : 0);
        return v;
    };
    uint32_t cf = (cpsr >> 29) & 1;
    (void)c;
    switch (opc) {
    case 0x0: res = a & b; logic(res); break;
    case 0x1: res = a ^ b; logic(res); break;
    case 0x2: res = subf(a, b, 1); break;
    case 0x3: res = subf(b, a, 1); break;
    case 0x4: res = addf(a, b, 0); break;
    case 0x5: res = addf(a, b, cf); break;
    case 0x6: res = subf(a, b, cf); break;
    case 0x7: res = subf(b, a, cf); break;
    case 0x8: { uint32_t v = a & b; nz(v); cpsr = shc ? (cpsr | FC) : (cpsr & ~FC); return; }
    case 0x9: { uint32_t v = a ^ b; nz(v); cpsr = shc ? (cpsr | FC) : (cpsr & ~FC); return; }
    case 0xA: { uint32_t v = a - b; cpsr = (cpsr & 0x0FFFFFFF) | (v & 0x80000000) | (v == 0 ? FZ : 0) | (a >= b ? FC : 0) | (((a ^ b) & (a ^ v) & 0x80000000) ? FV : 0); return; }
    case 0xB: { uint64_t rr = (uint64_t)a + b; uint32_t v = (uint32_t)rr; cpsr = (cpsr & 0x0FFFFFFF) | (v & 0x80000000) | (v == 0 ? FZ : 0) | ((rr >> 32) ? FC : 0) | ((~(a ^ b) & (a ^ v) & 0x80000000) ? FV : 0); return; }
    case 0xC: res = a | b; logic(res); break;
    case 0xD: res = b; logic(res); break;
    case 0xE: res = a & ~b; logic(res); break;
    default: res = ~b; logic(res); break;
    }
    r[rd] = res;
}

template <uint32_t K>
void Arm11::h_dp_imm(Arm11& c, uint32_t op, uint32_t) {
    uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2;
    uint32_t b = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
    bool shc = rot ? (b >> 31) : ((c.cpsr >> 29) & 1);
    dp_core<K>(c, c.r, c.cpsr, op, c.r[(op >> 16) & 0xF], b, shc);
}

template <uint32_t K>
void Arm11::h_dp_reg(Arm11& c, uint32_t op, uint32_t) {
    // register operand shifted by an immediate
    uint32_t v = c.r[op & 0xF]; int type = (op >> 5) & 3, amt = (op >> 7) & 0x1F;
    uint32_t b; bool shc;
    if (type == 0 && amt == 0) { b = v; shc = (c.cpsr >> 29) & 1; }
    else if ((K & 1) || type == 3) b = c.shift(v, type, amt, shc, true);
    else if (type == 0) { b = v << amt; shc = false; }
    else if (type == 1) { b = amt ? v >> amt : 0; shc = false; }
    else { b = (uint32_t)((int32_t)v >> (amt ? amt : 31)); shc = false; }
    dp_core<K>(c, c.r, c.cpsr, op, c.r[(op >> 16) & 0xF], b, shc);
}

// single load/store with an immediate offset, K = bits 24..20 (P U B W L). rd is never r15.
template <uint32_t K>
void Arm11::h_ls_imm(Arm11& c, uint32_t op, uint32_t pc) {
    constexpr bool pre = K & 16, up = K & 8, byte = K & 4, wb = K & 2, load = K & 1;
    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
    uint32_t off = op & 0xFFF;
    uint32_t base = rn == 15 ? pc : c.r[rn];
    uint32_t ea = up ? base + off : base - off;
    uint32_t addr = pre ? ea : base;
    if (load) {
        uint32_t v;
        uint8_t* p = c.pages[addr >> kPageBits];
        if (byte) v = p ? p[addr & kPageMask] : c.rd8(addr);
        else if (p && !(addr & 3)) std::memcpy(&v, p + (addr & kPageMask), 4);
        else v = c.rd32(addr);
        if (!pre || wb) c.r[rn] = ea;
        c.r[rd] = v;
    } else {
        uint32_t v = c.r[rd];
        uint8_t* p = c.pages[addr >> kPageBits];
        if (byte) { if (p) p[addr & kPageMask] = (uint8_t)v; else c.wr8(addr, (uint8_t)v); }
        else if (p && !(addr & 3)) std::memcpy(p + (addr & kPageMask), &v, 4);
        else c.wr32(addr, v);
        if (!pre || wb) c.r[rn] = ea;
    }
}

Arm11::Handler Arm11::decode_arm(uint32_t op) {
    static const Handler dp_imm[32] = {
#define H(k) &Arm11::h_dp_imm<k>
        H(0),H(1),H(2),H(3),H(4),H(5),H(6),H(7),H(8),H(9),H(10),H(11),H(12),H(13),H(14),H(15),
        H(16),H(17),H(18),H(19),H(20),H(21),H(22),H(23),H(24),H(25),H(26),H(27),H(28),H(29),H(30),H(31)
#undef H
    };
    static const Handler dp_reg[32] = {
#define H(k) &Arm11::h_dp_reg<k>
        H(0),H(1),H(2),H(3),H(4),H(5),H(6),H(7),H(8),H(9),H(10),H(11),H(12),H(13),H(14),H(15),
        H(16),H(17),H(18),H(19),H(20),H(21),H(22),H(23),H(24),H(25),H(26),H(27),H(28),H(29),H(30),H(31)
#undef H
    };
    static const Handler ls_imm[32] = {
#define H(k) &Arm11::h_ls_imm<k>
        H(0),H(1),H(2),H(3),H(4),H(5),H(6),H(7),H(8),H(9),H(10),H(11),H(12),H(13),H(14),H(15),
        H(16),H(17),H(18),H(19),H(20),H(21),H(22),H(23),H(24),H(25),H(26),H(27),H(28),H(29),H(30),H(31)
#undef H
    };
    if ((op >> 28) == 0xF) return &h_uncond;
    int rd = (op >> 12) & 0xF, rn = (op >> 16) & 0xF, rm = op & 0xF;
    uint32_t opc = (op >> 21) & 0xF; bool s = (op >> 20) & 1;
    bool test = opc >= 8 && opc <= 0xB;
    switch ((op >> 25) & 7) {
    case 0:
        if ((op & 0x90) == 0x90 || (op & 0x10)) break;               // multiplies / extra loads / register-shifted
        if ((op & 0x01900000) == 0x01000000) break;                  // misc (MRS, BX, CLZ, ...)
        if ((rd == 15 && !test) || rn == 15 || rm == 15) break;
        return dp_reg[opc << 1 | s];
    case 1:
        if ((op & 0x01900000) == 0x01000000) break;                  // MSR imm, MOVW/MOVT, hints
        if ((rd == 15 && !test) || rn == 15) break;
        return dp_imm[opc << 1 | s];
    case 2: {
        uint32_t k = (op >> 20) & 0x1F;
        if (rd == 15) break;
        if (rn == 15 && ((k & 2) || !(k & 16))) break;               // writeback to PC
        if (rn == rd && ((k & 2) || !(k & 16)) && (k & 1)) break;    // load with writeback into the same register
        return ls_imm[k];
    }
    case 4: return &h_block;
    case 5: return &h_branch;
    default: break;
    }
    return &h_arm;
}

bool Arm11::build_block(Block& b, uint32_t key) {
    bool th = key & 1;
    uint32_t pc = key & ~1u;
    uint8_t* page = pages[pc >> kPageBits];
    if (!page) return false;
    uint32_t n = 0;
    uint32_t end = (pc | kPageMask) + 1;
    while (n < (uint32_t)kBlockOps && pc < end) {
        if (th) {
            if (pc + 2 > end) break;
            uint16_t op; std::memcpy(&op, page + (pc & kPageMask), 2);
            b.ops[n++] = {&h_thumb, op};
            pc += 2;
            // stop after unconditional control flow so blocks stay short and accurate
            if ((op & 0xF800) == 0xE000 || (op & 0xFF00) == 0x4700 || (op & 0xFF00) == 0xBD00 || (op & 0xFF00) == 0xDF00) break;
        } else {
            if (pc + 4 > end) break;
            uint32_t op; std::memcpy(&op, page + (pc & kPageMask), 4);
            Handler h = decode_arm(op);
            b.ops[n++] = {h, op};
            pc += 4;
            if ((op >> 28) == 0xE && (h == &h_branch || (op & 0x0F000000) == 0x0F000000 || (op & 0x0FFFFFF0) == 0x012FFF10)) break;
        }
    }
    b.key = key; b.gen = code_gen; b.n = n;
    return n > 0;
}

int64_t Arm11::run(int64_t budget) {
    if (!use_blocks) return run_slow(budget);
    if (!blocks) blocks = new Block[1u << kBlockBits];
    const uint16_t* ct = cond_table();
    stop = false;
    int64_t n = 0;
    while (n < budget && !stop) {
        uint32_t pc = r[15];
        bool th = cpsr & FT;
        uint32_t key = pc | (th ? 1 : 0);
        Block& b = blocks[(pc >> 1) & ((1u << kBlockBits) - 1)];
        if (b.key != key || b.gen != code_gen) {
            if (!build_block(b, key)) { int64_t k = run_slow(1); n += k; ticks -= k; continue; }
        }
        const DecOp* o = b.ops;
        const DecOp* e = b.ops + b.n;
        if (th) {
            for (; o != e; o++) {
                n++;
                branched = false;
                r[15] = pc + 4;
                o->fn(*this, o->op, pc + 4);
                if (branched) { tr_from[tr_i & 63] = pc; tr_to[tr_i & 63] = r[15]; tr_i++; break; }
                r[15] = pc += 2;
                if (stop || n >= budget) break;
            }
        } else {
            for (; o != e; o++) {
                n++;
                uint32_t op = o->op, c = op >> 28;
                branched = false;
                r[15] = pc + 8;
                if (c >= 0xE || ((ct[c] >> (cpsr >> 28)) & 1)) o->fn(*this, op, pc + 8);
                if (branched) { tr_from[tr_i & 63] = pc; tr_to[tr_i & 63] = r[15]; tr_i++; break; }
                r[15] = pc += 4;
                if (stop || n >= budget) break;
            }
        }
    }
    ticks += n;
    return n;
}

} // namespace n3ds
