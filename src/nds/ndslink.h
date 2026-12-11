// Two Nintendo DS consoles sharing one radio, run in lockstep slices of system clock.
// Each slice: both consoles run exactly `slice` clocks (B optionally on its own thread), then the air
// delivers what was sent during the slice. Same results single-threaded or threaded.
#pragma once
#include "nds.h"
#include <atomic>
#include <functional>
#include <thread>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define KESTREL_PAUSE() _mm_pause()
#else
#define KESTREL_PAUSE() do {} while (0)
#endif

namespace nds {

class LinkRunner {
public:
    NDS* n[2];
    WifiAir air;
    int slice = 512;                                  // system clocks (~15 microseconds)
    std::function<void(int)> on_frame;                 // console k finished a frame (set its next input here)

    LinkRunner(NDS& a, NDS& b, bool threaded) : n{&a, &b}, threaded_(threaded) {
        air.attach(&a.wifi()); air.attach(&b.wifi());
        t_[0] = a.clock(); t_[1] = b.clock();
        if (threaded_) worker_ = std::thread([this] { work(); });
    }
    ~LinkRunner() {
        if (threaded_) { quit_ = true; go_.fetch_add(1); worker_.join(); }
    }
    // run slices until console 0 finishes a frame
    void run_frame() {
        bool a_done = false;
        while (!a_done) a_done = one_slice();
    }

private:
    bool threaded_;
    std::thread worker_;
    std::atomic<uint64_t> go_{0}, done_{0};
    std::atomic<bool> quit_{false};
    int64_t t_[2];

    // advance console k to its slice target; true if it finished a frame on the way
    bool advance(int k) {
        bool f = false;
        while (n[k]->clock() < t_[k]) if (n[k]->step_to(t_[k])) { f = true; if (on_frame) on_frame(k); }
        return f;
    }
    bool one_slice() {
        t_[0] += slice; t_[1] += slice;
        bool a;
        if (threaded_) {
            uint64_t seq = go_.fetch_add(1) + 1;
            a = advance(0);
            while (done_.load(std::memory_order_acquire) != seq) KESTREL_PAUSE();
        } else {
            a = advance(0);
            advance(1);
        }
        air.deliver();
        return a;
    }
    void work() {
        uint64_t seen = 0;
        for (;;) {
            uint64_t g;
            int spins = 0;
            while ((g = go_.load(std::memory_order_acquire)) == seen) { if (++spins > 20000) { std::this_thread::yield(); spins = 0; } else KESTREL_PAUSE(); }
            if (quit_) return;
            seen = g;
            advance(1);
            done_.store(g, std::memory_order_release);
        }
    }
};

} // namespace nds
