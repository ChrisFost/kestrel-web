// Nintendo 3DS system for Kestrel. High-level emulation: the game's ARM11 code runs on the interpreter in
// arm11.cpp; the Horizon kernel and the system services are written in C++ from 3dbrew.org descriptions.
#pragma once
#include "arm11.h"
#include <array>
#include <cstring>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace n3ds {

constexpr int kTopW = 400, kBotW = 320, kScreenH = 240;
constexpr uint64_t kTickHz = 268111856;           // ARM11 clock
constexpr uint64_t kFrameTicks = 4481136;          // one 59.83 Hz frame

// physical memory map
constexpr uint32_t kVramPA = 0x18000000, kVramSize = 0x00600000;
constexpr uint32_t kDspPA = 0x1FF00000, kDspSize = 0x00080000;
constexpr uint32_t kFcramPA = 0x20000000, kFcramSize = 0x10000000; // 256 MB (New 3DS size; old 3DS uses the first 128)

// result codes
constexpr uint32_t RES_OK = 0;
constexpr uint32_t RES_TIMEOUT = 0x09401BFE;
constexpr uint32_t RES_NOT_FOUND = 0xC8804478;
constexpr uint32_t RES_INVALID_HANDLE = 0xD8E007F7;
constexpr uint32_t RES_NOT_IMPLEMENTED = 0xE0E01BF4;
constexpr uint32_t RES_FS_NOT_FOUND = 0xC8804464;
constexpr uint32_t RES_FS_NOT_FORMATTED = 0xC8A04554;

enum Key : uint32_t {
    KeyA = 1 << 0, KeyB = 1 << 1, KeySelect = 1 << 2, KeyStart = 1 << 3, KeyRight = 1 << 4, KeyLeft = 1 << 5,
    KeyUp = 1 << 6, KeyDown = 1 << 7, KeyR = 1 << 8, KeyL = 1 << 9, KeyX = 1 << 10, KeyY = 1 << 11,
    KeyZL = 1 << 14, KeyZR = 1 << 15, KeyTouch = 1 << 20,
    KeyCRight = 1 << 28, KeyCLeft = 1 << 29, KeyCUp = 1 << 30, KeyCDown = 1u << 31,
};

class System;
struct Thread;

// ---------------------------------------------------------------- kernel objects
enum class KType { Event, Mutex, Semaphore, Timer, Thread, Process, Arbiter, SharedMem, ClientSession, ServerSession, ClientPort, ServerPort, ResourceLimit, CodeSet };

struct KObject {
    KType type;
    std::string name;
    explicit KObject(KType t) : type(t) {}
    virtual ~KObject() = default;
    virtual bool waitable() const { return false; }
    virtual bool should_wait(const Thread*) const { return true; }
    virtual void acquire(Thread*) {}
    std::vector<Thread*> waiters;
};
using KRef = std::shared_ptr<KObject>;

enum class ResetType { OneShot = 0, Sticky = 1, Pulse = 2 };

struct KEvent : KObject {
    bool signaled = false; ResetType reset = ResetType::OneShot;
    KEvent() : KObject(KType::Event) {}
    bool waitable() const override { return true; }
    bool should_wait(const Thread*) const override { return !signaled; }
    void acquire(Thread*) override { if (reset == ResetType::OneShot) signaled = false; }
};

struct KMutex : KObject {
    Thread* owner = nullptr; int lock_count = 0;
    KMutex() : KObject(KType::Mutex) {}
    bool waitable() const override { return true; }
    bool should_wait(const Thread* t) const override { return owner && owner != t; }
    void acquire(Thread* t) override;
};

struct KSemaphore : KObject {
    int32_t count = 0, max = 0;
    KSemaphore() : KObject(KType::Semaphore) {}
    bool waitable() const override { return true; }
    bool should_wait(const Thread*) const override { return count <= 0; }
    void acquire(Thread*) override { if (count > 0) count--; }
};

struct KTimer : KObject {
    bool signaled = false; ResetType reset = ResetType::OneShot;
    int64_t initial = 0, interval = 0; uint64_t fire_at = 0; bool armed = false;
    KTimer() : KObject(KType::Timer) {}
    bool waitable() const override { return true; }
    bool should_wait(const Thread*) const override { return !signaled; }
    void acquire(Thread*) override { if (reset == ResetType::OneShot) signaled = false; }
};

struct KArbiter : KObject { KArbiter() : KObject(KType::Arbiter) {} };

struct KSharedMem : KObject {
    uint32_t paddr = 0;       // physical address of the block
    uint32_t size = 0;
    uint32_t vaddr = 0;       // where the creating process mapped it (0 = not mapped yet)
    uint32_t perm = 3, other_perm = 3;
    uint8_t* host = nullptr;  // HLE-owned block (service shared memory), mapped directly
    KSharedMem() : KObject(KType::SharedMem) {}
};

struct ThreadContextFull : ThreadContext {};

enum class TStatus { Ready, WaitSync, WaitSleep, WaitArb, WaitIPC, Dormant, Dead };

struct Thread : KObject {
    uint32_t id = 0;
    ThreadContext ctx;
    int32_t priority = 0x30;
    int32_t processor = 0;
    TStatus status = TStatus::Ready;
    uint32_t tls = 0;               // TLS block address
    uint32_t stack_top = 0;
    // waiting
    std::vector<KRef> wait_objs;
    bool wait_all = false;
    bool wait_set_output = false;   // WaitSynchronizationN: write index to r1
    uint64_t wake_at = UINT64_MAX;  // timeout
    uint32_t arb_addr = 0;
    uint64_t ready_seq = 0;
    std::vector<KMutex*> held_mutexes;
    Thread() : KObject(KType::Thread) {}
    bool waitable() const override { return true; }
    bool should_wait(const Thread*) const override { return status != TStatus::Dead; }
};

// An HLE service. One instance per service name; each connection gets a session object that points to it.
class Service {
  public:
    explicit Service(System& s, std::string n) : sys(s), name(std::move(n)) {}
    virtual ~Service() = default;
    // Handle the request in the thread's IPC command buffer (TLS+0x80). Return false to block the thread
    // (the service will call System::ipc_reply later).
    virtual bool handle(Thread& t, uint32_t* cmd, uint32_t session_id) = 0;
    virtual void open(uint32_t session_id) { (void)session_id; }
    virtual void close(uint32_t session_id) { (void)session_id; }
    System& sys;
    std::string name;
    uint32_t last_cmd = 0;
};

struct KClientSession : KObject {
    std::shared_ptr<Service> service;
    uint32_t session_id = 0;        // services that keep per-session state (fs files etc.) use this
    KClientSession() : KObject(KType::ClientSession) {}
};

struct KClientPort : KObject {
    std::shared_ptr<Service> service;
    KClientPort() : KObject(KType::ClientPort) {}
};

// ---------------------------------------------------------------- memory regions (virtual)
struct VMA { uint32_t base, size; uint32_t perm; uint32_t state; };

// ---------------------------------------------------------------- loaded game

struct ExHeaderInfo {
    char name[9] = {};
    uint32_t text_addr = 0x00100000, text_size = 0, text_pages = 0;
    uint32_t ro_addr = 0, ro_size = 0, ro_pages = 0;
    uint32_t data_addr = 0, data_size = 0, data_pages = 0, bss_size = 0;
    uint32_t stack_size = 0x4000;
    int32_t priority = 0x30;
    uint64_t program_id = 0;
    uint8_t mem_type = 1;           // 1 = application
    uint32_t kernel_version = 0x022C;
    uint64_t extdata_id = 0;
    uint32_t save_size = 0;
    bool compressed = false;
    uint8_t system_mode = 0, system_mode_ext = 0;
};

struct Rom;  // loader.cpp (NCSD/NCCH/ELF image with optional decryption)

// ---------------------------------------------------------------- display output from the GPU
struct Framebuffers {
    std::array<uint32_t, kTopW * kScreenH> top{};     // ARGB8888, already rotated upright
    std::array<uint32_t, kBotW * kScreenH> bottom{};
    bool top_3d_right = false;
};

class Gpu;   // pica.cpp
class Dsp;   // dsp.cpp

// ---------------------------------------------------------------- system

class System : public Arm11Host {
  public:
    System();
    ~System() override;

    // Load a game: .3ds/.cci, .cxi, or .elf (homebrew test programs). `keys` = path to aes_keys.txt (optional).
    bool load(const std::string& path, std::string& err);
    std::string keys_path;
    std::string user_dir = ".";     // where saves/extdata/sdmc live (per game sub-folder made by the frontend)

    // run one video frame (both screens get updated). Returns false if the game stopped.
    bool run_frame();
    Framebuffers fb;
    uint32_t keys = 0;              // held buttons (Key bits)
    bool touch = false; int touch_x = 0, touch_y = 0;
    int circle_x = 0, circle_y = 0; // -156..156
    std::string log_prefix;
    bool verbose = false;
    bool stopped = false;
    std::string stop_reason;

    // ---- memory
    std::vector<uint8_t*> page_table;  // 1M entries
    std::vector<uint32_t> page_pa;     // physical address of each mapped page (0 = HLE host memory)
    void map_host(uint32_t va, uint8_t* host, uint32_t size, uint32_t perm, uint32_t state);
    std::vector<std::pair<uint32_t, uint32_t>> fcram_free;  // free physical blocks (pa, size)
    void free_fcram(uint32_t pa, uint32_t size);
    uint32_t shared_mem_next = 0x10000000;
    uint8_t* fcram = nullptr;
    uint8_t* vram = nullptr;
    uint8_t* dspram = nullptr;
    uint8_t* phys_ptr(uint32_t pa);     // physical -> host (nullptr if not RAM)
    uint32_t virt_to_phys(uint32_t va);
    void map(uint32_t va, uint32_t pa, uint32_t size, uint32_t perm, uint32_t state);
    void unmap(uint32_t va, uint32_t size);
    uint32_t alloc_fcram(uint32_t size, bool linear_from_top = false); // returns PA
    uint32_t fcram_app_size = 0x04000000;
    std::vector<VMA> vmas;
    uint32_t heap_used = 0, linear_used = 0;
    uint32_t linear_base_va = 0x14000000;
    uint8_t* guest(uint32_t va) { return cpu.ptr(va); }
    uint32_t rd32(uint32_t va) { return cpu.rd32(va); }
    void wr32(uint32_t va, uint32_t v) { cpu.wr32(va, v); }
    std::string read_cstr(uint32_t va, size_t max = 256);
    void read_block(uint32_t va, void* dst, size_t n);
    void write_block(uint32_t va, const void* src, size_t n);

    // ---- kernel
    Arm11 cpu;
    uint64_t ticks = 0;                       // system time in ARM11 ticks
    std::map<uint32_t, KRef> handles;
    uint32_t next_handle = 0x10;
    uint32_t add_handle(KRef o);
    KRef get_handle(uint32_t h);
    template <class T> std::shared_ptr<T> get_as(uint32_t h, KType t) {
        KRef o = get_handle(h);
        if (!o || o->type != t) return nullptr;
        return std::static_pointer_cast<T>(o);
    }
    std::vector<std::shared_ptr<Thread>> threads;
    Thread* cur = nullptr;
    uint32_t next_thread_id = 1;
    std::vector<KTimer*> timers;
    std::vector<Thread*> arb_waiters;
    uint64_t ready_counter = 0;
    bool need_resched = false;
    bool ipc_log = false;
    uint32_t tick_scale = 1;                  // ticks per interpreted instruction
    uint64_t svc_count[256] = {};
    std::vector<std::pair<uint64_t, std::function<void()>>> timed_events;
    void after(uint64_t delay, std::function<void()> fn);
    void set_reg(Thread* t, int i, uint32_t v);
    void make_ready(Thread* t);
    void block_current(TStatus st, uint64_t timeout_ticks);
    uint64_t next_wake_time();
    void process_time();
    void on_vblank();                         // display + HID + GSP interrupts (services.cpp)
    std::shared_ptr<Thread> create_thread(uint32_t entry, uint32_t arg, uint32_t stack_top, int32_t prio, int32_t proc);
    void reschedule();
    void switch_to(Thread* t);
    void wake(Thread* t, uint32_t result, int index = -1);
    void signal(KObject* o);                  // an object became available: wake waiters
    bool try_acquire_wait(Thread* t);         // satisfied? (and acquire)
    void release_mutex(KMutex* m, Thread* by);
    void exit_thread(Thread* t);
    void svc(Arm11& cpu, uint32_t num) override;
    void fault(Arm11& cpu, uint32_t addr, bool write) override;
    void undefined(Arm11& cpu, uint32_t op) override;
    bool slow_read(uint32_t addr, uint32_t& v, int size) override;
    bool slow_write(uint32_t addr, uint32_t v, int size) override;
    void halt(const std::string& why);
    uint32_t tls_next = 0x1FF82000;
    std::vector<uint32_t> free_tls;
    uint32_t app_mem_used();

    // ---- IPC / services
    std::map<std::string, std::shared_ptr<Service>> services;
    std::shared_ptr<Service> srv;
    uint32_t next_session_id = 1;
    uint32_t connect_service(const std::string& name);   // returns client session handle (0 = not found)
    uint32_t* cmdbuf(Thread& t) { return (uint32_t*)guest(t.tls + 0x80); }
    std::vector<Thread*> ipc_blocked;                     // threads waiting for a deferred reply
    void ipc_reply(Thread* t);                            // finish a deferred request
    template <class S> std::shared_ptr<S> service_as(const std::string& n) {
        auto it = services.find(n); return it == services.end() ? nullptr : std::static_pointer_cast<S>(it->second);
    }
    void register_services();
    std::shared_ptr<struct AptState> apt_state_;
    std::shared_ptr<Service> gsp_hook;
    void apt_send_to_applet(uint32_t src, uint32_t dst, uint32_t command, const std::vector<uint8_t>& data, KRef h);
    void apt_start_applet(uint32_t appid, const std::vector<uint8_t>& data, KRef h);
    void run_applet(uint32_t appid, const std::vector<uint8_t>& data, KRef h);
    std::string applet_text;               // text the keyboard applet answers with (set by the frontend)
    uint32_t swkbd_off_result = 0x3C0, swkbd_off_text_offset = 0x3C4, swkbd_off_text_length = 0x3C8;
    void load_shared_font(uint32_t pa);
    std::string username = "Chris";
    uint8_t language = 1;                  // English
    std::unique_ptr<uint8_t[]> hid_mem;
    std::vector<std::shared_ptr<KEvent>> hid_events;
    uint32_t hid_prev_keys = 0;
    uint32_t rd_hid32(uint32_t off) { uint32_t v; std::memcpy(&v, hid_mem.get() + off, 4); return v; }
    std::shared_ptr<KSharedMem> irrst_mem;
    std::unique_ptr<uint8_t[]> irrst_host;
    std::unique_ptr<uint8_t[]> tls_area;
    uint64_t fs_bytes = 0;

    // ---- events from hardware
    std::shared_ptr<KEvent> make_event(ResetType rt, const std::string& name);
    void schedule_frame_events();

    // ---- game
    std::unique_ptr<Rom> rom;
    ExHeaderInfo exh;
    uint64_t title_id = 0;
    std::string game_code;   // product code
    bool new3ds = true;

    // ---- GPU / display
    std::unique_ptr<Gpu> gpu;
    std::unique_ptr<Dsp> dsp;
    uint64_t next_vblank = 0;
    uint64_t frame_count = 0;
    std::function<void(const char*)> on_log;
    void log(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    // config page / shared page
    uint8_t* config_page = nullptr;
    uint8_t* shared_page = nullptr;
    void update_shared_page();
    int64_t rtc_epoch_override = -1;          // fixed clock for tests
};

} // namespace n3ds
