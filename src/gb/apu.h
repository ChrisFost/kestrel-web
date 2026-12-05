// Game Boy APU (4 sound channels), written from Pan Docs "Audio" chapters.
#pragma once
#include <cstdint>
#include <vector>

namespace gb {

class APU {
public:
    void reset(bool cgb);
    // Advance by n APU clocks (4 194 304 Hz base clock, i.e. "normal speed" T-cycles).
    void tick(int n);
    // 512 Hz frame sequencer step, driven by the DIV register.
    void frame_sequencer();

    uint8_t read(uint16_t addr) const;
    void write(uint16_t addr, uint8_t v);
    uint8_t pcm12() const;
    uint8_t pcm34() const;

    void set_sample_rate(int hz) { sample_rate_ = hz; }
    // Interleaved stereo int16 samples produced since the last call to take_samples().
    std::vector<int16_t>& samples() { return out_; }

    void serialize(std::vector<uint8_t>& o) const;
    bool deserialize(const uint8_t*& p, const uint8_t* e);

    bool channel_mute[4] = {false, false, false, false};

private:
    struct Square {
        bool on = false, dac = false;
        int length = 0; bool len_en = false;
        int duty = 0, duty_pos = 0;
        int freq = 0, timer = 0;
        int env_init = 0, env_dir = 0, env_period = 0, env_timer = 0, volume = 0;
        // sweep (channel 1 only)
        int sw_period = 0, sw_neg = 0, sw_shift = 0, sw_timer = 0, sw_shadow = 0;
        bool sw_en = false, sw_neg_used = false;
    };
    struct Wave {
        bool on = false, dac = false;
        int length = 0; bool len_en = false;
        int vol_code = 0, freq = 0, timer = 0, pos = 0;
        uint8_t sample = 0;
    };
    struct Noise {
        bool on = false, dac = false;
        int length = 0; bool len_en = false;
        int env_init = 0, env_dir = 0, env_period = 0, env_timer = 0, volume = 0;
        int shift = 0, width7 = 0, divisor = 8, timer = 0;
        uint16_t lfsr = 0x7FFF;
    };

    int sweep_calc(bool update);
    void clock_length();
    void clock_envelope();
    void clock_sweep();
    void trigger(int ch);
    int out_digital(int ch) const;
    void mix_sample();

    bool cgb_ = false;
    bool power_ = true;
    int fs_step_ = 0;        // next frame-sequencer step to execute (0..7)
    uint8_t regs_[0x30] = {}; // raw registers FF10-FF3F
    Square sq_[2];
    Wave wave_;
    Noise noise_;
    uint8_t wave_ram_[16] = {};
    uint8_t nr50_ = 0, nr51_ = 0;

    // output resampling
    int sample_rate_ = 48000;
    double acc_l_ = 0, acc_r_ = 0; int acc_n_ = 0;
    int64_t phase_ = 0;
    double hp_l_ = 0, hp_r_ = 0;
    std::vector<int16_t> out_;
};

} // namespace gb
