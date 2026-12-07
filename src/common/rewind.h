// Rewind history kept as XOR deltas between neighbouring save states, zero-run compressed.
// A GBA state is ~420 KB but only a few KB change every 8 frames, so 40 s of history stays small.
#pragma once
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

class RewindBuffer {
public:
    explicit RewindBuffer(size_t max_steps = 300, size_t max_bytes = 48u << 20) : max_steps_(max_steps), max_bytes_(max_bytes) {}
    void clear() { deltas_.clear(); latest_.clear(); bytes_ = 0; }
    size_t size() const { return deltas_.size() + (latest_.empty() ? 0 : 1); }
    void push(std::vector<uint8_t> st) {
        if (!latest_.empty()) {
            std::vector<uint8_t> d = encode(latest_, st);
            bytes_ += d.size();
            deltas_.push_back(std::move(d));
            while (!deltas_.empty() && (deltas_.size() > max_steps_ || bytes_ > max_bytes_)) { bytes_ -= deltas_.front().size(); deltas_.pop_front(); }
        }
        latest_ = std::move(st);
    }
    // newest state, removed from the history; empty when there is nothing left
    std::vector<uint8_t> pop() {
        std::vector<uint8_t> out = std::move(latest_);
        latest_.clear();
        if (!deltas_.empty()) {
            std::vector<uint8_t> d = std::move(deltas_.back()); deltas_.pop_back(); bytes_ -= d.size();
            latest_ = decode(out, d);
        }
        return out;
    }
private:
    // format: u32 older_size, then runs of [u32 zeros][u32 n][n literal bytes] over (older XOR newer), newer zero-padded
    static void put32(std::vector<uint8_t>& o, uint32_t v) { uint8_t b[4]; memcpy(b, &v, 4); o.insert(o.end(), b, b + 4); }
    static uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
    static std::vector<uint8_t> encode(const std::vector<uint8_t>& older, const std::vector<uint8_t>& newer) {
        std::vector<uint8_t> o; put32(o, (uint32_t)older.size());
        size_t n = older.size(), i = 0;
        auto x = [&](size_t k) -> uint8_t { return older[k] ^ (k < newer.size() ? newer[k] : 0); };
        while (i < n) {
            size_t z = i; while (z < n && x(z) == 0) z++;
            size_t l = z; while (l < n && !(x(l) == 0 && (l + 8 >= n || !(x(l + 1) | x(l + 2) | x(l + 3) | x(l + 4) | x(l + 5) | x(l + 6) | x(l + 7) | x(l + 8))))) l++;
            put32(o, (uint32_t)(z - i)); put32(o, (uint32_t)(l - z));
            for (size_t k = z; k < l; k++) o.push_back(x(k));
            i = l;
        }
        return o;
    }
    static std::vector<uint8_t> decode(const std::vector<uint8_t>& newer, const std::vector<uint8_t>& d) {
        uint32_t n = get32(d.data());
        std::vector<uint8_t> out(n, 0);
        for (size_t k = 0; k < n && k < newer.size(); k++) out[k] = newer[k];
        size_t p = 4, i = 0;
        while (p + 8 <= d.size()) {
            uint32_t z = get32(&d[p]), l = get32(&d[p + 4]); p += 8; i += z;
            for (uint32_t k = 0; k < l && i < n; k++) out[i++] ^= d[p++];
        }
        return out;
    }
    std::deque<std::vector<uint8_t>> deltas_;
    std::vector<uint8_t> latest_;
    size_t max_steps_, max_bytes_, bytes_ = 0;
};
