#pragma once
// Reads and writes zero-dependency RIFF WAV files (PCM16/PCM24/Float32) for offline evaluation and lock-free recording drains.

#include "dsp/types.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace vt {

struct WavData {
    uint32_t sample_rate = 48000;
    uint16_t channels = 1;
    std::vector<float> mono_samples;  // Downmixed to mono [-1, 1]
};

bool read_wav_mono(const std::string& path, WavData& out, std::string& err_msg);
bool read_wav_channel(const std::string& path, uint32_t channel_1based, WavData& out, std::string& err_msg);
bool write_wav_stereo_f32(const std::string& path,
                          uint32_t sample_rate,
                          const StereoSample* frames,
                          size_t frame_count,
                          std::string& err_msg);

class WavStreamWriter {
public:
    WavStreamWriter() noexcept = default;
    ~WavStreamWriter();

    WavStreamWriter(const WavStreamWriter&) = delete;
    WavStreamWriter& operator=(const WavStreamWriter&) = delete;

    bool open(const std::string& path, uint32_t sample_rate, std::string& err_msg);
    bool append(const StereoSample* frames, size_t count);
    void close();
    bool is_open() const noexcept { return file_ != nullptr; }
    uint64_t frames_written() const noexcept { return frames_written_; }

private:
    FILE* file_ = nullptr;
    uint32_t sample_rate_ = 48000;
    uint64_t frames_written_ = 0;
};

}  // namespace vt
