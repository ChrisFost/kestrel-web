// Helpers shared by the HLE services.
#pragma once
#include "n3ds.h"
#include <set>

namespace n3ds {

inline uint32_t ipc_hdr(uint32_t id, uint32_t normal, uint32_t translate) { return (id << 16) | (normal << 6) | translate; }
inline uint32_t ipc_copy_handles(uint32_t n) { return (n - 1) << 26; }
inline uint32_t ipc_move_handles(uint32_t n) { return ((n - 1) << 26) | 0x10; }
inline uint32_t ipc_static_desc(uint32_t size, uint32_t idx) { return (size << 14) | (idx << 10) | 2; }

// Write `n` bytes to the requesting thread's receive static buffer `idx` (TLS+0x180). Returns the address used.
uint32_t ipc_write_static(System& sys, Thread& t, int idx, const void* data, uint32_t n);

// A service that answers every command with success and zeroed outputs; known commands may be overridden
// with small lambdas. Unknown commands are logged once.
class StubService : public Service {
  public:
    using Fn = std::function<void(Thread&, uint32_t*)>;
    StubService(System& s, std::string n) : Service(s, std::move(n)) {}
    std::map<uint16_t, Fn> cmds;
    std::set<uint16_t> warned;
    bool handle(Thread& t, uint32_t* cmd, uint32_t sid) override;
};

std::shared_ptr<Service> make_fs_service(System& s);
std::shared_ptr<Service> make_gsp_service(System& s);
std::shared_ptr<Service> make_dsp_service(System& s);
std::shared_ptr<Service> make_ldr_ro_service(System& s);
std::shared_ptr<Service> make_apt_service(System& s, const std::string& name);

} // namespace n3ds
