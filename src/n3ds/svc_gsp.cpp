// gsp::Gpu: the game's door to the GPU. Shared memory with interrupt queues, framebuffer info and the
// GX command queue (3dbrew.org "GSP Shared Memory", "GSP Services").
#include "services.h"
#include "gpu.h"
#include <cstring>

namespace n3ds {

class GspService : public Service {
  public:
    using Service::Service;
    std::unique_ptr<uint8_t[]> mem_host;
    std::shared_ptr<KSharedMem> mem;
    std::shared_ptr<KEvent> event;
    int threads_registered = 0;
    bool registered = false;

    void push_interrupt(int id) {
        if (!registered) return;
        for (int t = 0; t < std::max(1, threads_registered); t++) {
            uint8_t* q = mem_host.get() + t * 0x40;
            uint8_t cur = q[0], count = q[1];
            if (id == 2 || id == 3 || t == 0) {
                if (count < 0x34) {
                    q[0xC + (cur + count) % 0x34] = (uint8_t)id;
                    q[1] = count + 1;
                } else q[2] = 1; // missed
            }
        }
        if (event) { event->signaled = true; sys.signal(event.get()); }
    }

    void apply_fb_info() {
        if (!registered) return;
        for (int scr = 0; scr < 2; scr++) {
            uint8_t* f = mem_host.get() + 0x200 + 0 * 0x80 + scr * 0x40;
            if (!f[1]) continue;
            int idx = f[0] & 1;
            const uint8_t* info = f + 4 + idx * 0x1C;
            uint32_t w[7]; std::memcpy(w, info, 28);
            set_fb(scr, w);
            f[1] = 0;
        }
    }

    void set_fb(int scr, const uint32_t* w) {
        if (scr == 0) sys.gpu->game_frame_swap();   // top screen got a new picture: one game frame done
        Gpu::Fb& fb = sys.gpu->screen_fb[scr];
        uint32_t addr = w[0] ? w[2] : w[1];
        // active framebuffer select: w[0]; left = w[1], right = w[2] per 3dbrew FramebufferInfo
        addr = w[1];
        uint32_t pa = sys.virt_to_phys(addr);
        if (!pa && addr >= 0x18000000 && addr < 0x18600000) pa = addr;
        if (!pa) return;
        fb.addr_left = pa; fb.addr_right = sys.virt_to_phys(w[2]);
        fb.stride = w[3]; fb.format = w[4] & 7; fb.select = w[5]; fb.valid = true;
    }

    void run_queue() {
        uint8_t* h = mem_host.get() + 0x800;
        while (h[1] > 0) {
            uint32_t slot = h[0];
            uint32_t c[8]; std::memcpy(c, h + 0x20 * (1 + slot), 32);
            exec(c);
            h[0] = (uint8_t)((slot + 1) % 15);
            h[1]--;
        }
    }

    uint32_t pa(uint32_t va) {
        uint32_t p = sys.virt_to_phys(va);
        return p;
    }

    void exec(const uint32_t* c) {
        Gpu& g = *sys.gpu;
        switch (c[0] & 0xFF) {
        case 0x00: { // RequestDma
            uint32_t n = c[3];
            std::vector<uint8_t> tmp(n); sys.read_block(c[1], tmp.data(), n); sys.write_block(c[2], tmp.data(), n);
            push_interrupt(6);
            break;
        }
        case 0x01: g.run_command_list(pa(c[1]), c[2]); push_interrupt(5); break;
        case 0x02: {
            if (c[1]) g.memory_fill(pa(c[1]), pa(c[3] - 1) + 1, c[2], c[7] & 0xFFFF);
            if (c[4]) g.memory_fill(pa(c[4]), pa(c[6] - 1) + 1, c[5], c[7] >> 16);
            if (c[1]) push_interrupt(0);
            if (c[4]) push_interrupt(1);
            break;
        }
        case 0x03: g.display_transfer(pa(c[1]), pa(c[2]), c[3], c[4], c[5]); push_interrupt(4); break;
        case 0x04: g.texture_copy(pa(c[1]), pa(c[2]), c[3], c[4], c[5], c[6]); push_interrupt(4); break;
        case 0x05: break; // FlushCacheRegions
        default: sys.log("gsp: unknown GX command %02X", c[0] & 0xFF); break;
        }
    }

    bool handle(Thread& t, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        switch (id) {
        case 0x0001: { // WriteHWRegs(offset, size, static desc, ptr)
            uint32_t off = cmd[1], size = cmd[2], ptr = cmd[4];
            for (uint32_t i = 0; i < size; i += 4) sys.gpu->write_hw(off + i, sys.rd32(ptr + i));
            cmd[0] = ipc_hdr(1, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x0002: { // WriteHWRegsWithMask(offset, size, data desc, data, mask desc, mask)
            uint32_t off = cmd[1], size = cmd[2], dp = cmd[4], mp = cmd[6];
            for (uint32_t i = 0; i < size; i += 4) {
                uint32_t m = sys.rd32(mp + i), v = sys.rd32(dp + i);
                sys.gpu->write_hw(off + i, (sys.gpu->read_hw(off + i) & ~m) | (v & m));
            }
            cmd[0] = ipc_hdr(2, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x0003: { // WriteHWRegRepeat
            uint32_t off = cmd[1], size = cmd[2], ptr = cmd[4];
            for (uint32_t i = 0; i < size; i += 4) sys.gpu->write_hw(off, sys.rd32(ptr + i));
            cmd[0] = ipc_hdr(3, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x0004: { // ReadHWRegs(offset, size) -> static buffer 0
            uint32_t off = cmd[1], size = std::min<uint32_t>(cmd[2], 0x80);
            uint32_t buf[32] = {};
            for (uint32_t i = 0; i < size; i += 4) buf[i / 4] = sys.gpu->read_hw(off + i);
            uint32_t a = ipc_write_static(sys, t, 0, buf, size);
            cmd[0] = ipc_hdr(4, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_static_desc(size, 0); cmd[3] = a; return true;
        }
        case 0x0005: { // SetBufferSwap(screen, info[7])
            set_fb(cmd[1] & 1, &cmd[2]);
            cmd[0] = ipc_hdr(5, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x0008: case 0x0009: case 0x000A: case 0x000B: case 0x0010: case 0x0011: case 0x0012: case 0x0014: case 0x0016:
        case 0x0017: case 0x0019: case 0x001A: case 0x001B: case 0x001C: case 0x001E: case 0x001F:
            if (id == 0x0014) registered = false;
            cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        case 0x000C: run_queue(); cmd[0] = ipc_hdr(0xC, 1, 0); cmd[1] = RES_OK; return true; // TriggerCmdReqQueue
        case 0x0013: { // RegisterInterruptRelayQueue(flags, event handle)
            event = std::static_pointer_cast<KEvent>(sys.get_handle(cmd[3]));
            if (!mem) {
                mem_host.reset(new uint8_t[0x1000]());
                mem = std::make_shared<KSharedMem>(); mem->host = mem_host.get(); mem->size = 0x1000; mem->name = "GSP";
            }
            registered = true;
            int tid = threads_registered++;
            cmd[0] = ipc_hdr(0x13, 2, 2); cmd[1] = tid == 0 ? 0x2A07 : RES_OK; cmd[2] = (uint32_t)tid;
            cmd[3] = ipc_copy_handles(1); cmd[4] = sys.add_handle(mem);
            return true;
        }
        case 0x0018: { // ImportDisplayCaptureInfo
            cmd[0] = ipc_hdr(0x18, 9, 0); cmd[1] = RES_OK;
            for (int s = 0; s < 2; s++) {
                auto& f = sys.gpu->screen_fb[s];
                cmd[2 + s * 4] = f.addr_left; cmd[3 + s * 4] = f.addr_right ? f.addr_right : f.addr_left; cmd[4 + s * 4] = f.format; cmd[5 + s * 4] = f.stride;
            }
            return true;
        }
        default:
            sys.log("gsp: unhandled %08X", cmd[0]);
            cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        }
    }
};

static std::weak_ptr<GspService> g_gsp;

std::shared_ptr<Service> make_gsp_service(System& s) {
    auto g = std::make_shared<GspService>(s, "gsp::Gpu");
    s.gsp_hook = g;
    return g;
}

void gsp_interrupt(System& sys, int id) {
    if (auto g = std::static_pointer_cast<GspService>(sys.gsp_hook)) {
        if (id == 2) g->apply_fb_info();
        g->push_interrupt(id);
    }
}

void gsp_apply_fb(System& sys) {
    if (auto g = std::static_pointer_cast<GspService>(sys.gsp_hook)) g->apply_fb_info();
}

} // namespace n3ds
