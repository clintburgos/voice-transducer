// Minimal zero-dependency Windows WASAPI (shared-mode) live host wrapping libdsp TransducerEngine.

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

#include "dsp/presets.hpp"
#include "dsp/spsc_ring.hpp"
#include "dsp/transducer_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

volatile std::sig_atomic_t g_quit = 0;

void handle_sig(int) {
    g_quit = 1;
}

template <typename T>
void safe_release(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

enum class WasapiFmt { Unknown, Float32, Pcm16, Pcm24, Pcm32 };

WasapiFmt detect_format(const WAVEFORMATEX* fmt) {
    if (fmt == nullptr) return WasapiFmt::Unknown;
    bool is_float = (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    bool is_pcm = (fmt->wFormatTag == WAVE_FORMAT_PCM);
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        fmt->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            is_float = true;
        } else if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            is_pcm = true;
        }
    }
    if (is_float && fmt->wBitsPerSample == 32) return WasapiFmt::Float32;
    if (is_pcm && fmt->wBitsPerSample == 16) return WasapiFmt::Pcm16;
    if (is_pcm && fmt->wBitsPerSample == 24) return WasapiFmt::Pcm24;
    if (is_pcm && fmt->wBitsPerSample == 32) return WasapiFmt::Pcm32;
    return WasapiFmt::Unknown;
}

float read_sample(const BYTE* base, size_t idx, WasapiFmt fmt) {
    switch (fmt) {
        case WasapiFmt::Float32: {
            float v = 0.0f;
            std::memcpy(&v, base + idx * 4, 4);
            return std::isfinite(v) ? v : 0.0f;
        }
        case WasapiFmt::Pcm16: {
            int16_t v = 0;
            std::memcpy(&v, base + idx * 2, 2);
            return static_cast<float>(v) * (1.0f / 32768.0f);
        }
        case WasapiFmt::Pcm24: {
            const uint8_t* p = base + idx * 3;
            int32_t v = static_cast<int32_t>(p[0]) |
                        (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(p[2]) << 16);
            if (v & 0x00800000) v |= static_cast<int32_t>(0xFF000000u);
            return static_cast<float>(v) * (1.0f / 8388608.0f);
        }
        case WasapiFmt::Pcm32: {
            int32_t v = 0;
            std::memcpy(&v, base + idx * 4, 4);
            return static_cast<float>(v) * (1.0f / 2147483648.0f);
        }
        default:
            return 0.0f;
    }
}

void write_sample(BYTE* base, size_t idx, float s, WasapiFmt fmt) {
    const float c = vt::clampf(std::isfinite(s) ? s : 0.0f, -1.0f, 1.0f);
    switch (fmt) {
        case WasapiFmt::Float32:
            std::memcpy(base + idx * 4, &c, 4);
            break;
        case WasapiFmt::Pcm16: {
            const int16_t v = static_cast<int16_t>(std::lround(c * 32767.0f));
            std::memcpy(base + idx * 2, &v, 2);
            break;
        }
        case WasapiFmt::Pcm24: {
            const int32_t v = static_cast<int32_t>(std::lround(c * 8388607.0f));
            uint8_t* p = base + idx * 3;
            p[0] = static_cast<uint8_t>(v & 0xFF);
            p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
            p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
            break;
        }
        case WasapiFmt::Pcm32: {
            const int32_t v = static_cast<int32_t>(std::llround(static_cast<double>(c) * 2147483647.0));
            std::memcpy(base + idx * 4, &v, 4);
            break;
        }
        default:
            break;
    }
}

void print_usage(const char* prog) {
    std::printf(
        "Usage: %s [--preset <name>] [--dry-mix <0..1>] [--input-gain <dB>] [--list-presets]\n"
        "Zero-dependency Windows WASAPI shared-mode live host for voice-transducer.\n",
        prog);
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string preset = "default";
    vt::EngineConfig cfg{};

    // Pass 1: apply --preset before explicit overrides.
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--preset") {
            preset = argv[i + 1];
            if (!vt::apply_preset(preset, cfg)) {
                std::fprintf(stderr, "Error: unknown preset '%s'\n", preset.c_str());
                return 1;
            }
        }
    }

    // Pass 2: parse all flags.
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
        if (arg == "--list-presets") {
            for (const auto& info : vt::list_preset_infos()) {
                std::printf("%-14s - %s\n", info.name, info.description);
            }
            return 0;
        }
        if (arg == "--preset" && i + 1 < argc) {
            ++i;
        } else if (arg == "--dry-mix" && i + 1 < argc) {
            cfg.dry_mix = vt::clampf(static_cast<float>(std::atof(argv[++i])), 0.0f, 1.0f);
        } else if (arg == "--input-gain" && i + 1 < argc) {
            cfg.input_gain = vt::db_to_lin(vt::clampf(static_cast<float>(std::atof(argv[++i])), -24.0f, 36.0f));
        } else {
            std::fprintf(stderr, "Error: unknown argument '%s'\n", arg.c_str());
            return 1;
        }
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::fprintf(stderr, "Error: CoInitializeEx failed (0x%08lx)\n", static_cast<unsigned long>(hr));
        return 1;
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* cap_dev = nullptr;
    IMMDevice* ren_dev = nullptr;
    IAudioClient* cap_client = nullptr;
    IAudioClient* ren_client = nullptr;
    IAudioCaptureClient* cap_svc = nullptr;
    IAudioRenderClient* ren_svc = nullptr;
    WAVEFORMATEX* cap_fmt = nullptr;
    WAVEFORMATEX* ren_fmt = nullptr;

    auto cleanup = [&]() {
        if (cap_client) cap_client->Stop();
        if (ren_client) ren_client->Stop();
        if (cap_fmt) CoTaskMemFree(cap_fmt);
        if (ren_fmt) CoTaskMemFree(ren_fmt);
        safe_release(cap_svc);
        safe_release(ren_svc);
        safe_release(cap_client);
        safe_release(ren_client);
        safe_release(cap_dev);
        safe_release(ren_dev);
        safe_release(enumerator);
        CoUninitialize();
    };

    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &cap_dev)) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &ren_dev)) ||
        FAILED(cap_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&cap_client))) ||
        FAILED(ren_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ren_client))) ||
        FAILED(cap_client->GetMixFormat(&cap_fmt)) ||
        FAILED(ren_client->GetMixFormat(&ren_fmt))) {
        std::fprintf(stderr, "Error: Failed to initialize default Windows WASAPI endpoints.\n");
        cleanup();
        return 1;
    }

    const WasapiFmt cap_sfmt = detect_format(cap_fmt);
    const WasapiFmt ren_sfmt = detect_format(ren_fmt);
    if (cap_sfmt == WasapiFmt::Unknown || ren_sfmt == WasapiFmt::Unknown) {
        std::fprintf(stderr, "Error: Unsupported WASAPI mix format (cap=%u-bit tag=0x%x, ren=%u-bit tag=0x%x).\n",
                     static_cast<unsigned>(cap_fmt->wBitsPerSample),
                     static_cast<unsigned>(cap_fmt->wFormatTag),
                     static_cast<unsigned>(ren_fmt->wBitsPerSample),
                     static_cast<unsigned>(ren_fmt->wFormatTag));
        cleanup();
        return 1;
    }
    if (cap_fmt->nSamplesPerSec != ren_fmt->nSamplesPerSec) {
        std::fprintf(stderr,
                     "Warning: WASAPI sample rate mismatch (cap=%lu Hz, ren=%lu Hz). Align rates in Windows Sound Settings to avoid pitch drift.\n",
                     static_cast<unsigned long>(cap_fmt->nSamplesPerSec),
                     static_cast<unsigned long>(ren_fmt->nSamplesPerSec));
    }

    const REFERENCE_TIME req_dur = 200000;  // 20 ms shared-mode ring
    if (FAILED(cap_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, req_dur, 0, cap_fmt, nullptr)) ||
        FAILED(ren_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, req_dur, 0, ren_fmt, nullptr)) ||
        FAILED(cap_client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap_svc))) ||
        FAILED(ren_client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&ren_svc)))) {
        std::fprintf(stderr, "Error: Failed to initialize WASAPI shared-mode clients.\n");
        cleanup();
        return 1;
    }

    cfg.sample_rate = static_cast<float>(cap_fmt->nSamplesPerSec);
    vt::TransducerEngine engine;
    engine.configure(cfg);

    UINT32 ren_buf_frames = 0;
    ren_client->GetBufferSize(&ren_buf_frames);

    vt::SpscRing<vt::StereoSample, 16384> ring;
    if (FAILED(cap_client->Start()) || FAILED(ren_client->Start())) {
        std::fprintf(stderr, "Error: Failed to start WASAPI streams.\n");
        cleanup();
        return 1;
    }

    std::signal(SIGINT, handle_sig);
    std::printf("voice-transducer WASAPI running (preset='%s', sr=%lu Hz, cap=%u ch, ren=%u ch). Ctrl+C to quit.\n",
                preset.c_str(),
                static_cast<unsigned long>(cap_fmt->nSamplesPerSec),
                static_cast<unsigned>(cap_fmt->nChannels),
                static_cast<unsigned>(ren_fmt->nChannels));

    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsA("Pro Audio", &task_idx);

    while (!g_quit) {
        UINT32 pkt_frames = 0;
        while (SUCCEEDED(cap_svc->GetNextPacketSize(&pkt_frames)) && pkt_frames > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (SUCCEEDED(cap_svc->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const uint32_t ch = cap_fmt->nChannels;
                for (UINT32 i = 0; i < frames; ++i) {
                    float mono = 0.0f;
                    if (!silent && data != nullptr && ch > 0) {
                        for (uint32_t c = 0; c < ch; ++c) {
                            mono += read_sample(data, static_cast<size_t>(i) * ch + c, cap_sfmt);
                        }
                        mono /= static_cast<float>(ch);
                    }
                    ring.push(engine.process_sample(mono));
                }
                cap_svc->ReleaseBuffer(frames);
            }
        }

        UINT32 padding = 0;
        if (SUCCEEDED(ren_client->GetCurrentPadding(&padding)) && padding < ren_buf_frames) {
            const UINT32 avail = ren_buf_frames - padding;
            BYTE* out_bytes = nullptr;
            if (SUCCEEDED(ren_svc->GetBuffer(avail, &out_bytes)) && out_bytes != nullptr) {
                const uint32_t out_ch = ren_fmt->nChannels;
                for (UINT32 i = 0; i < avail; ++i) {
                    vt::StereoSample s{};
                    if (!ring.pop(s)) {
                        s = vt::StereoSample{};
                    }
                    if (out_ch == 1) {
                        write_sample(out_bytes, i, 0.5f * (s.l + s.r), ren_sfmt);
                    } else if (out_ch >= 2) {
                        write_sample(out_bytes, static_cast<size_t>(i) * out_ch, s.l, ren_sfmt);
                        write_sample(out_bytes, static_cast<size_t>(i) * out_ch + 1, s.r, ren_sfmt);
                        for (uint32_t c = 2; c < out_ch; ++c) {
                            write_sample(out_bytes, static_cast<size_t>(i) * out_ch + c, 0.0f, ren_sfmt);
                        }
                    }
                }
                ren_svc->ReleaseBuffer(avail, 0);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    cleanup();
    return 0;
}

#else
#include <cstdio>
int main() {
    std::fprintf(stderr, "windows_wasapi_main.cpp is Windows-only.\n");
    return 1;
}
#endif
