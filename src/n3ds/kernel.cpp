#include <cstdlib>
// Horizon kernel, high-level: memory, threads, synchronization objects, supervisor calls, IPC entry.
// Behaviour follows the 3dbrew.org SVC and memory-management pages.
#include "n3ds.h"
#include "gpu.h"
#include "dsp.h"
#include "loader.h"
#include <algorithm>
#include <cstdarg>
#include <ctime>
#include <sys/mman.h>

namespace n3ds {

static uint64_t ns_to_ticks(int64_t ns) {
    if (ns <= 0) return 0;
    return (uint64_t)((__int128)ns * kTickHz / 1000000000);
}

// ---------------------------------------------------------------- setup

System::System() {
    page_table.assign(1u << 20, nullptr);
    page_pa.assign(1u << 20, 0);
    cpu.pages = page_table.data();
    cpu.host = this;
#ifdef __EMSCRIPTEN__
    fcram = (uint8_t*)calloc(1, kFcramSize);
#else
    fcram = (uint8_t*)mmap(nullptr, kFcramSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
#endif
    vram = (uint8_t*)calloc(1, kVramSize);
    dspram = (uint8_t*)calloc(1, kDspSize);
    config_page = (uint8_t*)calloc(1, 0x1000);
    shared_page = (uint8_t*)calloc(1, 0x1000);
}

System::~System() {
    threads.clear(); handles.clear(); services.clear();
    gpu.reset(); dsp.reset();
    munmap(fcram, kFcramSize);
    free(vram); free(dspram); free(config_page); free(shared_page);
}

void System::log(const char* fmt, ...) {
    char buf[4096];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (on_log) on_log(buf); else fprintf(stderr, "[3ds] %s\n", buf);
}

void System::halt(const std::string& why) {
    if (!stopped) {
        log("STOP: %s", why.c_str());
        stopped = true;
        if (why.find("exited") != std::string::npos) { stop_reason = why; cpu.stop = true; return; }
        auto& c = cpu;
        log("regs r0 %08X r1 %08X r2 %08X r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X", c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[5], c.r[6], c.r[7]);
        log("regs r8 %08X r9 %08X r10 %08X r11 %08X r12 %08X sp %08X lr %08X pc %08X cpsr %08X", c.r[8], c.r[9], c.r[10], c.r[11], c.r[12], c.r[13], c.r[14], c.r[15], c.cpsr);
        for (int i = 0; i < 64; i += 8) {
            uint32_t a = c.r[13] + i * 4, v[8] = {};
            for (int k = 0; k < 8; k++) { uint8_t* g = guest(a + k * 4); if (g) std::memcpy(&v[k], g, 4); }
            log("stack %08X: %08X %08X %08X %08X %08X %08X %08X %08X", a, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        }
        for (uint32_t k = c.tr_i > 64 ? c.tr_i - 64 : 0; k < c.tr_i; k++)
            log("branch %08X -> %08X", c.tr_from[k & 63], c.tr_to[k & 63]);
        if (getenv("KESTREL_3DS_CRASHMEM")) {
            auto rd = [&](uint32_t a, uint32_t& v) { uint8_t* g = guest(a); if (!g) return false; std::memcpy(&v, g, 4); return true; };
            auto line = [&](const char* tag, uint32_t a) {
                uint32_t v[8] = {}; bool any = false;
                for (int k = 0; k < 8; k++) any |= rd(a + k * 4, v[k]);
                if (any) log("mem %s %08X: %08X %08X %08X %08X %08X %08X %08X %08X", tag, a, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
                return any;
            };
            for (int r = 0; r < 15; r++) {
                uint32_t base = c.r[r]; char t[16]; snprintf(t, sizeof t, "r%d", r);
                if (!guest(base & ~3u)) continue;
                for (int i = 0; i < 0x60; i += 8) line(t, (base & ~3u) + i * 4);
                for (int i = 0; i < 16; i++) {      // follow pointers (vtables)
                    uint32_t p; if (!rd((base & ~3u) + i * 4, p) || !guest(p & ~3u)) continue;
                    char t2[24]; snprintf(t2, sizeof t2, "r%d+%X->", r, i * 4);
                    line(t2, p & ~3u); line(t2, (p & ~3u) + 32);
                    uint32_t q; if (rd(p & ~3u, q) && guest(q & ~3u)) { char t3[32]; snprintf(t3, sizeof t3, "r%d+%X->0->", r, i * 4); line(t3, q & ~3u); }
                }
            }
        }
    }
    stopped = true; stop_reason = why; cpu.stop = true;
}

// ---------------------------------------------------------------- memory

uint8_t* System::phys_ptr(uint32_t pa) {
    if (pa >= kFcramPA && pa < kFcramPA + kFcramSize) return fcram + (pa - kFcramPA);
    if (pa >= kVramPA && pa < kVramPA + kVramSize) return vram + (pa - kVramPA);
    if (pa >= kDspPA && pa < kDspPA + kDspSize) return dspram + (pa - kDspPA);
    return nullptr;
}

uint32_t System::virt_to_phys(uint32_t va) {
    uint32_t pa = page_pa[va >> kPageBits];
    return pa ? pa + (va & kPageMask) : 0;
}

void System::map(uint32_t va, uint32_t pa, uint32_t size, uint32_t perm, uint32_t state) {
    cpu.invalidate_code();
    for (uint32_t off = 0; off < size; off += kPageSize) {
        page_table[(va + off) >> kPageBits] = phys_ptr(pa + off);
        page_pa[(va + off) >> kPageBits] = pa + off;
    }
    vmas.push_back({va, size, perm, state});
}

void System::map_host(uint32_t va, uint8_t* host, uint32_t size, uint32_t perm, uint32_t state) {
    cpu.invalidate_code();
    for (uint32_t off = 0; off < size; off += kPageSize) {
        page_table[(va + off) >> kPageBits] = host + off;
        page_pa[(va + off) >> kPageBits] = 0;
    }
    vmas.push_back({va, size, perm, state});
}

void System::unmap(uint32_t va, uint32_t size) {
    cpu.invalidate_code();
    for (uint32_t off = 0; off < size; off += kPageSize) { page_table[(va + off) >> kPageBits] = nullptr; page_pa[(va + off) >> kPageBits] = 0; }
    // trim VMA records
    std::vector<VMA> out;
    uint32_t end = va + size;
    for (auto& v : vmas) {
        uint32_t vend = v.base + v.size;
        if (vend <= va || v.base >= end) { out.push_back(v); continue; }
        if (v.base < va) out.push_back({v.base, va - v.base, v.perm, v.state});
        if (vend > end) out.push_back({end, vend - end, v.perm, v.state});
    }
    vmas.swap(out);
}

// First-fit allocator over the FCRAM application region (page granular, physically contiguous blocks).
uint32_t System::alloc_fcram(uint32_t size, bool from_top) {
    size = (size + kPageMask) & ~kPageMask;
    if (from_top) {
        for (auto it = fcram_free.rbegin(); it != fcram_free.rend(); ++it) {
            if (it->second >= size) {
                uint32_t pa = it->first + it->second - size;
                it->second -= size;
                if (!it->second) fcram_free.erase(std::next(it).base());
                std::memset(phys_ptr(pa), 0, size);
                return pa;
            }
        }
    } else {
        for (auto it = fcram_free.begin(); it != fcram_free.end(); ++it) {
            if (it->second >= size) {
                uint32_t pa = it->first;
                it->first += size; it->second -= size;
                if (!it->second) fcram_free.erase(it);
                std::memset(phys_ptr(pa), 0, size);
                return pa;
            }
        }
    }
    return 0;
}

void System::free_fcram(uint32_t pa, uint32_t size) {
    size = (size + kPageMask) & ~kPageMask;
    fcram_free.push_back({pa, size});
    std::sort(fcram_free.begin(), fcram_free.end());
    std::vector<std::pair<uint32_t, uint32_t>> merged;
    for (auto& b : fcram_free) {
        if (!merged.empty() && merged.back().first + merged.back().second == b.first) merged.back().second += b.second;
        else merged.push_back(b);
    }
    fcram_free.swap(merged);
}

uint32_t System::app_mem_used() {
    uint32_t free_total = 0;
    for (auto& b : fcram_free) free_total += b.second;
    return fcram_app_size - free_total;
}

std::string System::read_cstr(uint32_t va, size_t max) {
    std::string s;
    for (size_t i = 0; i < max; i++) { uint8_t* p = guest(va + i); if (!p || !*p) break; s += (char)*p; }
    return s;
}

void System::read_block(uint32_t va, void* dst, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    while (n) {
        uint32_t chunk = std::min<size_t>(n, kPageSize - (va & kPageMask));
        uint8_t* p = guest(va);
        if (p) std::memcpy(d, p, chunk); else std::memset(d, 0, chunk);
        d += chunk; va += chunk; n -= chunk;
    }
}

void System::write_block(uint32_t va, const void* src, size_t n) {
    const uint8_t* s = (const uint8_t*)src;
    while (n) {
        uint32_t chunk = std::min<size_t>(n, kPageSize - (va & kPageMask));
        uint8_t* p = guest(va);
        if (p) std::memcpy(p, s, chunk);
        s += chunk; va += chunk; n -= chunk;
    }
}

bool System::slow_read(uint32_t, uint32_t&, int) { return false; }
bool System::slow_write(uint32_t, uint32_t, int) { return false; }

void System::fault(Arm11& c, uint32_t addr, bool write) {
    char buf[200];
    snprintf(buf, sizeof buf, "unmapped %s at %08X (pc %08X lr %08X thread %u)", write ? "write" : "read", addr, c.r[15], c.r[14], cur ? cur->id : 0);
    halt(buf);
}

void System::undefined(Arm11& c, uint32_t op) {
    char buf[200];
    snprintf(buf, sizeof buf, "undefined instruction %08X at %08X (%s) lr %08X", op, c.r[15], c.thumb() ? "thumb" : "arm", c.r[14]);
    halt(buf);
}

// ---------------------------------------------------------------- handles

uint32_t System::add_handle(KRef o) {
    uint32_t h = next_handle;
    next_handle += 1;
    if (next_handle >= 0xFFFF0000) next_handle = 0x10;
    // Horizon handles look like (index | (counter << 15)); games only treat them as opaque values.
    h = (h & 0x7FFF) | ((h >> 15) << 15) | 0x00010000;
    while (handles.count(h)) h++;
    handles[h] = std::move(o);
    return h;
}

KRef System::get_handle(uint32_t h) {
    if (h == 0xFFFF8000) { // pseudo-handle: the current thread
        for (auto& t : threads) if (t.get() == cur) return t;
        return nullptr;
    }
    if (h == 0xFFFF8001) { // pseudo-handle: the current process
        static KRef process = std::make_shared<KObject>(KType::Process);
        return process;
    }
    auto it = handles.find(h);
    return it == handles.end() ? nullptr : it->second;
}

std::shared_ptr<KEvent> System::make_event(ResetType rt, const std::string& name) {
    auto e = std::make_shared<KEvent>(); e->reset = rt; e->name = name; return e;
}

// ---------------------------------------------------------------- threads

std::shared_ptr<Thread> System::create_thread(uint32_t entry, uint32_t arg, uint32_t stack_top, int32_t prio, int32_t proc) {
    auto t = std::make_shared<Thread>();
    t->id = next_thread_id++;
    t->priority = prio; t->processor = proc;
    t->ctx.r[0] = arg;
    t->ctx.r[13] = stack_top & ~7u;
    t->ctx.r[15] = entry & ~1u;
    t->ctx.cpsr = 0x10 | ((entry & 1) ? 0x20 : 0);
    t->stack_top = stack_top;
    if (!free_tls.empty()) { t->tls = free_tls.back(); free_tls.pop_back(); }
    else { t->tls = tls_next; tls_next += 0x200; }
    std::memset(guest(t->tls), 0, 0x200);
    t->ctx.tls = t->tls;
    t->status = TStatus::Ready;
    t->ready_seq = ++ready_counter;
    threads.push_back(t);
    need_resched = true;
    return t;
}

void System::set_reg(Thread* t, int i, uint32_t v) {
    if (t == cur) cpu.r[i] = v; else t->ctx.r[i] = v;
}

void System::make_ready(Thread* t) {
    t->status = TStatus::Ready;
    t->ready_seq = ++ready_counter;
    need_resched = true;
    cpu.stop = true;
}

// Detach the thread from everything it waits on and make it ready with the given result.
void System::wake(Thread* t, uint32_t result, int index) {
    for (auto& o : t->wait_objs) {
        auto& w = o->waiters;
        w.erase(std::remove(w.begin(), w.end(), t), w.end());
    }
    t->wait_objs.clear();
    t->wake_at = UINT64_MAX;
    set_reg(t, 0, result);
    if (index >= 0 && t->wait_set_output) set_reg(t, 1, (uint32_t)index);
    make_ready(t);
}

void KMutex::acquire(Thread* t) {
    if (owner != t) { owner = t; t->held_mutexes.push_back(this); }
    lock_count++;
}

bool System::try_acquire_wait(Thread* t) {
    if (t->wait_all) {
        for (auto& o : t->wait_objs) if (o->should_wait(t)) return false;
        for (auto& o : t->wait_objs) o->acquire(t);
        wake(t, RES_OK, -1);
        return true;
    }
    for (size_t i = 0; i < t->wait_objs.size(); i++) {
        KRef o = t->wait_objs[i];
        if (!o->should_wait(t)) {
            o->acquire(t);
            wake(t, RES_OK, (int)i);
            return true;
        }
    }
    return false;
}

void System::signal(KObject* o) {
    // wake waiters in priority order while the object stays available
    while (true) {
        std::vector<Thread*> w = o->waiters;
        std::stable_sort(w.begin(), w.end(), [](Thread* a, Thread* b) { return a->priority < b->priority; });
        bool any = false;
        for (Thread* t : w) {
            if (o->should_wait(t)) break;
            if (try_acquire_wait(t)) { any = true; break; }
        }
        if (!any) break;
    }
    if (o->type == KType::Event) { auto* e = (KEvent*)o; if (e->reset == ResetType::Pulse) e->signaled = false; }
    if (o->type == KType::Timer) { auto* e = (KTimer*)o; if (e->reset == ResetType::Pulse) e->signaled = false; }
}

void System::release_mutex(KMutex* m, Thread* by) {
    (void)by;
    if (m->lock_count > 0) m->lock_count--;
    if (m->lock_count == 0) {
        if (m->owner) { auto& h = m->owner->held_mutexes; h.erase(std::remove(h.begin(), h.end(), m), h.end()); }
        m->owner = nullptr;
        signal(m);
    }
}

void System::exit_thread(Thread* t) {
    t->status = TStatus::Dead;
    for (auto& o : t->wait_objs) { auto& w = o->waiters; w.erase(std::remove(w.begin(), w.end(), t), w.end()); }
    t->wait_objs.clear();
    auto held = t->held_mutexes;
    for (KMutex* m : held) { m->lock_count = 1; release_mutex(m, t); }
    free_tls.push_back(t->tls);
    signal(t);
    need_resched = true; cpu.stop = true;
}

void System::switch_to(Thread* t) {
    if (cur == t) return;
    if (cur) cpu.save_context(cur->ctx);
    cur = t;
    if (t) cpu.load_context(t->ctx);
}

void System::reschedule() {
    need_resched = false;
    Thread* best = nullptr;
    for (auto& tp : threads) {
        Thread* t = tp.get();
        if (t->status != TStatus::Ready) continue;
        if (!best || t->priority < best->priority || (t->priority == best->priority && t->ready_seq < best->ready_seq)) best = t;
    }
    switch_to(best);
}

void System::block_current(TStatus st, uint64_t timeout_ticks) {
    cur->status = st;
    cur->wake_at = timeout_ticks == UINT64_MAX ? UINT64_MAX : ticks + timeout_ticks;
    need_resched = true;
    cpu.stop = true;
}

uint64_t System::next_wake_time() {
    uint64_t t = UINT64_MAX;
    for (auto& th : threads) if (th->status != TStatus::Ready && th->status != TStatus::Dead && th->wake_at < t) t = th->wake_at;
    for (KTimer* tm : timers) if (tm->armed && tm->fire_at < t) t = tm->fire_at;
    for (auto& ev : timed_events) if (ev.first < t) t = ev.first;
    return t;
}

void System::process_time() {
    for (auto& th : threads) {
        Thread* t = th.get();
        if (t->status == TStatus::Dead || t->status == TStatus::Ready) continue;
        if (t->wake_at <= ticks) {
            if (t->status == TStatus::WaitSleep) { t->wake_at = UINT64_MAX; set_reg(t, 0, RES_OK); make_ready(t); }
            else {
                if (t->status == TStatus::WaitArb) arb_waiters.erase(std::remove(arb_waiters.begin(), arb_waiters.end(), t), arb_waiters.end());
                wake(t, RES_TIMEOUT, -1);
            }
        }
    }
    for (KTimer* tm : timers) {
        if (tm->armed && tm->fire_at <= ticks) {
            tm->signaled = true;
            if (tm->interval > 0) tm->fire_at += ns_to_ticks(tm->interval) ? ns_to_ticks(tm->interval) : 1; else tm->armed = false;
            signal(tm);
        }
    }
    // generic timed callbacks (GPU completion, DSP, etc.)
    while (!timed_events.empty()) {
        auto it = std::min_element(timed_events.begin(), timed_events.end(), [](auto& a, auto& b) { return a.first < b.first; });
        if (it->first > ticks) break;
        auto fn = it->second;
        timed_events.erase(it);
        fn();
    }
}

void System::after(uint64_t delay, std::function<void()> fn) { timed_events.push_back({ticks + delay, std::move(fn)}); }

// ---------------------------------------------------------------- frame loop

bool System::run_frame() {
    if (stopped) return false;
    uint64_t target = next_vblank;
    while (ticks < target && !stopped) {
        if (need_resched || !cur || cur->status != TStatus::Ready) reschedule();
        uint64_t limit = std::min(target, next_wake_time());
        if (!cur) { // everyone waits: skip ahead
            ticks = std::max(ticks, std::min(limit, target));
            process_time();
            continue;
        }
        int64_t budget = (int64_t)std::min<uint64_t>(limit > ticks ? limit - ticks : 1, 20000);
        int64_t n = cpu.run(budget);
        ticks += (uint64_t)n * tick_scale;
        process_time();
    }
    if (stopped) return false;
    next_vblank += kFrameTicks;
    frame_count++;
    update_shared_page();
    on_vblank();
    return true;
}

// ---------------------------------------------------------------- SVCs

void System::svc(Arm11& c, uint32_t num) {
    uint32_t* r = c.r;
    svc_count[num & 0xFF]++;
    switch (num) {
    case 0x01: { // ControlMemory
        uint32_t op = r[0], a0 = r[1], a1 = r[2], size = r[3], perm = r[4];
        uint32_t kind = op & 0xFF;
        bool linear = op & 0x10000;
        size = (size + kPageMask) & ~kPageMask;
        if (kind == 3) { // COMMIT
            if (linear) {
                uint32_t pa = alloc_fcram(size, false);
                if (!pa) { r[0] = 0xD86007F3; return; }
                uint32_t va = linear_base_va + (pa - kFcramPA);
                map(va, pa, size, perm, 0x0B);
                linear_used += size;
                r[0] = RES_OK; r[1] = va; return;
            }
            // regular heap: allocate pages from the top of the region (any physical placement is fine)
            uint32_t pa = alloc_fcram(size, true);
            if (!pa) { r[0] = 0xD86007F3; return; }
            map(a0, pa, size, perm, 0x05);
            heap_used += size;
            r[0] = RES_OK; r[1] = a0; return;
        }
        if (kind == 1) { // FREE
            for (uint32_t off = 0; off < size; off += kPageSize) {
                uint32_t pa = page_pa[(a0 + off) >> kPageBits];
                if (pa) free_fcram(pa, kPageSize);
            }
            unmap(a0, size);
            if (a0 >= 0x14000000 && a0 < 0x1C000000) linear_used -= std::min(linear_used, size);
            else if (a0 >= 0x30000000 && a0 < 0x40000000) linear_used -= std::min(linear_used, size);
            else heap_used -= std::min(heap_used, size);
            r[0] = RES_OK; r[1] = a0; return;
        }
        if (kind == 4) { // MAP (alias a1 at a0)
            for (uint32_t off = 0; off < size; off += kPageSize) {
                page_table[(a0 + off) >> kPageBits] = page_table[(a1 + off) >> kPageBits];
                page_pa[(a0 + off) >> kPageBits] = page_pa[(a1 + off) >> kPageBits];
            }
            vmas.push_back({a0, size, perm, 0x06});
            r[0] = RES_OK; r[1] = a0; return;
        }
        if (kind == 5) { unmap(a0, size); r[0] = RES_OK; r[1] = a0; return; } // UNMAP alias
        if (kind == 6) { r[0] = RES_OK; r[1] = a0; return; }                  // PROTECT
        log("ControlMemory op %X unsupported", op);
        r[0] = RES_NOT_IMPLEMENTED; return;
    }
    case 0x02: { // QueryMemory
        uint32_t a = r[2];
        uint32_t base = a & ~kPageMask, size = kPageSize, perm = 0, state = 0;
        bool found = false;
        for (auto& v : vmas) if (a >= v.base && a < v.base + v.size) { base = v.base; size = v.size; perm = v.perm; state = v.state; found = true; break; }
        if (!found) {
            // free region: extend to neighbouring mappings
            uint32_t lo = 0, hi = 0xFFFFF000;
            for (auto& v : vmas) { if (v.base + v.size <= a && v.base + v.size > lo) lo = v.base + v.size; if (v.base > a && v.base < hi) hi = v.base; }
            base = lo; size = hi - lo;
        }
        r[0] = RES_OK; r[1] = base; r[2] = size; r[3] = perm; r[4] = state; r[5] = 0;
        return;
    }
    case 0x03: halt("game exited (ExitProcess)"); return;
    case 0x04: r[0] = RES_OK; return; // GetProcessAffinityMask
    case 0x05: case 0x07: r[0] = RES_OK; return;
    case 0x06: r[0] = RES_OK; r[1] = 0; return;
    case 0x08: { // CreateThread
        int32_t prio = (int32_t)r[0]; uint32_t entry = r[1], arg = r[2], stack = r[3]; int32_t proc = (int32_t)r[4];
        if (prio < 0 || prio > 0x3F) { r[0] = 0xE0E01BFD; return; }
        auto t = create_thread(entry, arg, stack, prio, proc);
        t->name = "thread" + std::to_string(t->id);
        r[1] = add_handle(t);
        r[0] = RES_OK;
        if (verbose) log("CreateThread %u entry %08X prio %X proc %d stack %08X", t->id, entry, prio, proc, stack);
        cpu.stop = true; // a higher-priority thread may need to run now
        return;
    }
    case 0x09: exit_thread(cur); return; // ExitThread
    case 0x0A: { // SleepThread
        int64_t ns = (int64_t)(((uint64_t)r[1] << 32) | r[0]);
        if (ns <= 0) { // yield to equal priority threads
            cur->ready_seq = ++ready_counter; need_resched = true; c.stop = true;
            return;
        }
        set_reg(cur, 0, RES_OK);
        block_current(TStatus::WaitSleep, ns_to_ticks(ns));
        return;
    }
    case 0x0B: { auto t = get_as<Thread>(r[1], KType::Thread); if (!t) { r[0] = RES_INVALID_HANDLE; return; } r[0] = RES_OK; r[1] = (uint32_t)t->priority; return; }
    case 0x0C: { auto t = get_as<Thread>(r[0], KType::Thread); if (!t) { r[0] = RES_INVALID_HANDLE; return; } t->priority = (int32_t)r[1]; r[0] = RES_OK; need_resched = true; c.stop = true; return; }
    case 0x0D: case 0x0E: case 0x10: r[0] = RES_OK; return;
    case 0x0F: r[0] = RES_OK; r[1] = 0; return;
    case 0x11: r[0] = cur ? (uint32_t)std::max(0, cur->processor) : 0; return; // GetProcessorID
    case 0x13: { // CreateMutex
        auto m = std::make_shared<KMutex>();
        if (r[1]) { m->owner = cur; m->lock_count = 1; cur->held_mutexes.push_back(m.get()); }
        r[1] = add_handle(m); r[0] = RES_OK; return;
    }
    case 0x14: { auto m = get_as<KMutex>(r[0], KType::Mutex); if (!m) { r[0] = RES_INVALID_HANDLE; return; } r[0] = RES_OK; release_mutex(m.get(), cur); return; }
    case 0x15: { // CreateSemaphore
        auto s = std::make_shared<KSemaphore>(); s->count = (int32_t)r[1]; s->max = (int32_t)r[2];
        r[1] = add_handle(s); r[0] = RES_OK; return;
    }
    case 0x16: { // ReleaseSemaphore
        auto s = get_as<KSemaphore>(r[1], KType::Semaphore); if (!s) { r[0] = RES_INVALID_HANDLE; return; }
        int32_t prev = s->count;
        if (s->count + (int32_t)r[2] > s->max) { r[0] = 0xD8E007FD; return; }
        s->count += (int32_t)r[2];
        r[0] = RES_OK; r[1] = (uint32_t)prev;
        signal(s.get());
        return;
    }
    case 0x17: { auto e = make_event((ResetType)r[1], "event"); r[1] = add_handle(e); r[0] = RES_OK; return; }
    case 0x18: { auto e = get_as<KEvent>(r[0], KType::Event); if (!e) { r[0] = RES_INVALID_HANDLE; return; } r[0] = RES_OK; e->signaled = true; signal(e.get()); return; }
    case 0x19: { auto e = get_as<KEvent>(r[0], KType::Event); if (!e) { r[0] = RES_INVALID_HANDLE; return; } e->signaled = false; r[0] = RES_OK; return; }
    case 0x1A: { // CreateTimer
        auto t = std::make_shared<KTimer>(); t->reset = (ResetType)r[1];
        timers.push_back(t.get());
        r[1] = add_handle(t); r[0] = RES_OK; return;
    }
    case 0x1B: { // SetTimer
        auto t = get_as<KTimer>(r[0], KType::Timer); if (!t) { r[0] = RES_INVALID_HANDLE; return; }
        int64_t initial = (int64_t)(((uint64_t)r[3] << 32) | r[2]);
        int64_t interval = (int64_t)(((uint64_t)r[4] << 32) | r[1]);
        t->initial = initial; t->interval = interval; t->armed = true;
        t->fire_at = ticks + ns_to_ticks(initial);
        r[0] = RES_OK; return;
    }
    case 0x1C: { auto t = get_as<KTimer>(r[0], KType::Timer); if (t) t->armed = false; r[0] = t ? RES_OK : RES_INVALID_HANDLE; return; }
    case 0x1D: { auto t = get_as<KTimer>(r[0], KType::Timer); if (t) t->signaled = false; r[0] = t ? RES_OK : RES_INVALID_HANDLE; return; }
    case 0x1E: { // CreateMemoryBlock(other_perm r0, addr r1, size r2, my_perm r3)
        auto m = std::make_shared<KSharedMem>();
        m->size = (r[2] + kPageMask) & ~kPageMask; m->perm = r[3]; m->other_perm = r[0];
        if (r[1]) { m->vaddr = r[1]; m->paddr = virt_to_phys(r[1]); }
        else { m->paddr = alloc_fcram(m->size, true); }
        m->name = "memblock";
        r[1] = add_handle(m); r[0] = RES_OK; return;
    }
    case 0x1F: { // MapMemoryBlock(handle r0, addr r1, my_perm r2, other_perm r3)
        auto m = get_as<KSharedMem>(r[0], KType::SharedMem); if (!m) { r[0] = RES_INVALID_HANDLE; return; }
        uint32_t va = r[1];
        if (!va) { va = shared_mem_next; shared_mem_next += m->size; }
        if (m->host) map_host(va, m->host, m->size, r[2], 0x06); else map(va, m->paddr, m->size, r[2], 0x06);
        m->vaddr = va;
        if (verbose) log("MapMemoryBlock %s at %08X size %X", m->name.c_str(), va, m->size);
        r[0] = RES_OK; return;
    }
    case 0x20: { auto m = get_as<KSharedMem>(r[0], KType::SharedMem); if (!m) { r[0] = RES_INVALID_HANDLE; return; } unmap(r[1], m->size); r[0] = RES_OK; return; }
    case 0x21: { auto a = std::make_shared<KArbiter>(); r[1] = add_handle(a); r[0] = RES_OK; return; }
    case 0x22: { // ArbitrateAddress(arbiter r0, addr r1, type r2, value r3, timeout r4:r5)
        uint32_t addr = r[1], type = r[2]; int32_t value = (int32_t)r[3];
        int64_t ns = (int64_t)(((uint64_t)r[5] << 32) | r[4]);
        r[0] = RES_OK;
        if (type == 0) { // signal
            std::vector<Thread*> w;
            for (Thread* t : arb_waiters) if (t->arb_addr == addr) w.push_back(t);
            std::stable_sort(w.begin(), w.end(), [](Thread* a, Thread* b) { return a->priority < b->priority; });
            int n = value < 0 ? (int)w.size() : std::min<int>(value, (int)w.size());
            for (int i = 0; i < n; i++) {
                arb_waiters.erase(std::remove(arb_waiters.begin(), arb_waiters.end(), w[i]), arb_waiters.end());
                w[i]->wake_at = UINT64_MAX; set_reg(w[i], 0, RES_OK); make_ready(w[i]);
            }
            return;
        }
        int32_t mem = (int32_t)c.rd32(addr);
        if (mem < value) {
            if (type == 2 || type == 4) c.wr32(addr, (uint32_t)(mem - 1));
            cur->arb_addr = addr;
            arb_waiters.push_back(cur);
            block_current(TStatus::WaitArb, (type >= 3) ? ns_to_ticks(ns) : UINT64_MAX);
            if (type >= 3) set_reg(cur, 0, RES_TIMEOUT);
        }
        return;
    }
    case 0x23: { // CloseHandle
        auto it = handles.find(r[0]);
        if (it != handles.end()) {
            if (it->second->type == KType::Timer && it->second.use_count() == 1) timers.erase(std::remove(timers.begin(), timers.end(), (KTimer*)it->second.get()), timers.end());
            if (it->second->type == KType::ClientSession) {
                auto s = std::static_pointer_cast<KClientSession>(it->second);
                if (s->service && s.use_count() == 1) s->service->close(s->session_id);
            }
            handles.erase(it);
        }
        r[0] = RES_OK; return;
    }
    case 0x24: { // WaitSynchronization1(handle r0, timeout r2:r3)
        KRef o = get_handle(r[0]);
        int64_t ns = (int64_t)(((uint64_t)r[3] << 32) | r[2]);
        if (!o) { r[0] = RES_INVALID_HANDLE; return; }
        if (!o->should_wait(cur)) { o->acquire(cur); r[0] = RES_OK; return; }
        if (ns == 0) { r[0] = RES_TIMEOUT; return; }
        cur->wait_objs = {o}; cur->wait_all = false; cur->wait_set_output = false;
        o->waiters.push_back(cur);
        block_current(TStatus::WaitSync, ns < 0 ? UINT64_MAX : ns_to_ticks(ns));
        return;
    }
    case 0x25: { // WaitSynchronizationN(handles r1, count r2, all r3, timeout r0:r4)
        int64_t ns = (int64_t)(((uint64_t)r[4] << 32) | r[0]);
        uint32_t hp = r[1]; int n = (int)r[2]; bool all = r[3];
        std::vector<KRef> objs;
        for (int i = 0; i < n; i++) { KRef o = get_handle(c.rd32(hp + 4 * i)); if (!o) { r[0] = RES_INVALID_HANDLE; return; } objs.push_back(o); }
        if (all) {
            bool ready = true;
            for (auto& o : objs) if (o->should_wait(cur)) ready = false;
            if (ready) { for (auto& o : objs) o->acquire(cur); r[0] = RES_OK; r[1] = 0; return; }
        } else {
            for (int i = 0; i < n; i++) if (!objs[i]->should_wait(cur)) { objs[i]->acquire(cur); r[0] = RES_OK; r[1] = (uint32_t)i; return; }
        }
        if (ns == 0 || n == 0) { r[0] = RES_TIMEOUT; r[1] = 0xFFFFFFFF; return; }
        cur->wait_objs = objs; cur->wait_all = all; cur->wait_set_output = true;
        for (auto& o : objs) o->waiters.push_back(cur);
        r[1] = 0xFFFFFFFF;
        block_current(TStatus::WaitSync, ns < 0 ? UINT64_MAX : ns_to_ticks(ns));
        return;
    }
    case 0x27: { KRef o = get_handle(r[1]); if (!o) { r[0] = RES_INVALID_HANDLE; return; } r[1] = add_handle(o); r[0] = RES_OK; return; }
    case 0x28: { r[0] = (uint32_t)ticks; r[1] = (uint32_t)(ticks >> 32); return; }
    case 0x29: { r[0] = RES_OK; r[1] = r[2] = 0; return; } // GetHandleInfo
    case 0x2A: { // GetSystemInfo(type r1, param r2)
        uint64_t v = 0;
        if (r[1] == 0) { // memory usage by region: 1 application, 2 system, 3 base
            if (r[2] == 1) v = app_mem_used(); else if (r[2] == 2) v = 0x02C00000; else if (r[2] == 3) v = 0x01400000; else v = app_mem_used();
        } else if (r[1] == 2) v = 0; // kernel allocated pages
        else if (r[1] == 26) v = 5;  // number of processes created by kernel
        r[0] = RES_OK; r[1] = (uint32_t)v; r[2] = (uint32_t)(v >> 32); return;
    }
    case 0x2B: { // GetProcessInfo(process r1, type r2)
        uint64_t v = 0;
        switch (r[2]) {
        case 0: case 2: v = app_mem_used(); break; // used memory
        case 20: v = kFcramPA - linear_base_va; break; // linear address -> physical offset (pa = va + v)
        case 22: case 23: case 24: case 25: v = 0; break;
        default: v = 0; break;
        }
        r[0] = RES_OK; r[1] = (uint32_t)v; r[2] = (uint32_t)(v >> 32); return;
    }
    case 0x2C: r[0] = RES_OK; r[1] = r[2] = 0; return; // GetThreadInfo
    case 0x2D: { // ConnectToPort(name r1)
        std::string port = read_cstr(r[1], 12);
        if (port == "srv:" || port == "err:f") {
            auto it = services.find(port);
            if (it == services.end()) { r[0] = RES_NOT_FOUND; return; }
            auto s = std::make_shared<KClientSession>(); s->service = it->second; s->session_id = next_session_id++;
            r[1] = add_handle(s); r[0] = RES_OK; return;
        }
        log("ConnectToPort '%s' unknown", port.c_str());
        r[0] = 0xD88007FA; return;
    }
    case 0x32: { // SendSyncRequest(session r0)
        auto s = get_as<KClientSession>(r[0], KType::ClientSession);
        if (!s) { r[0] = RES_INVALID_HANDLE; return; }
        uint32_t* cmd = cmdbuf(*cur);
        s->service->last_cmd = cmd[0];
        if (ipc_log) log("IPC %s cmd %08X (thread %u)", s->service->name.c_str(), cmd[0], cur->id);
        r[0] = RES_OK;
        Thread* t = cur;
        if (!s->service->handle(*t, cmd, s->session_id)) { // deferred reply
            set_reg(t, 0, RES_OK);
            block_current(TStatus::WaitIPC, UINT64_MAX);
        }
        return;
    }
    case 0x35: r[0] = RES_OK; r[1] = 0x28; return;              // GetProcessId (first application pid on retail is ~0x28)
    case 0x36: r[0] = RES_OK; r[1] = 0x28; return;
    case 0x37: { // GetThreadId
        auto t = get_as<Thread>(r[1], KType::Thread);
        r[0] = RES_OK; r[1] = t ? t->id : (cur ? cur->id : 0); return;
    }
    case 0x38: { auto rl = std::make_shared<KObject>(KType::ResourceLimit); r[1] = add_handle(rl); r[0] = RES_OK; return; }
    case 0x39: case 0x3A: { // GetResourceLimitLimitValues / CurrentValues(values r0, reslimit r1, names r2, count r3)
        for (uint32_t i = 0; i < r[3]; i++) {
            uint32_t name = c.rd32(r[2] + 4 * i);
            uint64_t v = 0;
            bool limit = num == 0x39;
            switch (name) {
            case 0: v = limit ? 0x18 : 0x18; break;                        // priority
            case 1: v = limit ? fcram_app_size : app_mem_used(); break;   // commit
            case 2: v = limit ? 32 : threads.size(); break;               // threads
            case 3: v = limit ? 32 : 0; break;                            // events
            case 4: v = limit ? 32 : 0; break; case 5: v = limit ? 8 : 0; break;
            case 6: v = limit ? 8 : 0; break; case 7: v = limit ? 16 : 0; break; case 8: v = limit ? 2 : 0; break;
            case 9: v = limit ? 0x2710 : 0; break;                         // cpu time
            default: v = 0; break;
            }
            c.wr64(r[0] + 8 * i, v);
        }
        r[0] = RES_OK; return;
    }
    case 0x3C: { // Break
        char buf[100]; snprintf(buf, sizeof buf, "game called Break(%u) at lr %08X", r[0], r[14]);
        halt(buf); return;
    }
    case 0x3D: { // OutputDebugString
        std::string s(r[1] > 4096 ? 4096 : r[1], '\0'); read_block(r[0], s.data(), s.size());
        log("debug: %s", s.c_str());
        r[0] = RES_OK; return;
    }
    case 0x3E: r[0] = RES_OK; return; // ControlPerformanceCounter
    case 0x53: case 0x54: case 0x52: case 0x55: r[0] = RES_OK; return; // cache maintenance / process memory ops
    case 0xFF: r[0] = RES_OK; return;
    default: {
        log("unimplemented SVC %02X at %08X", num, c.r[15]);
        r[0] = RES_NOT_IMPLEMENTED;
        return;
    }
    }
}

// ---------------------------------------------------------------- IPC

uint32_t System::connect_service(const std::string& name) {
    auto it = services.find(name);
    if (it == services.end()) return 0;
    auto s = std::make_shared<KClientSession>(); s->service = it->second; s->session_id = next_session_id++;
    s->name = name;
    it->second->open(s->session_id);
    return add_handle(s);
}

void System::ipc_reply(Thread* t) {
    if (t->status == TStatus::WaitIPC) { t->status = TStatus::Ready; t->ready_seq = ++ready_counter; need_resched = true; cpu.stop = true; }
}

// ---------------------------------------------------------------- shared pages

void System::update_shared_page() {
    // shared page: date/time at 0x20 (two slots, ms since 1900 + update tick)
    int64_t now = rtc_epoch_override >= 0 ? rtc_epoch_override + (int64_t)(ticks / kTickHz) : (int64_t)time(nullptr);
    // local time: the 3DS clock is a local clock
    struct tm lt; time_t tt = (time_t)now; localtime_r(&tt, &lt);
    int64_t local = now + lt.tm_gmtoff;
    uint64_t ms1900 = (uint64_t)(local + 2208988800LL) * 1000 + (rtc_epoch_override >= 0 ? (ticks % kTickHz) * 1000 / kTickHz : 0);
    uint32_t idx = (shared_page[0] + 1) & 1;
    uint8_t* slot = shared_page + 0x20 + idx * 0x20;
    std::memcpy(slot + 0, &ms1900, 8);
    std::memcpy(slot + 8, &ticks, 8);
    uint64_t hz = kTickHz; std::memcpy(slot + 0x10, &hz, 8);
    uint64_t drift = 0; std::memcpy(slot + 0x18, &drift, 8);
    shared_page[0] = (uint8_t)idx;  // date_time_counter
    shared_page[4] = 1;             // running hw: product
    shared_page[0x60 + 0] = 0;      // wifi
}

} // namespace n3ds
