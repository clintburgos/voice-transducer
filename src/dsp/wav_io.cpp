// Reads and writes zero-dependency RIFF WAV files (PCM16/PCM24/Float32) for offline evaluation and lock-free recording drains.

#include "dsp/wav_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace vt {
namespace {

FILE* open_file(const char* path, const char* mode) {
#if defined(_MSC_VER)
    FILE* f = nullptr;
    if (fopen_s(&f, path, mode) != 0) {
        return nullptr;
    }
    return f;
#else
    return std::fopen(path, mode);
#endif
}

uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void write_u16_le(FILE* f, uint16_t v) {
    const uint8_t b[2] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8) & 0xFFu)};
    std::fwrite(b, 1, 2, f);
}

void write_u32_le(FILE* f, uint32_t v) {
    const uint8_t b[4] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8) & 0xFFu),
        static_cast<uint8_t>((v >> 16) & 0xFFu),
        static_cast<uint8_t>((v >> 24) & 0xFFu)};
    std::fwrite(b, 1, 4, f);
}

void write_wav_header_f32_stereo(FILE* f, uint32_t sample_rate, uint32_t data_bytes) {
    const uint16_t channels = 2;
    const uint16_t bits = 32;
    const uint16_t block_align = channels * (bits / 8);
    const uint32_t byte_rate = sample_rate * block_align;
    std::fwrite("RIFF", 1, 4, f);
    write_u32_le(f, 36u + data_bytes);
    std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f);
    write_u32_le(f, 16u);
    write_u16_le(f, 3u);  // IEEE float
    write_u16_le(f, channels);
    write_u32_le(f, sample_rate);
    write_u32_le(f, byte_rate);
    write_u16_le(f, block_align);
    write_u16_le(f, bits);
    std::fwrite("data", 1, 4, f);
    write_u32_le(f, data_bytes);
}

}  // namespace

bool read_wav_channel(const std::string& path, uint32_t channel_1based, WavData& out, std::string& err_msg) {
    out = WavData{};
    FILE* f = open_file(path.c_str(), "rb");
    if (f == nullptr) {
        err_msg = "Unable to open input WAV file: " + path;
        return false;
    }

    std::fseek(f, 0, SEEK_END);
    const long file_size_l = std::ftell(f);
    if (file_size_l < 12) {
        std::fclose(f);
        err_msg = "Not a valid RIFF/WAVE file: " + path;
        return false;
    }
    const uint64_t file_size = static_cast<uint64_t>(file_size_l);
    std::fseek(f, 0, SEEK_SET);

    uint8_t riff[12]{};
    if (std::fread(riff, 1, 12, f) != 12 ||
        std::memcmp(riff, "RIFF", 4) != 0 ||
        std::memcmp(riff + 8, "WAVE", 4) != 0) {
        std::fclose(f);
        err_msg = "Not a valid RIFF/WAVE file: " + path;
        return false;
    }

    bool have_fmt = false;
    bool have_data = false;
    uint16_t audio_format = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    std::vector<uint8_t> raw_data;

    while (!have_fmt || !have_data) {
        uint8_t hdr[8]{};
        if (std::fread(hdr, 1, 8, f) != 8) {
            break;
        }
        const uint32_t chunk_size = read_u32_le(hdr + 4);
        const long cur_pos_l = std::ftell(f);
        const uint64_t remaining = (cur_pos_l >= 0 && static_cast<uint64_t>(cur_pos_l) <= file_size)
                                       ? (file_size - static_cast<uint64_t>(cur_pos_l))
                                       : 0u;
        if (std::memcmp(hdr, "fmt ", 4) == 0) {
            if (chunk_size < 16 || static_cast<uint64_t>(chunk_size) > remaining) {
                std::fclose(f);
                err_msg = "Truncated WAV fmt chunk";
                return false;
            }
            std::vector<uint8_t> fmt(chunk_size);
            if (std::fread(fmt.data(), 1, chunk_size, f) != chunk_size) {
                std::fclose(f);
                err_msg = "Failed reading WAV fmt chunk";
                return false;
            }
            audio_format = read_u16_le(fmt.data());
            channels = read_u16_le(fmt.data() + 2);
            sample_rate = read_u32_le(fmt.data() + 4);
            bits_per_sample = read_u16_le(fmt.data() + 14);
            // Handle WAVE_FORMAT_EXTENSIBLE (0xFFFE) subformat GUID.
            if (audio_format == 0xFFFE && chunk_size >= 40) {
                audio_format = read_u16_le(fmt.data() + 24);
            }
            have_fmt = true;
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            const uint64_t to_read_64 = std::min<uint64_t>(static_cast<uint64_t>(chunk_size), remaining);
            const size_t to_read = static_cast<size_t>(to_read_64);
            raw_data.resize(to_read);
            const size_t got = (to_read > 0) ? std::fread(raw_data.data(), 1, to_read, f) : 0u;
            raw_data.resize(got);
            have_data = true;
        } else {
            if (static_cast<uint64_t>(chunk_size) > remaining ||
                std::fseek(f, static_cast<long>(chunk_size), SEEK_CUR) != 0) {
                break;
            }
        }
        if ((chunk_size & 1u) != 0u) {
            std::fseek(f, 1, SEEK_CUR);
        }
    }
    std::fclose(f);

    if (!have_fmt || !have_data || channels == 0 || sample_rate == 0) {
        err_msg = "WAV file missing valid fmt or data chunk: " + path;
        return false;
    }

    const bool is_pcm16 = (audio_format == 1 && bits_per_sample == 16);
    const bool is_pcm24 = (audio_format == 1 && bits_per_sample == 24);
    const bool is_f32 = (audio_format == 3 && bits_per_sample == 32);
    if (!is_pcm16 && !is_pcm24 && !is_f32) {
        err_msg = "Unsupported WAV format (supported: PCM16, PCM24, Float32)";
        return false;
    }

    if (channel_1based > channels) {
        err_msg = "Requested --in-ch " + std::to_string(channel_1based) +
                  " exceeds WAV channel count (" + std::to_string(channels) + ")";
        return false;
    }

    const size_t bytes_per_sample = bits_per_sample / 8;
    const size_t frame_bytes = bytes_per_sample * channels;
    const size_t frame_count = raw_data.size() / frame_bytes;
    out.sample_rate = sample_rate;
    out.channels = channels;
    out.mono_samples.resize(frame_count);

    auto decode_sample = [&](const uint8_t* s_ptr) -> float {
        if (is_pcm16) {
            const int16_t v = static_cast<int16_t>(read_u16_le(s_ptr));
            return static_cast<float>(v) * (1.0f / 32768.0f);
        }
        if (is_pcm24) {
            int32_t v = static_cast<int32_t>(s_ptr[0]) |
                        (static_cast<int32_t>(s_ptr[1]) << 8) |
                        (static_cast<int32_t>(s_ptr[2]) << 16);
            if (v & 0x00800000) {
                v |= static_cast<int32_t>(0xFF000000u);
            }
            return static_cast<float>(v) * (1.0f / 8388608.0f);
        }
        float s = 0.0f;
        std::memcpy(&s, s_ptr, sizeof(float));
        return std::isfinite(s) ? s : 0.0f;
    };

    if (channel_1based >= 1) {
        const size_t ch_off = static_cast<size_t>(channel_1based - 1) * bytes_per_sample;
        for (size_t i = 0; i < frame_count; ++i) {
            out.mono_samples[i] = decode_sample(raw_data.data() + i * frame_bytes + ch_off);
        }
    } else {
        const float inv_ch = 1.0f / static_cast<float>(channels);
        for (size_t i = 0; i < frame_count; ++i) {
            float sum = 0.0f;
            const uint8_t* frame_ptr = raw_data.data() + i * frame_bytes;
            for (uint16_t c = 0; c < channels; ++c) {
                sum += decode_sample(frame_ptr + c * bytes_per_sample);
            }
            out.mono_samples[i] = sum * inv_ch;
        }
    }

    return true;
}

bool read_wav_mono(const std::string& path, WavData& out, std::string& err_msg) {
    return read_wav_channel(path, 0, out, err_msg);
}

bool write_wav_stereo_f32(const std::string& path,
                          uint32_t sample_rate,
                          const StereoSample* frames,
                          size_t frame_count,
                          std::string& err_msg) {
    WavStreamWriter writer;
    if (!writer.open(path, sample_rate, err_msg)) {
        return false;
    }
    if (frame_count > 0 && !writer.append(frames, frame_count)) {
        err_msg = "Failed writing WAV audio samples to: " + path;
        writer.close();
        return false;
    }
    writer.close();
    return true;
}

WavStreamWriter::~WavStreamWriter() {
    close();
}

bool WavStreamWriter::open(const std::string& path, uint32_t sample_rate, std::string& err_msg) {
    close();
    file_ = open_file(path.c_str(), "wb");
    if (file_ == nullptr) {
        err_msg = "Unable to open output WAV file for writing: " + path;
        return false;
    }
    sample_rate_ = (sample_rate > 0) ? sample_rate : 48000u;
    frames_written_ = 0;
    write_wav_header_f32_stereo(file_, sample_rate_, 0u);
    return true;
}

bool WavStreamWriter::append(const StereoSample* frames, size_t count) {
    if (file_ == nullptr || frames == nullptr || count == 0) {
        return file_ != nullptr;
    }
    const size_t written = std::fwrite(frames, sizeof(StereoSample), count, file_);
    frames_written_ += static_cast<uint64_t>(written);
    return written == count;
}

void WavStreamWriter::close() {
    if (file_ == nullptr) {
        return;
    }
    const uint64_t data_bytes_64 = frames_written_ * sizeof(StereoSample);
    const uint32_t data_bytes = (data_bytes_64 > 0xFFFFFFFFull - 36ull)
                                    ? (0xFFFFFFFFu - 36u)
                                    : static_cast<uint32_t>(data_bytes_64);
    std::fseek(file_, 0, SEEK_SET);
    write_wav_header_f32_stereo(file_, sample_rate_, data_bytes);
    std::fclose(file_);
    file_ = nullptr;
}

}  // namespace vt
