// Nintendo 3DS ARM11 MPCore application core, user mode only (ARMv6K + VFPv2).
// Kestrel runs 3DS programs with a high-level emulated operating system: only the game's own
// user-mode code runs on this interpreter; supervisor calls (SVC) go to the C++ kernel.
// Written from the ARM Architecture Reference Manual (ARMv6 / VFPv2) descriptions.
#pragma once
#include <cstdint>
#include <cstring>

namespace n3ds {

constexpr uint32_t kPageBits = 12, kPageSize = 1u << kPageBits, kPageMask = kPageSize - 1;

// Saved registers of one guest thread. The kernel swaps these in and out of the CPU.
struct ThreadContext {
    uint32_t r[16] = {};
    uint32_t cpsr = 0x10;
    uint32_t fpscr = 0x03C00000;   // RunFast: flush-to-zero + default NaN (what the 3DS OS sets up)
    uint32_t fpexc = 0x40000000;
    uint64_t d[16] = {};           // VFP registers (s0..s31 alias d0..d15)
    uint32_t tls = 0;              // CP15 c13 user read-only thread register
};

class Arm11;

// What the CPU needs from the system around it.
struct Arm11Host {
    virtual ~Arm11Host() = default;
    virtual void svc(Arm11& cpu, uint32_t num) = 0;               // SVC instruction
    virtual void fault(Arm11& cpu, uint32_t addr, bool write) = 0; // unmapped access
    virtual void undefined(Arm11& cpu, uint32_t op) = 0;          // instruction we can't run
    // slow path for addresses with no page pointer (MMIO-like or special areas). return false = unmapped
    virtual bool slow_read(uint32_t addr, uint32_t& v, int size) { (void)addr; (void)v; (void)size; return false; }
    virtual bool slow_write(uint32_t addr, uint32_t v, int size) { (void)addr; (void)v; (void)size; return false; }
};

class Arm11 {
  public:
    uint32_t r[16] = {};
    uint32_t cpsr = 0x10;
    union { uint64_t d[16]; uint32_t s[32]; } vfp = {};
    uint32_t fpscr = 0x03C00000, fpexc = 0x40000000;
    uint32_t tls = 0;
    // exclusive monitor (single core view)
    bool excl_valid = false; uint32_t excl_addr = 0;

    uint8_t** pages = nullptr;    // 1M entries, host pointer for each 4 KB guest page, nullptr = slow path
    Arm11Host* host = nullptr;

    bool stop = false;            // set by svc/fault handlers to break out of run()
    int64_t ticks = 0;            // instructions executed (approximate cycle count)

    void load_context(const ThreadContext& c);
    void save_context(ThreadContext& c) const;

    // Run until `budget` instructions are spent or `stop` is set. Returns instructions run.
    int64_t run(int64_t budget);

    bool thumb() const { return cpsr & 0x20; }
    uint32_t pc() const { return r[15]; }
    void set_pc(uint32_t v) { if (v & 1) { cpsr |= 0x20; r[15] = v & ~1u; } else { cpsr &= ~0x20u; r[15] = v & ~3u; } }

    // memory helpers (also used by the kernel for guest memory access)
    uint8_t* ptr(uint32_t a) const { uint8_t* p = pages[a >> kPageBits]; return p ? p + (a & kPageMask) : nullptr; }
    uint8_t rd8(uint32_t a);
    uint16_t rd16(uint32_t a);
    uint32_t rd32(uint32_t a);
    uint64_t rd64(uint32_t a) { uint64_t lo = rd32(a); return lo | ((uint64_t)rd32(a + 4) << 32); }
    void wr8(uint32_t a, uint8_t v);
    void wr16(uint32_t a, uint16_t v);
    void wr32(uint32_t a, uint32_t v);
    void wr64(uint32_t a, uint64_t v) { wr32(a, (uint32_t)v); wr32(a + 4, (uint32_t)(v >> 32)); }

    // decoded-block cache (arm11_fast.cpp). Call invalidate_code() whenever code memory may have changed.
    void invalidate_code() { code_gen++; }
    bool use_blocks = true;
    uint32_t tr_from[64] = {}, tr_to[64] = {}, tr_i = 0;  // last taken branches (block path)
    ~Arm11();

  private:
    using Handler = void (*)(Arm11&, uint32_t op, uint32_t pc);
    struct DecOp { Handler fn; uint32_t op; };
    static constexpr int kBlockOps = 32, kBlockBits = 14;
    struct Block { uint32_t key = 0xFFFFFFFF, gen = 0, n = 0; DecOp ops[kBlockOps]; };
    Block* blocks = nullptr;
    uint32_t code_gen = 1;
    bool build_block(Block& b, uint32_t key);
    int64_t run_slow(int64_t budget);
    static Handler decode_arm(uint32_t op);
    template <uint32_t K> static void h_dp_imm(Arm11& c, uint32_t op, uint32_t pc);
    template <uint32_t K> static void h_dp_reg(Arm11& c, uint32_t op, uint32_t pc);
    template <uint32_t K> static void h_ls_imm(Arm11& c, uint32_t op, uint32_t pc);
    static void h_branch(Arm11& c, uint32_t op, uint32_t pc);
    static void h_arm(Arm11& c, uint32_t op, uint32_t pc);
    static void h_uncond(Arm11& c, uint32_t op, uint32_t pc);
    static void h_block(Arm11& c, uint32_t op, uint32_t pc);
    static void h_thumb(Arm11& c, uint32_t op, uint32_t pc);

    bool branched = false;
    bool cond(uint32_t c) const;
    void set_nz(uint32_t v) { cpsr = (cpsr & 0x3FFFFFFF) | (v & 0x80000000) | (v == 0 ? 0x40000000 : 0); }
    void set_c(bool c) { cpsr = c ? (cpsr | 0x20000000) : (cpsr & ~0x20000000u); }
    void set_v(bool v) { cpsr = v ? (cpsr | 0x10000000) : (cpsr & ~0x10000000u); }
    bool flag_c() const { return cpsr & 0x20000000; }
    uint32_t shift(uint32_t v, int type, int amount, bool& carry, bool imm);
    uint32_t add(uint32_t a, uint32_t b, uint32_t c, bool s);
    uint32_t sub(uint32_t a, uint32_t b, uint32_t c, bool s);
    void jump(uint32_t addr) { r[15] = addr; branched = true; }
    void bx(uint32_t addr) { set_pc(addr); branched = true; }
    uint32_t reg(int n, uint32_t pcv) const { return n == 15 ? pcv : r[n]; }

    void arm_exec(uint32_t op, uint32_t pc);
    void arm_uncond(uint32_t op, uint32_t pc);
    void arm_data_proc(uint32_t op, uint32_t pc);
    void arm_block(uint32_t op, uint32_t pc);
    void arm_misc(uint32_t op, uint32_t pc);
    void arm_media(uint32_t op, uint32_t pc);
    void arm_extra_ldst(uint32_t op, uint32_t pc);
    void arm_coproc(uint32_t op, uint32_t pc);
    void thumb_exec(uint16_t op, uint32_t pc);
    void vfp_data(uint32_t op);
    void vfp_ldst(uint32_t op, uint32_t pc);
    void vfp_xfer(uint32_t op);
    uint32_t parallel_addsub(uint32_t op, uint32_t a, uint32_t b);
    uint32_t extend_op(uint32_t op, uint32_t rm_val);
};

} // namespace n3ds
