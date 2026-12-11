// x86-64 JIT for PICA200 vertex shaders. Our own design: each program is compiled into straight-line SSE code with
// its CALL/IF/LOOP blocks inlined (the same block structure the interpreter's frame stack walks), operating on the
// ShaderState in memory. Hot arithmetic is emitted inline with the interpreter's exact semantics (PICA 0*inf = 0
// multiply, operand order of the dot products, min/max/compare NaN behaviour); everything else calls the shared
// shader_exec_data() so results are bit-identical to the interpreter. Programs the block compiler cannot express
// (jumps out of a block, BREAK outside a loop, geometry-only ops) stay on the interpreter.
#include "gpu.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>
#include <sys/mman.h>

namespace n3ds {

void shader_exec_data(const ShaderSetup& s, ShaderState& st, const DInst& di, uint32_t code);
uint32_t shader_jit_ctl(ShaderCtl* c, ShaderState* st, const ShaderSetup* s, uint32_t pc);
int shader_jit_branch(ShaderCtl* c, ShaderState* st, const ShaderSetup* s, uint32_t pc);
uint32_t shader_jit_check(ShaderCtl* c, ShaderState* st, uint32_t pc);
void shader_jit_tail(ShaderCtl* c, ShaderState* st, const ShaderSetup* s, uint32_t pc);

namespace {

// ---------------------------------------------------------------- executable memory + constant pool
constexpr size_t kJitSize = 32u << 20;
struct JitMem {
    uint8_t* base = nullptr; size_t used = 0;
    // constant pool at the start of the region (RIP-relative from all code)
    enum { kOnes = 0, kSign = 16, kOneSS = 32 };
    JitMem() {
        void* p = mmap(nullptr, kJitSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return;
        base = (uint8_t*)p;
        float ones[4] = {1, 1, 1, 1}; uint32_t sign[4] = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
        std::memcpy(base + kOnes, ones, 16); std::memcpy(base + kSign, sign, 16); std::memcpy(base + kOneSS, ones, 16);
        used = 64;
    }
};
JitMem& jit_mem() { static JitMem m; return m; }

// ---------------------------------------------------------------- a small x86-64 emitter
enum Gp { RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7 };
struct Mem { int base; int disp; bool index_rax = false; bool rip = false; };   // [base+disp], [base+rax+disp], [rip+abs]

struct Emitter {
    std::vector<uint8_t> b;
    struct RipFix { size_t at; size_t pool_off; };   // disp32 at b[at] -> pool offset in the JIT region
    std::vector<RipFix> rip;
    std::vector<size_t> labels;                      // position or SIZE_MAX
    struct Fix { size_t at; int label; };
    std::vector<Fix> fixes;
    void u8(uint8_t v) { b.push_back(v); }
    void u32(uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (i * 8))); }
    void u64(uint64_t v) { for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (i * 8))); }
    int new_label() { labels.push_back(SIZE_MAX); return (int)labels.size() - 1; }
    void bind(int l) { labels[l] = b.size(); }
    // modrm + sib + disp for a memory operand, reg field r
    void modrm_mem(int r, const Mem& m) {
        if (m.rip) { u8((uint8_t)(0x05 | (r << 3))); rip.push_back({b.size(), (size_t)m.disp}); u32(0); return; }
        if (m.index_rax) { u8((uint8_t)(0x84 | (r << 3))); u8((uint8_t)(0x00 | (RAX << 3) | m.base)); u32((uint32_t)m.disp); return; }
        if (m.base == RSP) { u8((uint8_t)(0x84 | (r << 3))); u8(0x24); u32((uint32_t)m.disp); return; }
        u8((uint8_t)(0x80 | (r << 3) | m.base)); u32((uint32_t)m.disp);
    }
    void modrm_rr(int r, int rm) { u8((uint8_t)(0xC0 | (r << 3) | rm)); }
    // SSE: [prefix] 0F op
    void sse_m(int prefix, uint8_t op, int x, const Mem& m) { if (prefix) u8((uint8_t)prefix); u8(0x0F); u8(op); modrm_mem(x, m); }
    void sse_r(int prefix, uint8_t op, int x, int y) { if (prefix) u8((uint8_t)prefix); u8(0x0F); u8(op); modrm_rr(x, y); }
    void movups_load(int x, const Mem& m) { sse_m(0, 0x10, x, m); }
    void movups_store(const Mem& m, int x) { sse_m(0, 0x11, x, m); }
    void movss_load(int x, const Mem& m) { sse_m(0xF3, 0x10, x, m); }
    void movaps(int x, int y) { sse_r(0, 0x28, x, y); }
    void shufps(int x, int y, uint8_t imm) { sse_r(0, 0xC6, x, y); u8(imm); }
    void addps(int x, int y) { sse_r(0, 0x58, x, y); }
    void mulps(int x, int y) { sse_r(0, 0x59, x, y); }
    void maxps(int x, int y) { sse_r(0, 0x5F, x, y); }
    void minps(int x, int y) { sse_r(0, 0x5D, x, y); }
    void andps(int x, int y) { sse_r(0, 0x54, x, y); }
    void andnps(int x, int y) { sse_r(0, 0x55, x, y); }
    void xorps_m(int x, const Mem& m) { sse_m(0, 0x57, x, m); }
    void andps_m(int x, const Mem& m) { sse_m(0, 0x54, x, m); }
    void cmpps(int x, int y, uint8_t pred) { sse_r(0, 0xC2, x, y); u8(pred); }
    void addss(int x, int y) { sse_r(0xF3, 0x58, x, y); }
    void divss(int x, int y) { sse_r(0xF3, 0x5E, x, y); }
    void sqrtss(int x, int y) { sse_r(0xF3, 0x51, x, y); }
    void roundps(int x, int y, uint8_t imm) { u8(0x66); u8(0x0F); u8(0x3A); u8(0x08); modrm_rr(x, y); u8(imm); }
    void blendps(int x, int y, uint8_t imm) { u8(0x66); u8(0x0F); u8(0x3A); u8(0x0C); modrm_rr(x, y); u8(imm); }
    // integer
    void mov_r32_m(int r, const Mem& m) { u8(0x8B); modrm_mem(r, m); }
    void mov_m_r32(const Mem& m, int r) { u8(0x89); modrm_mem(r, m); }
    void movzx8(int r, const Mem& m) { u8(0x0F); u8(0xB6); modrm_mem(r, m); }
    void movzx16(int r, const Mem& m) { u8(0x0F); u8(0xB7); modrm_mem(r, m); }
    void movsx8(int r, const Mem& m) { u8(0x0F); u8(0xBE); modrm_mem(r, m); }
    void add_r32_imm(int r, int32_t v) { u8(0x81); modrm_rr(0, r); u32((uint32_t)v); }
    void cmp_r32_imm(int r, int32_t v) { u8(0x81); modrm_rr(7, r); u32((uint32_t)v); }
    void xor_r32_imm(int r, int32_t v) { u8(0x81); modrm_rr(6, r); u32((uint32_t)v); }
    void test_r32_imm(int r, int32_t v) { u8(0xF7); modrm_rr(0, r); u32((uint32_t)v); }
    void and_rr(int d, int s) { u8(0x21); modrm_rr(s, d); }
    void or_rr(int d, int s) { u8(0x09); modrm_rr(s, d); }
    void mov_rr32(int d, int s) { u8(0x89); modrm_rr(s, d); }
    void shl_r64(int r, uint8_t n) { u8(0x48); u8(0xC1); modrm_rr(4, r); u8(n); }
    void add_m_r32(const Mem& m, int r) { u8(0x01); modrm_mem(r, m); }
    void sub_m_imm8(const Mem& m, int8_t v) { u8(0x83); modrm_mem(5, m); u8((uint8_t)v); }
    void mov_m_imm32(const Mem& m, uint32_t v) { u8(0xC7); modrm_mem(0, m); u32(v); }
    void mov_r64_imm(int r, uint64_t v) { u8(0x48); u8((uint8_t)(0xB8 + r)); u64(v); }
    void mov_rr64(int d, int s) { u8(0x48); u8(0x89); modrm_rr(s, d); }
    void call_rax() { u8(0xFF); u8(0xD0); }
    void cvttss2si(int r, int x) { u8(0xF3); u8(0x0F); u8(0x2C); modrm_rr(r, x); }
    void jmp(int l) { u8(0xE9); fixes.push_back({b.size(), l}); u32(0); }
    void jcc(uint8_t cc, int l) { u8(0x0F); u8((uint8_t)(0x80 | cc)); fixes.push_back({b.size(), l}); u32(0); }
    enum { JB = 2, JAE = 3, JE = 4, JNE = 5, JLE = 0xE, JG = 0xF };
};

// ---------------------------------------------------------------- the compiler
struct Compiler {
    const ShaderSetup& s;
    const DInst* dec;
    std::deque<DInst>& keep;       // instruction copies the generated code points at
    Emitter e;
    bool fail = false; const char* why = ""; uint32_t why_pc = 0;
    int epilogue = 0;
    uint32_t prog_end = 0;         // first index after the last non-zero instruction

    Compiler(const ShaderSetup& ss, const DInst* d, std::deque<DInst>& k) : s(ss), dec(d), keep(k) {}

    static int off_in(int i) { return (int)offsetof(ShaderState, in) + i * 16; }
    static int off_out(int i) { return (int)offsetof(ShaderState, out) + i * 16; }
    static int off_tmp(int i) { return (int)offsetof(ShaderState, tmp) + i * 16; }
    static int off_f(int i) { return (int)offsetof(ShaderSetup, f) + i * 16; }
    Mem st(int disp) { return {RBX, disp}; }
    Mem su(int disp) { return {RBP, disp}; }
    Mem pool(int off) { Mem m{0, off}; m.rip = true; return m; }

    // load an operand into xmm x (uses rax)
    void load_src(int x, const DSrc& o) {
        if (o.file == 0) e.movups_load(x, st(off_in(o.idx)));
        else if (o.file == 1) e.movups_load(x, st(off_tmp(o.idx)));
        else if (!o.rel) e.movups_load(x, su(off_f(o.idx)));
        else {
            int lo = e.new_label(), ld = e.new_label();
            int roff = o.rel == 1 ? (int)offsetof(ShaderState, a0x) : o.rel == 2 ? (int)offsetof(ShaderState, a0y) : (int)offsetof(ShaderState, aL);
            e.mov_r32_m(RAX, st(roff));
            e.add_r32_imm(RAX, o.idx);
            e.cmp_r32_imm(RAX, 96);
            e.jcc(Emitter::JAE, lo);           // unsigned: negative or >= 96 -> (1,1,1,1)
            e.shl_r64(RAX, 4);
            Mem m{RBP, off_f(0)}; m.index_rax = true;
            e.movups_load(x, m);
            e.jmp(ld);
            e.bind(lo);
            e.movups_load(x, pool(JitMem::kOnes));
            e.bind(ld);
        }
        uint8_t imm = (uint8_t)(o.sw[0] | (o.sw[1] << 2) | (o.sw[2] << 4) | (o.sw[3] << 6));
        if (imm != 0xE4) e.shufps(x, x, imm);
        if (o.neg) e.xorps_m(x, pool(JitMem::kSign));
    }
    void store_dst(const DInst& di, int x) {
        Mem m = st(di.dst_tmp ? off_tmp(di.dst_idx) : off_out(di.dst_idx));
        if (di.mask == 0xF) { e.movups_store(m, x); return; }
        if (di.mask == 0) return;
        uint8_t imm = (uint8_t)(((di.mask >> 3) & 1) | (((di.mask >> 2) & 1) << 1) | (((di.mask >> 1) & 1) << 2) | ((di.mask & 1) << 3));
        e.movups_load(7, m);
        e.blendps(7, x, imm);
        e.movups_store(m, 7);
    }
    // x = pmul(x, y) lane-wise: product, but 0 where the product is NaN and neither input is (0 * inf)
    void pmul(int x, int y) {
        e.movaps(6, x); e.cmpps(6, y, 3);   // 6 = a or b is NaN
        e.mulps(x, y);
        e.movaps(5, x); e.cmpps(5, 5, 3);   // 5 = r is NaN
        e.andnps(6, 5);                     // 6 = r NaN and inputs not
        e.andnps(6, x);                     // 6 = r with those lanes cleared
        e.movaps(x, 6);
    }
    void call_data(uint32_t pc) {
        keep.push_back(dec[pc]);
        e.mov_rr64(RDI, RBP); e.mov_rr64(RSI, RBX);
        e.mov_r64_imm(RDX, (uint64_t)(uintptr_t)&keep.back());
        e.u8(0xB9); e.u32(s.code[pc]);   // mov ecx, code
        e.mov_r64_imm(RAX, (uint64_t)(uintptr_t)&shader_exec_data);
        e.call_rax();
    }
    // eax = condition of IFC/CALLC/JMPC/BREAKC
    void cond(uint32_t code) {
        bool refx = (code >> 25) & 1, refy = (code >> 24) & 1;
        e.movzx8(RAX, st((int)offsetof(ShaderState, cmpx)));
        e.movzx8(RCX, st((int)offsetof(ShaderState, cmpy)));
        if (!refx) e.xor_r32_imm(RAX, 1);
        if (!refy) e.xor_r32_imm(RCX, 1);
        switch ((code >> 22) & 3) {
        case 0: e.or_rr(RAX, RCX); break;
        case 1: e.and_rr(RAX, RCX); break;
        case 2: break;
        default: e.mov_rr32(RAX, RCX); break;
        }
        e.test_r32_imm(RAX, 1);
    }
    void bool_uniform(uint32_t idx) {
        e.movzx16(RAX, su((int)offsetof(ShaderSetup, b)));
        e.test_r32_imm(RAX, 1 << idx);
    }

    bool data_inline(uint32_t pc) {
        uint32_t code = s.code[pc], op = code >> 26;
        const DInst& di = dec[pc];
        switch (op) {
        case 0x00: load_src(0, di.a); load_src(1, di.b); e.addps(0, 1); store_dst(di, 0); return true;
        case 0x08: load_src(0, di.a); load_src(1, di.b); pmul(0, 1); store_dst(di, 0); return true;
        case 0x13: load_src(0, di.a); store_dst(di, 0); return true;
        case 0x0C: load_src(0, di.a); load_src(1, di.b); e.maxps(0, 1); store_dst(di, 0); return true;
        case 0x0D: load_src(0, di.a); load_src(1, di.b); e.minps(0, 1); store_dst(di, 0); return true;
        case 0x09: case 0x1A:   // a >= b  ->  b <= a (false for NaN, as the interpreter)
            load_src(0, di.a); load_src(1, di.b); e.cmpps(1, 0, 2); e.andps_m(1, pool(JitMem::kOnes)); store_dst(di, 1); return true;
        case 0x0A: case 0x1B:   // a < b
            load_src(0, di.a); load_src(1, di.b); e.cmpps(0, 1, 1); e.andps_m(0, pool(JitMem::kOnes)); store_dst(di, 0); return true;
        case 0x0B: load_src(0, di.a); e.roundps(0, 0, 0x09); store_dst(di, 0); return true;   // floor
        case 0x0E:   // 1 / a.x
            load_src(0, di.a); e.movss_load(1, pool(JitMem::kOneSS)); e.divss(1, 0); e.shufps(1, 1, 0); store_dst(di, 1); return true;
        case 0x0F:   // 1 / sqrt(a.x)
            load_src(0, di.a); e.sqrtss(2, 0); e.movss_load(1, pool(JitMem::kOneSS)); e.divss(1, 2); e.shufps(1, 1, 0); store_dst(di, 1); return true;
        default: break;
        }
        if (op >= 0x30) {   // MAD: pmul(a, b) + c
            load_src(0, di.a); load_src(1, di.b); pmul(0, 1); load_src(2, di.c); e.addps(0, 2); store_dst(di, 0); return true;
        }
        return false;
    }
    void dot(uint32_t pc) {
        uint32_t op = s.code[pc] >> 26;
        const DInst& di = dec[pc];
        load_src(0, di.a); load_src(1, di.b);
        e.movaps(3, 1);
        pmul(0, 1);                              // 0 = products
        e.movaps(4, 0);                          // 4 = x + y + ...
        e.movaps(2, 0); e.shufps(2, 2, 0x55); e.addss(4, 2);
        e.movaps(2, 0); e.shufps(2, 2, 0xAA); e.addss(4, 2);
        if (op == 0x02) { e.movaps(2, 0); e.shufps(2, 2, 0xFF); e.addss(4, 2); }
        if (op == 0x03 || op == 0x18) { e.movaps(2, 3); e.shufps(2, 2, 0xFF); e.addss(4, 2); }
        e.shufps(4, 4, 0);
        store_dst(di, 4);
    }

    // Every instruction of the program is emitted once, in order. Data instructions run inline (or through
    // shader_exec_data); control instructions call shader_jit_ctl, which does exactly what the interpreter does
    // (including its CALL/IF/LOOP frame stack, kept in a ShaderCtl on this function's stack) and returns the next
    // pc, reached through a jump table. After a data instruction the interpreter's "end of frame" check can only
    // fire at pcs that some IF/CALL/LOOP could have pushed as a frame end, so only those pcs pay for it.
    static constexpr int kFrame = 408;      // >= sizeof(ShaderCtl), keeps rsp 16-byte aligned for calls
    std::vector<uint8_t> is_final;
    int dispatch = 0, tail = 0;
    std::vector<int> lab;
    void ctx_args() {                         // rdi = &ctl (rsp), rsi = state
        e.u8(0x48); e.u8(0x8D); e.u8(0x3C); e.u8(0x24);   // lea rdi, [rsp]
        e.mov_rr64(RSI, RBX);
    }
    void flow(uint32_t next) {
        if (next < 4096 && is_final[next]) {
            ctx_args(); e.u8(0xBA); e.u32(next);            // mov edx, next
            e.mov_r64_imm(RAX, (uint64_t)(uintptr_t)&shader_jit_check); e.call_rax();
            e.jmp(dispatch);
        } else if (next >= prog_end) { e.u8(0xB8); e.u32(next); e.jmp(dispatch); }   // mov eax, next
        // else: falls through to the next instruction's code
    }
    // continue at a pc known at compile time, with the same frame-end check the interpreter does after any step
    void goto_pc(uint32_t next) {
        if (next < 4096 && is_final[next]) {
            ctx_args(); e.u8(0xBA); e.u32(next);
            e.mov_r64_imm(RAX, (uint64_t)(uintptr_t)&shader_jit_check); e.call_rax();
            e.jmp(dispatch);
        } else if (next >= prog_end) { e.u8(0xB8); e.u32(next); e.jmp(dispatch); }
        else e.jmp(lab[next]);
    }
    ShaderJitFn compile(uint8_t* region, size_t cap, size_t& used) {
        prog_end = 0;
        for (uint32_t p = 0; p < 4096; p++) if (s.code[p]) prog_end = p + 1;
        if (s.entry >= prog_end) return nullptr;
        is_final.assign(4097, 0);
        for (uint32_t p = 0; p < prog_end; p++) {
            uint32_t code = s.code[p], op = code >> 26, dst = (code >> 10) & 0xFFF, num = code & 0xFF;
            if (op == 0x27 || op == 0x28) is_final[dst] = 1;
            else if (op >= 0x24 && op <= 0x26) { if (dst + num < 4096) is_final[dst + num] = 1; }
            else if (op == 0x29) { if (dst + 1 < 4096) is_final[dst + 1] = 1; }
        }
        epilogue = e.new_label(); dispatch = e.new_label(); tail = e.new_label();
        lab.resize(prog_end);
        for (auto& l : lab) l = e.new_label();
        // prologue: push rbx; push rbp; sub rsp, kFrame; rbx = state; rbp = setup; ctl.sp = ctl.guard = 0
        e.u8(0x53); e.u8(0x55); e.u8(0x48); e.u8(0x81); e.u8(0xEC); e.u32(kFrame);
        e.mov_rr64(RBX, RDI); e.mov_rr64(RBP, RSI);
        e.mov_m_imm32({RSP, (int)offsetof(ShaderCtl, sp)}, 0);
        e.mov_m_imm32({RSP, (int)offsetof(ShaderCtl, guard)}, 0);
        e.jmp(lab[s.entry]);
        for (uint32_t pc = 0; pc < prog_end; pc++) {
            e.bind(lab[pc]);
            uint32_t code = s.code[pc], op = code >> 26;
            switch (op) {
            case 0x01: case 0x02: case 0x03: case 0x18: dot(pc); flow(pc + 1); break;
            case 0x00: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x13: case 0x1A: case 0x1B:
                if (!data_inline(pc)) call_data(pc);
                flow(pc + 1); break;
            case 0x04: case 0x05: case 0x06: case 0x07: case 0x12: case 0x19: case 0x2E: case 0x2F:
                call_data(pc); flow(pc + 1); break;
            case 0x21: flow(pc + 1); break;                 // NOP
            case 0x22: e.jmp(epilogue); break;              // END
            default:
                if (op >= 0x30) { if (!data_inline(pc)) call_data(pc); flow(pc + 1); break; }
                if (op >= 0x10 && op < 0x20 && op != 0x12 && op != 0x13 && !(op >= 0x18 && op <= 0x1B)) {   // unused data opcodes: no effect
                    flow(pc + 1); break;
                }
                if ((op >= 0x24 && op <= 0x28) || op == 0x2C || op == 0x2D) {   // branches with fixed targets
                    const uint32_t dst = (code >> 10) & 0xFFF;
                    const bool is_if = op == 0x27 || op == 0x28;
                    const uint32_t t1 = is_if ? pc + 1 : dst, t0 = is_if ? dst : pc + 1;
                    ctx_args(); e.mov_rr64(RDX, RBP); e.u8(0xB9); e.u32(pc);
                    e.mov_r64_imm(RAX, (uint64_t)(uintptr_t)&shader_jit_branch); e.call_rax();
                    e.cmp_r32_imm(RAX, 2); e.jcc(Emitter::JE, epilogue);
                    int l0 = e.new_label();
                    e.cmp_r32_imm(RAX, 0); e.jcc(Emitter::JE, l0);
                    goto_pc(t1);
                    e.bind(l0);
                    goto_pc(t0);
                    break;
                }
                // control: LOOP/BREAK*/EMIT/SETEMIT
                ctx_args(); e.mov_rr64(RDX, RBP); e.u8(0xB9); e.u32(pc);   // mov ecx, pc
                e.mov_r64_imm(RAX, (uint64_t)(uintptr_t)&shader_jit_ctl); e.call_rax();
                e.jmp(dispatch);
                break;
            }
        }
        // fell off the last instruction
        e.u8(0xB8); e.u32(prog_end); e.jmp(dispatch);
        // dispatch: eax = next pc (~0 = END)
        e.bind(dispatch);
        e.cmp_r32_imm(RAX, -1); e.jcc(Emitter::JE, epilogue);
        e.cmp_r32_imm(RAX, (int32_t)prog_end); e.jcc(Emitter::JAE, tail);
        size_t table_imm = e.b.size() + 2;
        e.mov_r64_imm(RCX, 0);                                    // patched: table address
        e.u8(0xFF); e.u8(0x24); e.u8(0xC1);                        // jmp [rcx + rax*8]
        e.bind(tail);
        ctx_args(); e.mov_rr64(RDX, RBP); e.mov_rr32(RCX, RAX);
        e.mov_r64_imm(RAX, (uint64_t)(uintptr_t)&shader_jit_tail); e.call_rax();
        e.bind(epilogue);
        e.u8(0x48); e.u8(0x81); e.u8(0xC4); e.u32(kFrame); e.u8(0x5D); e.u8(0x5B); e.u8(0xC3);
        if (fail) return nullptr;
        for (auto& f : e.fixes) {
            if (e.labels[f.label] == SIZE_MAX) return nullptr;
            int32_t rel = (int32_t)((int64_t)e.labels[f.label] - (int64_t)(f.at + 4));
            std::memcpy(&e.b[f.at], &rel, 4);
        }
        size_t n = (e.b.size() + 7) & ~size_t(7);
        size_t total = n + prog_end * 8;
        if (used + total > cap) return nullptr;
        uint8_t* dst = region + used;
        uint64_t* table = (uint64_t*)(dst + n);
        uint64_t ta = (uint64_t)(uintptr_t)table; std::memcpy(&e.b[table_imm], &ta, 8);
        for (auto& r : e.rip) {
            int64_t rel = (int64_t)(region + r.pool_off) - (int64_t)(dst + r.at + 4);
            int32_t v = (int32_t)rel; std::memcpy(&e.b[r.at], &v, 4);
        }
        std::memcpy(dst, e.b.data(), e.b.size());
        for (uint32_t p = 0; p < prog_end; p++) table[p] = (uint64_t)(uintptr_t)(dst + e.labels[lab[p]]);
        used += (total + 15) & ~size_t(15);
        return (ShaderJitFn)(void*)dst;
    }
};

struct Program { ShaderJitFn fn = nullptr; std::deque<DInst> keep; };
std::unordered_map<uint64_t, Program*> g_programs;
struct Current { const ShaderSetup* owner = nullptr; uint64_t version = ~0ull; ShaderJitFn fn = nullptr; };
Current g_cur[2];
Current& cur_slot(const ShaderSetup& s) {
    for (auto& c : g_cur) if (c.owner == &s) return c;
    for (auto& c : g_cur) if (!c.owner) { c.owner = &s; return c; }
    g_cur[1] = Current{}; g_cur[1].owner = &s; return g_cur[1];
}
#if defined(__x86_64__)
bool jit_enabled() { static const bool on = !(getenv("KESTREL_3DS_NOJIT") && *getenv("KESTREL_3DS_NOJIT") && *getenv("KESTREL_3DS_NOJIT") != '0'); return on; }
#else
bool jit_enabled() { return false; }   // the shader JIT writes x86-64 code
#endif

} // namespace

void prepare_shader_jit(const ShaderSetup& s) {
    if (!jit_enabled()) return;
    Current& c = cur_slot(s);
    if (c.version == s.code_hash_dirty) return;
    const DInst* dec = prepare_shader(s);
    // programs are cached by content: games re-upload the same shaders often
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    uint32_t last = 0;
    for (uint32_t p = 0; p < 4096; p++) if (s.code[p]) last = p + 1;
    for (uint32_t p = 0; p < last; p++) mix(s.code[p]);
    for (int k = 0; k < 128; k++) mix(s.opdesc[k]);
    mix(s.entry); mix(last);
    auto it = g_programs.find(h);
    if (it == g_programs.end()) {
        Program* pr = new Program();
        JitMem& m = jit_mem();
        static const bool log = getenv("KESTREL_3DS_JITLOG") != nullptr;
        if (m.base) {
            Compiler cc(s, dec, pr->keep); pr->fn = cc.compile(m.base, kJitSize, m.used);
            if (log) fprintf(stderr, "shader jit: program %016llx entry %03X len %u -> %s (%zu KB JIT memory used)\n", (unsigned long long)h, s.entry, last, pr->fn ? "compiled" : "interpreter", m.used >> 10);
        }
        it = g_programs.emplace(h, pr).first;
    }
    c.fn = it->second->fn;
    c.version = s.code_hash_dirty;
}

ShaderJitFn shader_jit_lookup(const ShaderSetup& s) {
    for (auto& c : g_cur) if (c.owner == &s) return c.version == s.code_hash_dirty ? c.fn : nullptr;
    return nullptr;
}

} // namespace n3ds
