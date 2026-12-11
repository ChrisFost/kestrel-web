// ARM11 user-mode interpreter (ARMv6K ARM/Thumb + VFPv2) for Kestrel's 3DS core.
#include "arm11.h"
#include <cmath>
#include <climits>

namespace n3ds {

enum : uint32_t { FN = 0x80000000u, FZ = 0x40000000u, FC = 0x20000000u, FV = 0x10000000u, FQ = 0x08000000u, FT = 0x20, FE = 0x200 };

// ---------------------------------------------------------------- memory

uint8_t Arm11::rd8(uint32_t a) {
    if (uint8_t* p = pages[a >> kPageBits]) return p[a & kPageMask];
    uint32_t v = 0; if (!host->slow_read(a, v, 1)) host->fault(*this, a, false); return (uint8_t)v;
}
uint16_t Arm11::rd16(uint32_t a) {
    if ((a & kPageMask) <= kPageSize - 2) {
        if (uint8_t* p = pages[a >> kPageBits]) { uint16_t v; std::memcpy(&v, p + (a & kPageMask), 2); return v; }
        uint32_t v = 0; if (!host->slow_read(a, v, 2)) host->fault(*this, a, false); return (uint16_t)v;
    }
    return (uint16_t)(rd8(a) | (rd8(a + 1) << 8));
}
uint32_t Arm11::rd32(uint32_t a) {
    if ((a & kPageMask) <= kPageSize - 4) {
        if (uint8_t* p = pages[a >> kPageBits]) { uint32_t v; std::memcpy(&v, p + (a & kPageMask), 4); return v; }
        uint32_t v = 0; if (!host->slow_read(a, v, 4)) host->fault(*this, a, false); return v;
    }
    return (uint32_t)rd16(a) | ((uint32_t)rd16(a + 2) << 16);
}
void Arm11::wr8(uint32_t a, uint8_t v) {
    if (uint8_t* p = pages[a >> kPageBits]) { p[a & kPageMask] = v; return; }
    if (!host->slow_write(a, v, 1)) host->fault(*this, a, true);
}
void Arm11::wr16(uint32_t a, uint16_t v) {
    if ((a & kPageMask) <= kPageSize - 2) {
        if (uint8_t* p = pages[a >> kPageBits]) { std::memcpy(p + (a & kPageMask), &v, 2); return; }
        if (!host->slow_write(a, v, 2)) host->fault(*this, a, true);
        return;
    }
    wr8(a, (uint8_t)v); wr8(a + 1, (uint8_t)(v >> 8));
}
void Arm11::wr32(uint32_t a, uint32_t v) {
    if ((a & kPageMask) <= kPageSize - 4) {
        if (uint8_t* p = pages[a >> kPageBits]) { std::memcpy(p + (a & kPageMask), &v, 4); return; }
        if (!host->slow_write(a, v, 4)) host->fault(*this, a, true);
        return;
    }
    wr16(a, (uint16_t)v); wr16(a + 2, (uint16_t)(v >> 16));
}

static inline uint32_t bswap32(uint32_t v) { return __builtin_bswap32(v); }
static inline uint16_t bswap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

// ---------------------------------------------------------------- context

void Arm11::load_context(const ThreadContext& c) {
    std::memcpy(r, c.r, sizeof r); cpsr = c.cpsr; fpscr = c.fpscr; fpexc = c.fpexc;
    std::memcpy(vfp.d, c.d, sizeof c.d); tls = c.tls; excl_valid = false;
}
void Arm11::save_context(ThreadContext& c) const {
    std::memcpy(c.r, r, sizeof r); c.cpsr = cpsr; c.fpscr = fpscr; c.fpexc = fpexc;
    std::memcpy(c.d, vfp.d, sizeof c.d); c.tls = tls;
}

// ---------------------------------------------------------------- helpers

bool Arm11::cond(uint32_t c) const {
    uint32_t f = cpsr;
    bool n = f & FN, z = f & FZ, cy = f & FC, v = f & FV;
    switch (c) {
    case 0x0: return z; case 0x1: return !z; case 0x2: return cy; case 0x3: return !cy;
    case 0x4: return n; case 0x5: return !n; case 0x6: return v; case 0x7: return !v;
    case 0x8: return cy && !z; case 0x9: return !cy || z; case 0xA: return n == v; case 0xB: return n != v;
    case 0xC: return !z && n == v; case 0xD: return z || n != v; case 0xE: return true;
    default: return false;
    }
}

uint32_t Arm11::shift(uint32_t v, int type, int amt, bool& carry, bool imm) {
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

uint32_t Arm11::add(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint64_t rr = (uint64_t)a + b + c; uint32_t res = (uint32_t)rr;
    if (s) { set_nz(res); set_c(rr >> 32); set_v(~(a ^ b) & (a ^ res) & 0x80000000); }
    return res;
}

uint32_t Arm11::sub(uint32_t a, uint32_t b, uint32_t c, bool s) {
    uint32_t res = (uint32_t)((uint64_t)a - b - (1 - c));
    if (s) { set_nz(res); set_c(((uint64_t)a) >= ((uint64_t)b + (1 - c))); set_v((a ^ b) & (a ^ res) & 0x80000000); }
    return res;
}

static inline int32_t sat_s(int64_t v, int bits, bool& q) {
    int64_t hi = (1LL << (bits - 1)) - 1, lo = -(1LL << (bits - 1));
    if (v > hi) { q = true; return (int32_t)hi; }
    if (v < lo) { q = true; return (int32_t)lo; }
    return (int32_t)v;
}
static inline uint32_t sat_u(int64_t v, int bits, bool& q) {
    int64_t hi = (bits >= 32) ? 0xFFFFFFFFLL : ((1LL << bits) - 1);
    if (v > hi) { q = true; return (uint32_t)hi; }
    if (v < 0) { q = true; return 0; }
    return (uint32_t)v;
}

// ---------------------------------------------------------------- main loop

int64_t Arm11::run_slow(int64_t budget) {
    stop = false;
    int64_t n = 0;
    while (n < budget && !stop) {
        n++;
        branched = false;
        uint32_t pc = r[15];
        if (cpsr & FT) {
            uint16_t op;
            if (uint8_t* p = pages[pc >> kPageBits]) std::memcpy(&op, p + (pc & kPageMask), 2);
            else op = rd16(pc);
            if (stop) break;
            r[15] = pc + 4;   // reads of PC see pc+4
            thumb_exec(op, pc + 4);
            if (!branched) r[15] = pc + 2;
        } else {
            uint32_t op;
            if (uint8_t* p = pages[pc >> kPageBits]) std::memcpy(&op, p + (pc & kPageMask), 4);
            else op = rd32(pc);
            if (stop) break;
            r[15] = pc + 8;
            uint32_t c = op >> 28;
            if (c == 0xE || cond(c)) arm_exec(op, pc + 8);
            else if (c == 0xF) arm_uncond(op, pc + 8);
            if (!branched) r[15] = pc + 4;
        }
    }
    ticks += n;
    return n;
}

// ---------------------------------------------------------------- ARM

void Arm11::arm_uncond(uint32_t op, uint32_t pc) {
    if ((op & 0x0E000000) == 0x0A000000) { // BLX immediate
        int32_t off = ((int32_t)(op << 8) >> 6) | ((op >> 23) & 2);
        r[14] = pc - 4; cpsr |= FT; jump(pc + off);
        return;
    }
    if ((op & 0xFFFFFFFF) == 0xF57FF01F) { excl_valid = false; return; } // CLREX
    if ((op & 0x0D70F000) == 0x0550F000) return;                         // PLD
    if ((op & 0xFFFFFDFF) == 0xF1010000) { if (op & 0x200) cpsr |= FE; else cpsr &= ~FE; return; } // SETEND
    if ((op & 0x0FF10020) == 0x01000000) return;                          // CPS (privileged; nop in user mode)
    if ((op & 0x0F000000) == 0x0E000000 || (op & 0x0E000000) == 0x0C000000) { arm_coproc(op, pc); return; } // *2 forms
    if ((op & 0xFFF00000) == 0xF5700000) return;                          // barriers (v7 encodings)
    host->undefined(*this, op);
}

void Arm11::arm_data_proc(uint32_t op, uint32_t pc) {
    int opc = (op >> 21) & 0xF; bool s = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
    uint32_t op2; bool carry = flag_c();
    uint32_t a = reg(rn, pc);
    if (op & (1 << 25)) {
        uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2;
        op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        if (rot) carry = op2 >> 31;
    } else {
        int rm = op & 0xF, type = (op >> 5) & 3;
        uint32_t v = reg(rm, pc);
        if (op & 0x10) {
            int amt = r[(op >> 8) & 0xF] & 0xFF;
            if (rm == 15) v += 4;
            if (rn == 15) a += 4;
            op2 = shift(v, type, amt, carry, false);
        } else op2 = shift(v, type, (op >> 7) & 0x1F, carry, true);
    }
    uint32_t res; bool cf = flag_c();
    bool sf = s && rd != 15;
    bool logical = false;
    switch (opc) {
    case 0x0: res = a & op2; logical = true; break;
    case 0x1: res = a ^ op2; logical = true; break;
    case 0x2: res = sub(a, op2, 1, sf); break;
    case 0x3: res = sub(op2, a, 1, sf); break;
    case 0x4: res = add(a, op2, 0, sf); break;
    case 0x5: res = add(a, op2, cf, sf); break;
    case 0x6: res = sub(a, op2, cf, sf); break;
    case 0x7: res = sub(op2, a, cf, sf); break;
    case 0x8: set_nz(a & op2); set_c(carry); return;
    case 0x9: set_nz(a ^ op2); set_c(carry); return;
    case 0xA: sub(a, op2, 1, true); return;
    case 0xB: add(a, op2, 0, true); return;
    case 0xC: res = a | op2; logical = true; break;
    case 0xD: res = op2; logical = true; break;
    case 0xE: res = a & ~op2; logical = true; break;
    default: res = ~op2; logical = true; break;
    }
    if (logical && sf) { set_nz(res); set_c(carry); }
    if (rd == 15) {
        if (s) host->undefined(*this, op); // exception return: not valid in user mode
        else if (opc == 0xD || logical) bx(res); // ARMv6: data-processing to PC does not interwork, but MOV pc,lr with thumb bit is common in v7 code; keep ARM
        else jump(res & ~3u);
    } else r[rd] = res;
}

void Arm11::arm_block(uint32_t op, uint32_t pc) {
    bool pre = (op >> 24) & 1, up = (op >> 23) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF;
    uint16_t list = op & 0xFFFF;
    int n = __builtin_popcount(list);
    uint32_t base = r[rn];
    uint32_t start = up ? (pre ? base + 4 : base) : (pre ? base - 4 * n : base - 4 * n + 4);
    uint32_t newbase = up ? base + 4 * n : base - 4 * n;
    uint32_t addr = start & ~3u;
    if (load) {
        if (wb) r[rn] = newbase;
        uint32_t pcv = 0; bool topc = false;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            uint32_t v = rd32(addr);
            if (i == 15) { pcv = v; topc = true; } else r[i] = v;
            addr += 4;
        }
        if (topc) bx(pcv);
    } else {
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            wr32(addr, i == 15 ? pc + 4 : r[i]);
            addr += 4;
        }
        if (wb) r[rn] = newbase;
    }
}

uint32_t Arm11::extend_op(uint32_t op, uint32_t v) {
    int rot = ((op >> 10) & 3) * 8;
    return rot ? (v >> rot) | (v << (32 - rot)) : v;
}

// ARMv6 parallel add/subtract. op1 = bits 22-20 (001 S, 010 Q, 011 SH, 101 U, 110 UQ, 111 UH), op2 = bits 7-5
uint32_t Arm11::parallel_addsub(uint32_t op, uint32_t a, uint32_t b) {
    int op1 = (op >> 20) & 7, op2 = (op >> 5) & 7;
    bool sgn = !(op1 & 4);
    int kind = op1 & 3; // 1 = modular (sets GE), 2 = saturating, 3 = halving
    uint32_t res = 0, ge = 0;
    auto lane16 = [&](int i, int64_t x, int64_t y, bool isadd) {
        int64_t v = isadd ? x + y : x - y;
        uint32_t o;
        if (kind == 1) {
            o = (uint32_t)v & 0xFFFF;
            bool g = sgn ? v >= 0 : (isadd ? v >= 0x10000 : v >= 0);
            if (g) ge |= 3u << (i * 2);
        } else if (kind == 2) {
            bool q;
            o = sgn ? ((uint32_t)sat_s(v, 16, q) & 0xFFFF) : (sat_u(v, 16, q) & 0xFFFF);
        } else o = (uint32_t)(v >> 1) & 0xFFFF;
        res |= o << (i * 16);
    };
    auto lane8 = [&](int i, int64_t x, int64_t y, bool isadd) {
        int64_t v = isadd ? x + y : x - y;
        uint32_t o;
        if (kind == 1) {
            o = (uint32_t)v & 0xFF;
            bool g = sgn ? v >= 0 : (isadd ? v >= 0x100 : v >= 0);
            if (g) ge |= 1u << i;
        } else if (kind == 2) {
            bool q;
            o = sgn ? ((uint32_t)sat_s(v, 8, q) & 0xFF) : (sat_u(v, 8, q) & 0xFF);
        } else o = (uint32_t)(v >> 1) & 0xFF;
        res |= o << (i * 8);
    };
    auto h = [&](uint32_t v, int i) -> int64_t { uint16_t x = (uint16_t)(v >> (i * 16)); return sgn ? (int64_t)(int16_t)x : (int64_t)x; };
    auto bt = [&](uint32_t v, int i) -> int64_t { uint8_t x = (uint8_t)(v >> (i * 8)); return sgn ? (int64_t)(int8_t)x : (int64_t)x; };
    switch (op2) {
    case 0: lane16(0, h(a, 0), h(b, 0), true); lane16(1, h(a, 1), h(b, 1), true); break;   // ADD16
    case 1: lane16(0, h(a, 0), h(b, 1), false); lane16(1, h(a, 1), h(b, 0), true); break;  // ASX
    case 2: lane16(0, h(a, 0), h(b, 1), true); lane16(1, h(a, 1), h(b, 0), false); break;  // SAX
    case 3: lane16(0, h(a, 0), h(b, 0), false); lane16(1, h(a, 1), h(b, 1), false); break; // SUB16
    case 4: for (int i = 0; i < 4; i++) lane8(i, bt(a, i), bt(b, i), true); break;        // ADD8
    case 7: for (int i = 0; i < 4; i++) lane8(i, bt(a, i), bt(b, i), false); break;       // SUB8
    default: host->undefined(*this, op); return 0;
    }
    if (kind == 1) cpsr = (cpsr & ~0x000F0000u) | (ge << 16);
    return res;
}

void Arm11::arm_media(uint32_t op, uint32_t pc) {
    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
    int op1 = (op >> 20) & 0x1F, op2 = (op >> 5) & 7;
    uint32_t vm = reg(rm, pc);
    if ((op1 & 0x18) == 0x00) { r[rd] = parallel_addsub(op, reg(rn, pc), vm); return; }
    if ((op1 & 0x18) == 0x08) {
        if (op1 == 0x08 && !(op2 & 1)) { // PKHBT / PKHTB
            int sh = (op >> 7) & 0x1F; uint32_t vn = reg(rn, pc);
            if (op & 0x40) { uint32_t t = sh ? (uint32_t)((int32_t)vm >> sh) : (uint32_t)((int32_t)vm >> 31); r[rd] = (vn & 0xFFFF0000) | (t & 0xFFFF); }
            else r[rd] = (vn & 0xFFFF) | ((vm << sh) & 0xFFFF0000);
            return;
        }
        if ((op1 & 0x02) && !(op2 & 1)) { // SSAT / USAT
            int sh = (op >> 7) & 0x1F; bool asr = op & 0x40;
            int64_t v = asr ? (int64_t)((int32_t)vm >> (sh ? sh : 31)) : (int64_t)(int32_t)(vm << sh);
            bool q = false;
            int sat = (op >> 16) & 0x1F;
            if (op1 & 0x04) r[rd] = sat_u(v, sat, q); else r[rd] = (uint32_t)sat_s(v, sat + 1, q);
            if (q) cpsr |= FQ;
            return;
        }
        if ((op1 == 0x0A || op1 == 0x0E) && op2 == 1) { // SSAT16 / USAT16
            int sat = (op >> 16) & 0xF; bool q = false; uint32_t lo, hi;
            if (op1 == 0x0E) { lo = sat_u((int16_t)vm, sat, q); hi = sat_u((int16_t)(vm >> 16), sat, q); }
            else { lo = (uint32_t)sat_s((int16_t)vm, sat + 1, q) & 0xFFFF; hi = (uint32_t)sat_s((int16_t)(vm >> 16), sat + 1, q) & 0xFFFF; }
            r[rd] = (lo & 0xFFFF) | (hi << 16);
            if (q) cpsr |= FQ;
            return;
        }
        if (op2 == 3) { // extends
            uint32_t v = extend_op(op, vm);
            uint32_t add = rn == 15 ? 0 : r[rn];
            switch (op1 & 7) {
            case 0: { // SXTB16 / SXTAB16
                uint32_t lo = (uint32_t)(int32_t)(int8_t)v + add, hi = (uint32_t)(int32_t)(int8_t)(v >> 16) + (add >> 16);
                r[rd] = (lo & 0xFFFF) | (hi << 16); return;
            }
            case 2: r[rd] = (uint32_t)(int32_t)(int8_t)v + add; return;
            case 3: r[rd] = (uint32_t)(int32_t)(int16_t)v + add; return;
            case 4: { uint32_t lo = (v & 0xFF) + add, hi = ((v >> 16) & 0xFF) + (add >> 16); r[rd] = (lo & 0xFFFF) | (hi << 16); return; }
            case 6: r[rd] = (v & 0xFF) + add; return;
            case 7: r[rd] = (v & 0xFFFF) + add; return;
            default: break;
            }
        }
        if (op1 == 0x0B && op2 == 1) { r[rd] = bswap32(vm); return; }                    // REV
        if (op1 == 0x0B && op2 == 5) { r[rd] = ((vm & 0x00FF00FF) << 8) | ((vm >> 8) & 0x00FF00FF); return; } // REV16
        if (op1 == 0x0F && op2 == 5) { r[rd] = (uint32_t)(int32_t)(int16_t)bswap16((uint16_t)vm); return; }  // REVSH
        if (op1 == 0x08 && op2 == 5) { // SEL
            uint32_t vn = reg(rn, pc), g = cpsr >> 16, res = 0;
            for (int i = 0; i < 4; i++) res |= ((g >> i) & 1 ? vn : vm) & (0xFFu << (i * 8));
            r[rd] = res; return;
        }
        host->undefined(*this, op); return;
    }
    if ((op1 & 0x18) == 0x10) { // signed multiplies (Rd is bits 19-16, Ra bits 15-12)
        int d = rn, a = rd;
        uint32_t vs = r[rs];
        if (op2 & 1) vs = (vs >> 16) | (vs << 16); // X: swap halves
        int32_t m0 = (int16_t)vm, m1 = (int16_t)(vm >> 16), s0 = (int16_t)vs, s1 = (int16_t)(vs >> 16);
        int64_t p0 = (int64_t)m0 * s0, p1 = (int64_t)m1 * s1;
        bool sub_ = op2 & 2;
        if (op1 == 0x10) { // SMLAD/SMLSD/SMUAD/SMUSD
            int64_t sum = sub_ ? p0 - p1 : p0 + p1;
            if (a != 15) sum += (int32_t)r[a];
            if (sum != (int32_t)sum) cpsr |= FQ;
            r[d] = (uint32_t)sum; return;
        }
        if (op1 == 0x14) { // SMLALD / SMLSLD
            int64_t acc = (int64_t)(((uint64_t)r[d] << 32) | r[a]);
            acc += sub_ ? p0 - p1 : p0 + p1;
            r[a] = (uint32_t)acc; r[d] = (uint32_t)((uint64_t)acc >> 32); return;
        }
        if (op1 == 0x15) { // SMMLA / SMMLS / SMMUL (R = bit 5)
            bool round = op & 0x20;
            int64_t prod = (int64_t)(int32_t)vm * (int32_t)r[rs];
            int64_t acc = (a != 15) ? ((int64_t)(int32_t)r[a] << 32) : 0;
            int64_t res = (op2 & 6) == 6 ? acc - prod : acc + prod;
            if (round) res += 0x80000000LL;
            r[d] = (uint32_t)((uint64_t)res >> 32); return;
        }
        host->undefined(*this, op); return;
    }
    // 0x18..0x1F
    if (op1 == 0x18 && op2 == 0) { // USAD8 / USADA8
        uint32_t vn = r[rm], vs2 = r[rs], sum = 0;
        for (int i = 0; i < 4; i++) { int x = (vn >> (i * 8)) & 0xFF, y = (vs2 >> (i * 8)) & 0xFF; sum += x > y ? x - y : y - x; }
        if (rd != 15) sum += r[rd];
        r[rn] = sum; return;
    }
    // ARMv6T2 bitfield ops (not on real ARM11, but harmless to support)
    if ((op1 & 0x1E) == 0x1A && (op2 & 3) == 2) { // SBFX
        int lsb = (op >> 7) & 0x1F, w = ((op >> 16) & 0x1F) + 1;
        r[rd] = (uint32_t)(((int32_t)(vm << (32 - lsb - w))) >> (32 - w)); return;
    }
    if ((op1 & 0x1E) == 0x1E && (op2 & 3) == 2) { // UBFX
        int lsb = (op >> 7) & 0x1F, w = ((op >> 16) & 0x1F) + 1;
        r[rd] = (vm >> lsb) & (w >= 32 ? 0xFFFFFFFFu : ((1u << w) - 1)); return;
    }
    if ((op1 & 0x1E) == 0x1C && (op2 & 3) == 0) { // BFC/BFI
        int lsb = (op >> 7) & 0x1F, msb = (op >> 16) & 0x1F;
        if (msb < lsb) { host->undefined(*this, op); return; }
        uint32_t mask = (msb - lsb == 31) ? 0xFFFFFFFFu : (((1u << (msb - lsb + 1)) - 1) << lsb);
        uint32_t src = rm == 15 ? 0 : (r[rm] << lsb);
        r[rd] = (r[rd] & ~mask) | (src & mask); return;
    }
    host->undefined(*this, op);
}

void Arm11::arm_extra_ldst(uint32_t op, uint32_t pc) {
    bool pre = (op >> 24) & 1, up = (op >> 23) & 1, imm = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, sh = (op >> 5) & 3;
    uint32_t off = imm ? (((op >> 4) & 0xF0) | (op & 0xF)) : r[op & 0xF];
    uint32_t base = reg(rn, pc);
    uint32_t addr = pre ? (up ? base + off : base - off) : base;
    uint32_t post = up ? base + off : base - off;
    auto writeback = [&]() { if (!pre) r[rn] = post; else if (wb) r[rn] = addr; };
    if (!load && sh != 1) { // LDRD / STRD
        if (sh == 2) { uint32_t a0 = rd32(addr), a1 = rd32(addr + 4); writeback(); r[rd] = a0; r[(rd + 1) & 15] = a1; }
        else { wr32(addr, r[rd]); wr32(addr + 4, r[(rd + 1) & 15]); writeback(); }
        return;
    }
    if (load) {
        uint32_t v;
        if (sh == 1) v = rd16(addr);
        else if (sh == 2) v = (uint32_t)(int32_t)(int8_t)rd8(addr);
        else v = (uint32_t)(int32_t)(int16_t)rd16(addr);
        writeback();
        if (rd == 15) jump(v); else r[rd] = v;
    } else {
        uint32_t v = rd == 15 ? pc + 4 : r[rd];
        wr16(addr, (uint16_t)v);
        writeback();
    }
}

void Arm11::arm_misc(uint32_t op, uint32_t pc) {
    // BX / BLX register / BXJ
    if ((op & 0x0FFFFFD0) == 0x012FFF10) {
        uint32_t t = r[op & 0xF];
        if (op & 0x20) r[14] = pc - 4;
        bx(t); return;
    }
    if ((op & 0x0FFFFFF0) == 0x012FFF20) { bx(r[op & 0xF]); return; } // BXJ = BX
    if ((op & 0x0FFF0FF0) == 0x016F0F10) { uint32_t v = r[op & 0xF]; r[(op >> 12) & 0xF] = v ? __builtin_clz(v) : 32; return; } // CLZ
    if ((op & 0x0FBF0FFF) == 0x010F0000) { r[(op >> 12) & 0xF] = cpsr; return; } // MRS (SPSR unpredictable in user)
    if ((op & 0x0FB0FFF0) == 0x0120F000) { // MSR register
        uint32_t v = r[op & 0xF];
        if (op & (1 << 22)) return;
        if (op & (1 << 19)) cpsr = (cpsr & 0x00FFFFFF) | (v & 0xF8000000);
        if (op & (1 << 18)) cpsr = (cpsr & ~0x000F0000u) | (v & 0x000F0000);
        if (op & (1 << 17)) { /* E bit lives in [15:8] partly; user may set E */ cpsr = (cpsr & ~FE) | (v & FE); }
        return;
    }
    if ((op & 0x0F900FF0) == 0x01000050) { // QADD/QSUB/QDADD/QDSUB
        int rd = (op >> 12) & 0xF, rn = (op >> 16) & 0xF, rm = op & 0xF;
        bool q = false; int64_t b = (int32_t)r[rn];
        if (op & (1 << 22)) b = sat_s(b * 2, 32, q);
        int64_t res = (op & (1 << 21)) ? (int64_t)(int32_t)r[rm] - b : (int64_t)(int32_t)r[rm] + b;
        r[rd] = (uint32_t)sat_s(res, 32, q);
        if (q) cpsr |= FQ;
        return;
    }
    if ((op & 0x0FF000F0) == 0x01200070) { host->undefined(*this, op); return; } // BKPT
    if ((op & 0x0F900090) == 0x01000080) { // SMLAxy family
        int opx = (op >> 21) & 3;
        int rd = (op >> 16) & 0xF, rn = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
        bool x = op & 0x20, y = op & 0x40;
        int32_t a = x ? (int16_t)(r[rm] >> 16) : (int16_t)r[rm];
        int32_t b = y ? (int16_t)(r[rs] >> 16) : (int16_t)r[rs];
        switch (opx) {
        case 0: { int64_t res = (int64_t)a * b + (int32_t)r[rn]; if (res != (int32_t)res) cpsr |= FQ; r[rd] = (uint32_t)res; break; }
        case 1: {
            int64_t m = ((int64_t)(int32_t)r[rm] * b) >> 16;
            if (!x) { int64_t res = m + (int32_t)r[rn]; if (res != (int32_t)res) cpsr |= FQ; r[rd] = (uint32_t)res; }
            else r[rd] = (uint32_t)m;
            break;
        }
        case 2: { int64_t acc = (int64_t)(((uint64_t)r[rd] << 32) | r[rn]); acc += (int64_t)a * b; r[rn] = (uint32_t)acc; r[rd] = (uint32_t)((uint64_t)acc >> 32); break; }
        default: r[rd] = (uint32_t)(a * b); break;
        }
        return;
    }
    host->undefined(*this, op);
}

void Arm11::arm_exec(uint32_t op, uint32_t pc) {
    switch ((op >> 25) & 7) {
    case 0:
        if ((op & 0x90) == 0x90) {
            if ((op & 0x60) == 0) { // multiplies, swap, exclusives
                if ((op & 0x0F000000) == 0) {
                    int rd = (op >> 16) & 0xF, rn = (op >> 12) & 0xF, rs = (op >> 8) & 0xF, rm = op & 0xF;
                    int k = (op >> 21) & 7;
                    if (k < 2) { // MUL / MLA
                        uint32_t res = r[rm] * r[rs];
                        if (k == 1) res += r[rn];
                        r[rd] = res;
                        if (op & (1 << 20)) set_nz(res);
                        return;
                    }
                    if (k == 2) { // UMAAL
                        uint64_t res = (uint64_t)r[rm] * r[rs] + r[rn] + r[rd];
                        r[rn] = (uint32_t)res; r[rd] = (uint32_t)(res >> 32); return;
                    }
                    if (k == 3) { // MLS (v6T2)
                        r[rd] = r[rn] - r[rm] * r[rs]; return;
                    }
                    bool sign = k & 2;
                    uint64_t res = sign ? (uint64_t)((int64_t)(int32_t)r[rm] * (int64_t)(int32_t)r[rs]) : (uint64_t)r[rm] * r[rs];
                    if (k & 1) res += ((uint64_t)r[rd] << 32) | r[rn];
                    r[rn] = (uint32_t)res; r[rd] = (uint32_t)(res >> 32);
                    if (op & (1 << 20)) cpsr = (cpsr & 0x3FFFFFFF) | ((res >> 63) ? FN : 0) | (res == 0 ? FZ : 0);
                    return;
                }
                if ((op & 0x0F800000) == 0x01000000) { // SWP / SWPB
                    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, rm = op & 0xF;
                    uint32_t a = r[rn];
                    if (op & (1 << 22)) { uint8_t t = rd8(a); wr8(a, (uint8_t)r[rm]); r[rd] = t; }
                    else { uint32_t t = rd32(a); wr32(a, r[rm]); r[rd] = t; }
                    return;
                }
                if ((op & 0x0F800F00) == 0x01800F00 || (op & 0x0F900FFF) == 0x01900F9F) { // LDREX / STREX family
                    int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF, rt = op & 0xF;
                    int sz = (op >> 21) & 3; uint32_t a = r[rn];
                    if (op & (1 << 20)) {
                        excl_valid = true; excl_addr = a;
                        switch (sz) {
                        case 0: r[rd] = rd32(a); break;
                        case 1: r[rd] = rd32(a); r[(rd + 1) & 15] = rd32(a + 4); break;
                        case 2: r[rd] = rd8(a); break;
                        default: r[rd] = rd16(a); break;
                        }
                    } else {
                        if (excl_valid && excl_addr == a) {
                            switch (sz) {
                            case 0: wr32(a, r[rt]); break;
                            case 1: wr32(a, r[rt]); wr32(a + 4, r[(rt + 1) & 15]); break;
                            case 2: wr8(a, (uint8_t)r[rt]); break;
                            default: wr16(a, (uint16_t)r[rt]); break;
                            }
                            r[rd] = 0;
                        } else r[rd] = 1;
                        excl_valid = false;
                    }
                    return;
                }
                host->undefined(*this, op); return;
            }
            arm_extra_ldst(op, pc); return;
        }
        if ((op & 0x01900000) == 0x01000000) { arm_misc(op, pc); return; }
        arm_data_proc(op, pc); return;
    case 1:
        if ((op & 0x01900000) == 0x01000000) {
            if (op & (1 << 21)) { // MSR immediate (also NOP/YIELD/WFE/WFI/SEV hints with mask 0)
                uint32_t imm = op & 0xFF; int rot = ((op >> 8) & 0xF) * 2; uint32_t v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
                if (!(op & (1 << 22)) && (op & (1 << 19))) cpsr = (cpsr & 0x00FFFFFF) | (v & 0xF8000000);
                if (!(op & (1 << 22)) && (op & (1 << 18))) cpsr = (cpsr & ~0x000F0000u) | (v & 0x000F0000);
                return;
            }
            if ((op & 0x0FF00000) == 0x03000000) { r[(op >> 12) & 0xF] = ((op >> 4) & 0xF000) | (op & 0xFFF); return; } // MOVW (v6T2)
            if ((op & 0x0FF00000) == 0x03400000) { int d = (op >> 12) & 0xF; r[d] = (r[d] & 0xFFFF) | ((((op >> 4) & 0xF000) | (op & 0xFFF)) << 16); return; } // MOVT
            host->undefined(*this, op); return;
        }
        arm_data_proc(op, pc); return;
    case 3:
        if (op & 0x10) { arm_media(op, pc); return; }
        [[fallthrough]];
    case 2: {
        bool pre = (op >> 24) & 1, up = (op >> 23) & 1, byte = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
        int rn = (op >> 16) & 0xF, rd = (op >> 12) & 0xF;
        uint32_t off;
        if (op & (1 << 25)) { bool c; off = shift(r[op & 0xF], (op >> 5) & 3, (op >> 7) & 0x1F, c, true); }
        else off = op & 0xFFF;
        uint32_t base = reg(rn, pc);
        uint32_t addr = pre ? (up ? base + off : base - off) : base;
        uint32_t post = up ? base + off : base - off;
        if (load) {
            uint32_t v = byte ? rd8(addr) : rd32(addr);
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
            if (rd == 15) bx(v); else r[rd] = v;
        } else {
            uint32_t v = rd == 15 ? pc + 4 : r[rd];
            if (byte) wr8(addr, (uint8_t)v); else wr32(addr, v);
            if (!pre) r[rn] = post; else if (wb) r[rn] = addr;
        }
        return;
    }
    case 4: arm_block(op, pc); return;
    case 5: {
        int32_t off = (int32_t)(op << 8) >> 6;
        if (op & (1 << 24)) r[14] = pc - 4;
        jump(pc + off);
        return;
    }
    case 6: arm_coproc(op, pc); return;
    default:
        if (op & (1 << 24)) { host->svc(*this, op & 0xFF); return; }
        arm_coproc(op, pc); return;
    }
}

void Arm11::arm_coproc(uint32_t op, uint32_t pc) {
    int cp = (op >> 8) & 0xF;
    if (cp == 10 || cp == 11) {
        if ((op & 0x0E000000) == 0x0C000000) {
            if ((op & 0x0FE00000) == 0x0C400000) { vfp_xfer(op); return; } // two-register transfers
            vfp_ldst(op, pc); return;
        }
        if (op & 0x10) vfp_xfer(op); else vfp_data(op);
        return;
    }
    if (cp == 15 && (op & 0x0F000010) == 0x0E000010) {
        int crn = (op >> 16) & 0xF, crm = op & 0xF, op1 = (op >> 21) & 7, op2 = (op >> 5) & 7, rd = (op >> 12) & 0xF;
        if (op & (1 << 20)) { // MRC
            uint32_t v = 0;
            if (crn == 13 && crm == 0 && op2 == 3) v = tls;           // user read-only thread ID
            else if (crn == 0 && crm == 0 && op2 == 5) v = 0;          // CPU ID (core 0)
            else if (crn == 15 && crm == 12) v = (uint32_t)ticks;      // performance counters: rough
            if (rd == 15) cpsr = (cpsr & 0x0FFFFFFF) | (v & 0xF0000000); else r[rd] = v;
        }
        // MCR: cache maintenance / barriers: nothing to do
        (void)op1;
        return;
    }
    host->undefined(*this, op);
}

// ---------------------------------------------------------------- VFP

static inline float f_of(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
static inline uint32_t u_of(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
static inline double d_of(uint64_t u) { double f; std::memcpy(&f, &u, 8); return f; }
static inline uint64_t u_of(double f) { uint64_t u; std::memcpy(&u, &f, 8); return u; }

void Arm11::vfp_ldst(uint32_t op, uint32_t pc) {
    bool pre = (op >> 24) & 1, up = (op >> 23) & 1, D = (op >> 22) & 1, wb = (op >> 21) & 1, load = (op >> 20) & 1;
    bool dbl = (op >> 8) & 1;
    int rn = (op >> 16) & 0xF, vd = (op >> 12) & 0xF;
    uint32_t imm = (op & 0xFF) * 4;
    uint32_t base = rn == 15 ? (pc & ~3u) : r[rn];
    if (pre && !wb) { // VLDR / VSTR
        uint32_t a = up ? base + imm : base - imm;
        if (dbl) { if (load) vfp.d[vd] = rd64(a); else wr64(a, vfp.d[vd]); }
        else { int s = (vd << 1) | D; if (load) vfp.s[s] = rd32(a); else wr32(a, vfp.s[s]); }
        return;
    }
    // VLDM / VSTM (IA or DB)
    uint32_t a = up ? base : base - imm;
    if (wb) r[rn] = up ? base + imm : base - imm;
    if (dbl) {
        int n = (op & 0xFF) / 2;
        for (int i = 0; i < n; i++) { int d = (vd + i) & 15; if (load) vfp.d[d] = rd64(a); else wr64(a, vfp.d[d]); a += 8; }
    } else {
        int n = op & 0xFF, s0 = (vd << 1) | D;
        for (int i = 0; i < n; i++) { int s = (s0 + i) & 31; if (load) vfp.s[s] = rd32(a); else wr32(a, vfp.s[s]); a += 4; }
    }
}

void Arm11::vfp_xfer(uint32_t op) {
    if ((op & 0x0FE00000) == 0x0C400000) { // VMOV 2 core regs <-> 2 singles / 1 double
        bool tocore = (op >> 20) & 1;
        int rt2 = (op >> 16) & 0xF, rt = (op >> 12) & 0xF, vm = op & 0xF, M = (op >> 5) & 1;
        if (op & 0x100) {
            if (tocore) { r[rt] = (uint32_t)vfp.d[vm]; r[rt2] = (uint32_t)(vfp.d[vm] >> 32); }
            else vfp.d[vm] = ((uint64_t)r[rt2] << 32) | r[rt];
        } else {
            int s = (vm << 1) | M;
            if (tocore) { r[rt] = vfp.s[s]; r[rt2] = vfp.s[(s + 1) & 31]; }
            else { vfp.s[s] = r[rt]; vfp.s[(s + 1) & 31] = r[rt2]; }
        }
        return;
    }
    int opc1 = (op >> 21) & 7; bool tocore = (op >> 20) & 1;
    int vn = (op >> 16) & 0xF, rt = (op >> 12) & 0xF, N = (op >> 7) & 1;
    if (opc1 == 7 && !(op & 0x100)) { // VMRS / VMSR
        if (tocore) {
            uint32_t v = vn == 1 ? fpscr : vn == 8 ? fpexc : vn == 0 ? 0x410120B4 : 0;
            if (rt == 15) cpsr = (cpsr & 0x0FFFFFFF) | (v & 0xF0000000); else r[rt] = v;
        } else {
            if (vn == 1) fpscr = r[rt]; else if (vn == 8) fpexc = r[rt];
        }
        return;
    }
    if (!(op & 0x100)) { // VMOV core <-> single
        int s = (vn << 1) | N;
        if (tocore) r[rt] = vfp.s[s]; else vfp.s[s] = r[rt];
        return;
    }
    // VMOV core <-> half of double (opc1 bit 0 selects high word)
    bool hi = opc1 & 1;
    if (tocore) r[rt] = hi ? (uint32_t)(vfp.d[vn] >> 32) : (uint32_t)vfp.d[vn];
    else vfp.d[vn] = hi ? ((vfp.d[vn] & 0xFFFFFFFFull) | ((uint64_t)r[rt] << 32)) : ((vfp.d[vn] & ~0xFFFFFFFFull) | r[rt]);
}

void Arm11::vfp_data(uint32_t op) {
    bool dbl = (op >> 8) & 1;
    int vd = (op >> 12) & 0xF, vn = (op >> 16) & 0xF, vm = op & 0xF;
    int D = (op >> 22) & 1, N = (op >> 7) & 1, M = (op >> 5) & 1;
    int opc = ((op >> 20) & 0x8) | ((op >> 19) & 0x4) | ((op >> 19) & 0x2) | ((op >> 6) & 1); // p q r s
    // re-derive pqrs exactly: p=bit23, q=bit21, r=bit20, s=bit6
    opc = (((op >> 23) & 1) << 3) | (((op >> 21) & 1) << 2) | (((op >> 20) & 1) << 1) | ((op >> 6) & 1);
    bool ftz = fpscr & (1u << 24);
    bool dn = fpscr & (1u << 25);
    int sd = (vd << 1) | D, sn = (vn << 1) | N, sm = (vm << 1) | M;
    auto fz = [&](float f) -> float { if (ftz && std::fpclassify(f) == FP_SUBNORMAL) return std::signbit(f) ? -0.0f : 0.0f; return f; };
    auto dz = [&](double f) -> double { if (ftz && std::fpclassify(f) == FP_SUBNORMAL) return std::signbit(f) ? -0.0 : 0.0; return f; };
    auto fnan = [&](float f) -> float { if (dn && std::isnan(f)) return f_of(0x7FC00000); return f; };
    auto dnan = [&](double f) -> double { if (dn && std::isnan(f)) return d_of(0x7FF8000000000000ull); return f; };
    auto S = [&](int i) { return fz(f_of(vfp.s[i])); };
    auto Dv = [&](int i) { return dz(d_of(vfp.d[i])); };
    auto setS = [&](int i, float f) { vfp.s[i] = u_of(fnan(fz(f))); };
    auto setD = [&](int i, double f) { vfp.d[i] = u_of(dnan(dz(f))); };
    auto cmp_flags = [&](double a, double b) {
        uint32_t f;
        if (std::isnan(a) || std::isnan(b)) f = 0x3; else if (a == b) f = 0x6; else if (a < b) f = 0x8; else f = 0x2;
        fpscr = (fpscr & 0x0FFFFFFF) | (f << 28);
    };
    auto round_int = [&](double v, bool towards_zero) -> double {
        if (towards_zero) return std::trunc(v);
        switch ((fpscr >> 22) & 3) {
        case 0: return std::nearbyint(v);
        case 1: return std::ceil(v);
        case 2: return std::floor(v);
        default: return std::trunc(v);
        }
    };
    if (opc != 0xF) {
        if (dbl) {
            double a = Dv(vn), b = Dv(vm), d = Dv(vd), res;
            switch (opc) {
            case 0x0: res = d + a * b; break;
            case 0x1: res = d - a * b; break;
            case 0x2: res = -d + a * b; break;
            case 0x3: res = -d - a * b; break;
            case 0x4: res = a * b; break;
            case 0x5: res = -(a * b); break;
            case 0x6: res = a + b; break;
            case 0x7: res = a - b; break;
            case 0x8: res = a / b; break;
            default: host->undefined(*this, op); return;
            }
            setD(vd, res);
        } else {
            float a = S(sn), b = S(sm), d = S(sd), res;
            switch (opc) {
            case 0x0: res = d + fz(a * b); break;
            case 0x1: res = d - fz(a * b); break;
            case 0x2: res = -d + fz(a * b); break;
            case 0x3: res = -d - fz(a * b); break;
            case 0x4: res = a * b; break;
            case 0x5: res = -(a * b); break;
            case 0x6: res = a + b; break;
            case 0x7: res = a - b; break;
            case 0x8: res = a / b; break;
            default: host->undefined(*this, op); return;
            }
            setS(sd, res);
        }
        return;
    }
    int ext = (vn << 1) | N;
    switch (ext) {
    case 0x00: if (dbl) vfp.d[vd] = vfp.d[vm]; else vfp.s[sd] = vfp.s[sm]; return;                       // VMOV
    case 0x01: if (dbl) vfp.d[vd] = vfp.d[vm] & ~(1ull << 63); else vfp.s[sd] = vfp.s[sm] & 0x7FFFFFFF; return; // VABS
    case 0x02: if (dbl) vfp.d[vd] = vfp.d[vm] ^ (1ull << 63); else vfp.s[sd] = vfp.s[sm] ^ 0x80000000; return;   // VNEG
    case 0x03: if (dbl) setD(vd, std::sqrt(Dv(vm))); else setS(sd, std::sqrt(S(sm))); return;                    // VSQRT
    case 0x08: case 0x09: if (dbl) cmp_flags(Dv(vd), Dv(vm)); else cmp_flags(S(sd), S(sm)); return;              // VCMP(E)
    case 0x0A: case 0x0B: if (dbl) cmp_flags(Dv(vd), 0.0); else cmp_flags(S(sd), 0.0f); return;                  // VCMP(E) #0
    case 0x0F: // VCVT double<->single
        if (dbl) setS(sd, (float)Dv(vm)); else setD(vd, (double)S(sm));
        return;
    case 0x10: case 0x11: { // VCVT int -> float (source is always a single register)
        uint32_t v = vfp.s[sm];
        double x = ext == 0x11 ? (double)(int32_t)v : (double)v;
        if (dbl) setD(vd, x); else setS(sd, (float)x);
        return;
    }
    case 0x18: case 0x19: case 0x1A: case 0x1B: { // VCVT float -> int (destination always single)
        double x = dbl ? Dv(vm) : (double)S(sm);
        bool sgn = ext >= 0x1A, rz = ext & 1;
        uint32_t res;
        if (std::isnan(x)) res = 0;
        else {
            double rr = round_int(x, rz);
            if (sgn) res = rr >= 2147483647.0 ? 0x7FFFFFFF : rr <= -2147483648.0 ? 0x80000000 : (uint32_t)(int32_t)rr;
            else res = rr >= 4294967295.0 ? 0xFFFFFFFF : rr <= 0 ? 0 : (uint32_t)rr;
        }
        vfp.s[sd] = res;
        return;
    }
    default: host->undefined(*this, op); return;
    }
}

// ---------------------------------------------------------------- Thumb (Thumb-1 + ARMv6 additions)

void Arm11::thumb_exec(uint16_t op, uint32_t pc) {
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
            case 0xD: r[rd] = a * b; set_nz(r[rd]); break;
            case 0xE: r[rd] = a & ~b; set_nz(r[rd]); break;
            default: r[rd] = ~b; set_nz(r[rd]); break;
            }
            return;
        }
        if ((op >> 10) == 0x11) {
            int rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 0xF;
            uint32_t v = reg(rs, pc);
            switch ((op >> 8) & 3) {
            case 0: if (rd == 15) jump((pc + v) & ~1u); else r[rd] += v; break;
            case 1: sub(reg(rd, pc), v, 1, true); break;
            case 2: if (rd == 15) jump(v & ~1u); else r[rd] = v; break;
            default:
                if (op & 0x80) r[14] = (pc - 2) | 1; // BLX
                bx(v);
                break;
            }
            return;
        }
        if ((op >> 11) == 0x09) { r[(op >> 8) & 7] = rd32((pc & ~2u) + ((op & 0xFF) << 2)); return; }
        int rd = op & 7; uint32_t a = r[(op >> 3) & 7] + r[(op >> 6) & 7];
        switch ((op >> 9) & 7) {
        case 0: wr32(a, r[rd]); break;
        case 1: wr16(a, (uint16_t)r[rd]); break;
        case 2: wr8(a, (uint8_t)r[rd]); break;
        case 3: r[rd] = (uint32_t)(int32_t)(int8_t)rd8(a); break;
        case 4: r[rd] = rd32(a); break;
        case 5: r[rd] = rd16(a); break;
        case 6: r[rd] = rd8(a); break;
        default: r[rd] = (uint32_t)(int32_t)(int16_t)rd16(a); break;
        }
        return;
    }
    case 3: {
        int rd = op & 7; uint32_t base = r[(op >> 3) & 7]; uint32_t off = (op >> 6) & 0x1F;
        bool byte = (op >> 12) & 1, load = (op >> 11) & 1;
        if (byte) { uint32_t a = base + off; if (load) r[rd] = rd8(a); else wr8(a, (uint8_t)r[rd]); }
        else { uint32_t a = base + off * 4; if (load) r[rd] = rd32(a); else wr32(a, r[rd]); }
        return;
    }
    case 4: {
        if (!(op & 0x1000)) {
            int rd = op & 7; uint32_t a = r[(op >> 3) & 7] + ((op >> 6) & 0x1F) * 2;
            if (op & 0x800) r[rd] = rd16(a); else wr16(a, (uint16_t)r[rd]);
        } else {
            int rd = (op >> 8) & 7; uint32_t a = r[13] + ((op & 0xFF) << 2);
            if (op & 0x800) r[rd] = rd32(a); else wr32(a, r[rd]);
        }
        return;
    }
    case 5: {
        if (!(op & 0x1000)) {
            int rd = (op >> 8) & 7; uint32_t imm = (op & 0xFF) << 2;
            r[rd] = (op & 0x800) ? r[13] + imm : (pc & ~2u) + imm;
            return;
        }
        if ((op & 0xFF00) == 0xB000) { uint32_t imm = (op & 0x7F) << 2; r[13] = (op & 0x80) ? r[13] - imm : r[13] + imm; return; }
        if ((op & 0xFF00) == 0xB200) { // SXTH SXTB UXTH UXTB
            int rd = op & 7; uint32_t v = r[(op >> 3) & 7];
            switch ((op >> 6) & 3) {
            case 0: r[rd] = (uint32_t)(int32_t)(int16_t)v; break;
            case 1: r[rd] = (uint32_t)(int32_t)(int8_t)v; break;
            case 2: r[rd] = v & 0xFFFF; break;
            default: r[rd] = v & 0xFF; break;
            }
            return;
        }
        if ((op & 0xFF00) == 0xBA00) { // REV REV16 REVSH
            int rd = op & 7; uint32_t v = r[(op >> 3) & 7];
            switch ((op >> 6) & 3) {
            case 0: r[rd] = bswap32(v); break;
            case 1: r[rd] = ((v & 0x00FF00FF) << 8) | ((v >> 8) & 0x00FF00FF); break;
            case 3: r[rd] = (uint32_t)(int32_t)(int16_t)bswap16((uint16_t)v); break;
            default: host->undefined(*this, op); break;
            }
            return;
        }
        if ((op & 0xFFF7) == 0xB650) { if (op & 8) cpsr |= FE; else cpsr &= ~FE; return; } // SETEND
        if ((op & 0xFFE8) == 0xB660) return;                                                 // CPS
        if ((op & 0xF600) == 0xB400) {
            bool load = (op >> 11) & 1, extra = (op >> 8) & 1;
            uint8_t list = op & 0xFF;
            int n = __builtin_popcount(list) + (extra ? 1 : 0);
            if (!load) {
                uint32_t addr = r[13] - 4 * n; r[13] = addr;
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { wr32(addr, r[i]); addr += 4; }
                if (extra) wr32(addr, r[14]);
            } else {
                uint32_t addr = r[13];
                for (int i = 0; i < 8; i++) if (list & (1 << i)) { r[i] = rd32(addr); addr += 4; }
                uint32_t pcv = 0;
                if (extra) { pcv = rd32(addr); addr += 4; }
                r[13] = addr;
                if (extra) bx(pcv);
            }
            return;
        }
        if ((op & 0xFF00) == 0xBE00) { host->undefined(*this, op); return; } // BKPT
        if ((op & 0xFF00) == 0xBF00) return; // hints
        host->undefined(*this, op);
        return;
    }
    case 6: {
        if (!(op & 0x1000)) { // LDMIA/STMIA
            bool load = (op >> 11) & 1; int rb = (op >> 8) & 7; uint8_t list = op & 0xFF;
            uint32_t addr = r[rb];
            int n = __builtin_popcount(list); uint32_t newbase = addr + 4 * n;
            for (int i = 0; i < 8; i++) {
                if (!(list & (1 << i))) continue;
                if (load) r[i] = rd32(addr); else wr32(addr, r[i]);
                addr += 4;
            }
            if (!load || !(list & (1 << rb))) r[rb] = newbase;
            return;
        }
        int c = (op >> 8) & 0xF;
        if (c == 0xF) { host->svc(*this, op & 0xFF); return; }
        if (c == 0xE) { host->undefined(*this, op); return; }
        if (cond(c)) jump(pc + ((int32_t)(int8_t)(op & 0xFF) << 1));
        return;
    }
    default: {
        int h = (op >> 11) & 3;
        if (h == 0) { int32_t off = (int32_t)((uint32_t)(op & 0x7FF) << 21) >> 20; jump(pc + off); }
        else if (h == 2) { int32_t off = (int32_t)((uint32_t)(op & 0x7FF) << 21) >> 9; r[14] = pc + off; }
        else if (h == 3) {
            uint32_t next = pc - 2; uint32_t target = r[14] + ((op & 0x7FF) << 1);
            r[14] = next | 1; jump(target);
        } else { // BLX suffix: to ARM
            uint32_t next = pc - 2; uint32_t target = (r[14] + ((op & 0x7FF) << 1)) & ~3u;
            r[14] = next | 1; cpsr &= ~FT; jump(target);
        }
        return;
    }
    }
}

} // namespace n3ds
