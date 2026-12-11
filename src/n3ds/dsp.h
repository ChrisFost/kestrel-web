// DSP (audio) high-level emulation: the pipe protocol and the per-frame shared memory handshake the
// games' sound libraries use. Mixing lives in dsp.cpp.
#pragma once
#include "n3ds.h"
#include <deque>

namespace n3ds {

class Dsp {
  public:
    explicit Dsp(System& s) : sys(s) {}
    System& sys;
    bool loaded = false, running = false;
    std::vector<uint8_t> pipe_out[4];          // DSP -> app
    std::shared_ptr<KEvent> pipe_event[4];     // interrupt events per pipe
    std::shared_ptr<KEvent> sem_event;
    uint64_t next_frame = 0;
    uint16_t semaphore = 0;
    void write_pipe(int ch, const uint8_t* data, size_t n);
    void frame();                              // called each video frame: runs the audio frames that fell due
    void audio_frame();
    std::vector<int16_t> samples;              // mixed output, stereo interleaved, 32728 Hz

    struct Buf { uint32_t pa = 0, len = 0, start = 0; uint16_t id = 0; uint8_t adpcm_ps = 0; int16_t yn1 = 0, yn2 = 0; bool adpcm_dirty = false, loop = false; };
    struct Voice {
        bool enabled = false, stereo = false; int codec = 1;
        float rate = 1, gain[3][4] = {{1, 1, 0, 0}};
        uint16_t sync = 0, cur_id = 0; bool id_dirty = false;
        std::deque<Buf> queue; Buf cur; bool has_cur = false;
        uint32_t pos = 0; double frac = 0;
        int16_t coef[16] = {}; uint8_t ps = 0; int16_t yn1 = 0, yn2 = 0;
        int16_t prev[2] = {}, last[2] = {};
        void reset();
    };
    Voice voices[24];
    void voice_config(int i, uint8_t* cfg, uint8_t* coefs);
    bool next_buffer(Voice& v);
    bool fetch(Voice& v, int16_t out[2]);
};

} // namespace n3ds
