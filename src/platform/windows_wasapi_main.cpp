// Windows WASAPI (shared-mode) live host wrapping libdsp TransducerEngine with device selection, channel routing, and lock-free winmm MIDI output.

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <propsys.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmsystem.h>

#include "dsp/presets.hpp"
#include "dsp/spsc_ring.hpp"
#include "dsp/transducer_engine.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

namespace {

// PKEY_Device_FriendlyName ({a45c254e-df1c-4efd-8020-67d146a850e0}, pid 14) defined locally to avoid extra propsys/initguid link deps.
static constexpr PROPERTYKEY kVtDeviceFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
    14
};

constexpr uint8_t kKickNote = 36;
constexpr uint8_t kSnareNote = 38;
constexpr uint8_t kHatNote = 42;
constexpr float kMidiRetriggerSt = 2.0f;

volatile std::sig_atomic_t g_quit = 0;

void handle_sig(int) {
    g_quit = 1;
}

BOOL WINAPI handle_console_ctrl(DWORD ctrl_type) {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
            g_quit = 1;
            return TRUE;
        default:
            return FALSE;
    }
}

template <typename T>
void safe_release(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string wide_to_utf8(const wchar_t* ws) {
    if (ws == nullptr || ws[0] == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    const int written = WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), needed, nullptr, nullptr);
    if (written <= 1) {
        return {};
    }
    out.resize(static_cast<size_t>(written - 1));
    return out;
}

bool parse_double_strict(const std::string& s, double& out) {
    if (s.empty() || std::isspace(static_cast<unsigned char>(s[0]))) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const double val = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0' || errno == ERANGE || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

bool parse_u32_strict(const std::string& s, uint32_t& out) {
    if (s.empty() || !std::isdigit(static_cast<unsigned char>(s[0]))) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long val = std::strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || errno == ERANGE || val > 0xFFFFFFFFul) {
        return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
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

std::string get_device_friendly_name(IMMDevice* dev) {
    if (dev == nullptr) {
        return "(unknown)";
    }
    IPropertyStore* store = nullptr;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &store)) || store == nullptr) {
        return "(unknown)";
    }
    PROPVARIANT prop;
    PropVariantInit(&prop);
    std::string name = "(unknown)";
    if (SUCCEEDED(store->GetValue(kVtDeviceFriendlyName, &prop))) {
        if (prop.vt == VT_LPWSTR && prop.pwszVal != nullptr) {
            std::string utf8 = wide_to_utf8(prop.pwszVal);
            if (!utf8.empty()) {
                name = std::move(utf8);
            }
        }
        PropVariantClear(&prop);
    }
    safe_release(store);
    return name;
}

void print_endpoint_group(IMMDeviceEnumerator* enumerator, EDataFlow flow, const char* label) {
    std::printf("%s:\n", label);

    LPWSTR def_id = nullptr;
    IMMDevice* def_dev = nullptr;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &def_dev)) && def_dev != nullptr) {
        def_dev->GetId(&def_id);
    }
    safe_release(def_dev);

    IMMDeviceCollection* col = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col)) || col == nullptr) {
        if (def_id != nullptr) CoTaskMemFree(def_id);
        std::printf("  (none)\n");
        return;
    }

    UINT count = 0;
    col->GetCount(&count);
    if (count == 0) {
        std::printf("  (none)\n");
    }
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev)) || dev == nullptr) {
            continue;
        }
        const std::string name = get_device_friendly_name(dev);

        bool is_default = false;
        LPWSTR dev_id = nullptr;
        if (SUCCEEDED(dev->GetId(&dev_id)) && dev_id != nullptr) {
            if (def_id != nullptr && std::wcscmp(dev_id, def_id) == 0) {
                is_default = true;
            }
            CoTaskMemFree(dev_id);
        }

        UINT channels = 0;
        ULONG sr = 0;
        IAudioClient* client = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(&client))) &&
            client != nullptr) {
            WAVEFORMATEX* fmt = nullptr;
            if (SUCCEEDED(client->GetMixFormat(&fmt)) && fmt != nullptr) {
                channels = fmt->nChannels;
                sr = fmt->nSamplesPerSec;
                CoTaskMemFree(fmt);
            }
        }
        safe_release(client);
        safe_release(dev);

        if (sr > 0) {
            std::printf("  [%u] %s (%u ch, %lu Hz)%s\n",
                        static_cast<unsigned>(i), name.c_str(),
                        static_cast<unsigned>(channels), static_cast<unsigned long>(sr),
                        is_default ? " (default)" : "");
        } else {
            std::printf("  [%u] %s%s\n",
                        static_cast<unsigned>(i), name.c_str(),
                        is_default ? " (default)" : "");
        }
    }

    safe_release(col);
    if (def_id != nullptr) CoTaskMemFree(def_id);
}

bool select_audio_endpoint(IMMDeviceEnumerator* enumerator,
                           EDataFlow flow,
                           const std::string& query,
                           const char* role,
                           IMMDevice** out_dev,
                           std::string& out_name) {
    *out_dev = nullptr;
    if (query.empty()) {
        if (FAILED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, out_dev)) || *out_dev == nullptr) {
            std::fprintf(stderr, "Error: Failed to open default %s endpoint.\n", role);
            return false;
        }
        out_name = get_device_friendly_name(*out_dev);
        return true;
    }

    IMMDeviceCollection* col = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col)) || col == nullptr) {
        std::fprintf(stderr, "Error: Failed to enumerate %s endpoints.\n", role);
        return false;
    }

    UINT count = 0;
    col->GetCount(&count);
    const std::string q_low = to_lower_ascii(query);

    UINT exact_idx = count;
    UINT sub_idx = count;
    std::vector<std::string> names;
    names.reserve(count);

    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev)) || dev == nullptr) {
            names.emplace_back();
            continue;
        }
        std::string name = get_device_friendly_name(dev);
        safe_release(dev);
        const std::string n_low = to_lower_ascii(name);
        if (exact_idx == count && n_low == q_low) {
            exact_idx = i;
        }
        if (sub_idx == count && n_low.find(q_low) != std::string::npos) {
            sub_idx = i;
        }
        names.push_back(std::move(name));
    }

    UINT chosen = (exact_idx < count) ? exact_idx : sub_idx;
    if (chosen == count) {
        uint32_t parsed_idx = 0;
        if (parse_u32_strict(query, parsed_idx) && parsed_idx < count) {
            chosen = static_cast<UINT>(parsed_idx);
        }
    }

    if (chosen >= count) {
        std::fprintf(stderr, "Error: No active %s device matching '%s'. Run --list-devices to inspect.\n",
                     role, query.c_str());
        safe_release(col);
        return false;
    }

    if (FAILED(col->Item(chosen, out_dev)) || *out_dev == nullptr) {
        std::fprintf(stderr, "Error: Failed to retrieve %s device [%u].\n", role, static_cast<unsigned>(chosen));
        safe_release(col);
        return false;
    }
    out_name = names[chosen];
    safe_release(col);
    return true;
}

void print_midi_devices() {
    std::printf("MIDI Outputs:\n");
    const UINT out_count = midiOutGetNumDevs();
    if (out_count == 0) {
        std::printf("  (none)\n");
    }
    for (UINT i = 0; i < out_count; ++i) {
        MIDIOUTCAPSW caps{};
        if (midiOutGetDevCapsW(i, &caps, static_cast<UINT>(sizeof(caps))) == MMSYSERR_NOERROR) {
            std::printf("  [%u] %s\n", static_cast<unsigned>(i), wide_to_utf8(caps.szPname).c_str());
        }
    }

    std::printf("MIDI Inputs:\n");
    const UINT in_count = midiInGetNumDevs();
    if (in_count == 0) {
        std::printf("  (none)\n");
    }
    for (UINT i = 0; i < in_count; ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, static_cast<UINT>(sizeof(caps))) == MMSYSERR_NOERROR) {
            std::printf("  [%u] %s\n", static_cast<unsigned>(i), wide_to_utf8(caps.szPname).c_str());
        }
    }
}

bool open_midi_output(const std::string& query, HMIDIOUT* out_handle, std::string& out_name) {
    *out_handle = nullptr;
    const UINT count = midiOutGetNumDevs();
    if (count == 0) {
        std::fprintf(stderr, "Error: No Windows MIDI output ports available.\n");
        return false;
    }

    const std::string q_low = to_lower_ascii(query);
    UINT exact_idx = count;
    UINT sub_idx = count;
    std::vector<std::string> names;
    names.reserve(count);

    for (UINT i = 0; i < count; ++i) {
        MIDIOUTCAPSW caps{};
        std::string name;
        if (midiOutGetDevCapsW(i, &caps, static_cast<UINT>(sizeof(caps))) == MMSYSERR_NOERROR) {
            name = wide_to_utf8(caps.szPname);
        }
        const std::string n_low = to_lower_ascii(name);
        if (exact_idx == count && !name.empty() && n_low == q_low) {
            exact_idx = i;
        }
        if (sub_idx == count && !name.empty() && n_low.find(q_low) != std::string::npos) {
            sub_idx = i;
        }
        names.push_back(std::move(name));
    }

    UINT chosen = (exact_idx < count) ? exact_idx : sub_idx;
    if (chosen == count) {
        uint32_t parsed_idx = 0;
        if (parse_u32_strict(query, parsed_idx) && parsed_idx < count) {
            chosen = static_cast<UINT>(parsed_idx);
        }
    }
    if (chosen >= count) {
        std::fprintf(stderr, "Error: No MIDI output port matching '%s'. Run --list-midi to inspect.\n",
                     query.c_str());
        return false;
    }

    const MMRESULT mr = midiOutOpen(out_handle, chosen, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR || *out_handle == nullptr) {
        std::fprintf(stderr, "Error: midiOutOpen failed for '%s' (MMRESULT=%u).\n",
                     names[chosen].c_str(), static_cast<unsigned>(mr));
        *out_handle = nullptr;
        return false;
    }
    out_name = names[chosen];
    return true;
}

inline DWORD pack_midi_msg(uint8_t status, uint8_t d1, uint8_t d2) noexcept {
    return static_cast<DWORD>(status) |
           (static_cast<DWORD>(d1 & 0x7Fu) << 8) |
           (static_cast<DWORD>(d2 & 0x7Fu) << 16);
}

void print_usage(const char* prog) {
    std::printf(
        "Usage: %s [options]\n"
        "Zero-dependency Windows WASAPI shared-mode live host for voice-transducer.\n\n"
        "  --list-devices              List active WASAPI capture and render devices\n"
        "  --list-midi                 List winmm MIDI input and output ports\n"
        "  --list-presets              List presets with descriptions\n"
        "  --in <substr|index>         Select capture device (default: system default)\n"
        "  --out <substr|index>        Select render device (default: system default)\n"
        "  --in-ch <1..N|0|all>        Capture channel (default: Ch 1 on multi-ch; 0/all downmixes)\n"
        "  --midi-out <substr|index>   Emit drum (ch 1) & tonal MIDI via winmm\n"
        "  --preset <name>             Apply named preset (applied before overrides)\n"
        "  --dry-mix <0..1>            Dry voice monitor blend (default: 0.0)\n"
        "  --input-gain <dB>           Input preamp trim [-24..+36] dB (default: 0)\n"
        "  --help, -h                  Show this help message\n",
        prog);
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string preset = "default";
    std::string in_query;
    std::string out_query;
    std::string midi_out_query;
    uint32_t in_ch = 0;
    bool in_ch_explicit = false;
    bool list_devices = false;
    bool list_midi = false;
    bool list_presets = false;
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
        auto need = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Error: missing value for %s\n", flag);
                return false;
            }
            dst = argv[++i];
            return true;
        };

        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else if (arg == "--list-presets") {
            list_presets = true;
        } else if (arg == "--list-devices") {
            list_devices = true;
        } else if (arg == "--list-midi") {
            list_midi = true;
        } else if (arg == "--preset") {
            std::string skip;
            if (!need("--preset", skip)) return 1;
        } else if (arg == "--in") {
            if (!need("--in", in_query)) return 1;
        } else if (arg == "--out") {
            if (!need("--out", out_query)) return 1;
        } else if (arg == "--midi-out") {
            if (!need("--midi-out", midi_out_query)) return 1;
        } else if (arg == "--in-ch") {
            std::string val;
            if (!need("--in-ch", val)) return 1;
            in_ch_explicit = true;
            if (val == "all" || val == "0") {
                in_ch = 0;
            } else if (!parse_u32_strict(val, in_ch) || in_ch < 1 || in_ch > 128) {
                std::fprintf(stderr, "Error: invalid --in-ch value '%s' (expected 0, all, or 1..128)\n", val.c_str());
                return 1;
            }
        } else if (arg == "--dry-mix") {
            std::string val;
            if (!need("--dry-mix", val)) return 1;
            double d = 0.0;
            if (!parse_double_strict(val, d) || d < 0.0 || d > 1.0) {
                std::fprintf(stderr, "Error: invalid --dry-mix value '%s' (expected 0..1)\n", val.c_str());
                return 1;
            }
            cfg.dry_mix = static_cast<float>(d);
        } else if (arg == "--input-gain") {
            std::string val;
            if (!need("--input-gain", val)) return 1;
            double d = 0.0;
            if (!parse_double_strict(val, d) || d < -24.0 || d > 36.0) {
                std::fprintf(stderr, "Error: invalid --input-gain value '%s' (expected -24..36)\n", val.c_str());
                return 1;
            }
            cfg.input_gain = vt::db_to_lin(static_cast<float>(d));
        } else {
            std::fprintf(stderr, "Error: unknown argument '%s'\n", arg.c_str());
            return 1;
        }
    }

    if (list_presets) {
        for (const auto& info : vt::list_preset_infos()) {
            std::printf("%-14s - %s\n", info.name, info.description);
        }
        return 0;
    }
    if (list_midi) {
        print_midi_devices();
        return 0;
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
    HMIDIOUT midi_handle = nullptr;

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
        if (midi_handle != nullptr) {
            midiOutClose(midi_handle);
            midi_handle = nullptr;
        }
        CoUninitialize();
    };

    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || enumerator == nullptr) {
        std::fprintf(stderr, "Error: Failed to create MMDeviceEnumerator (0x%08lx).\n",
                     static_cast<unsigned long>(hr));
        cleanup();
        return 1;
    }

    if (list_devices) {
        print_endpoint_group(enumerator, eCapture, "Capture Devices (--in)");
        print_endpoint_group(enumerator, eRender, "Render Devices (--out)");
        cleanup();
        return 0;
    }

    std::string cap_name;
    std::string ren_name;
    if (!select_audio_endpoint(enumerator, eCapture, in_query, "capture", &cap_dev, cap_name) ||
        !select_audio_endpoint(enumerator, eRender, out_query, "render", &ren_dev, ren_name)) {
        cleanup();
        return 1;
    }

    if (FAILED(cap_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&cap_client))) ||
        FAILED(ren_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ren_client))) ||
        FAILED(cap_client->GetMixFormat(&cap_fmt)) ||
        FAILED(ren_client->GetMixFormat(&ren_fmt))) {
        std::fprintf(stderr, "Error: Failed to activate selected Windows WASAPI endpoints.\n");
        cleanup();
        return 1;
    }

    if (cap_fmt == nullptr || ren_fmt == nullptr ||
        cap_fmt->nChannels == 0 || ren_fmt->nChannels == 0 ||
        cap_fmt->nSamplesPerSec == 0 || ren_fmt->nSamplesPerSec == 0) {
        std::fprintf(stderr, "Error: Invalid WASAPI mix format returned by endpoint.\n");
        cleanup();
        return 1;
    }

    if (!in_ch_explicit && cap_fmt->nChannels >= 2) {
        in_ch = 1;  // Smart default: isolate vocal mic on Channel 1 instead of summing all channels.
        std::fprintf(stderr, "Info: Defaulting capture to Channel 1 on '%s' (%u ch). Pass --in-ch 0 (or all) to downmix.\n",
                     cap_name.c_str(), static_cast<unsigned>(cap_fmt->nChannels));
    } else if (in_ch == 0 && cap_fmt->nChannels > 2) {
        std::fprintf(stderr, "Warning: Mono-summing %u input channels on '%s' (--in-ch all).\n",
                     static_cast<unsigned>(cap_fmt->nChannels), cap_name.c_str());
    }
    if (in_ch > static_cast<uint32_t>(cap_fmt->nChannels)) {
        std::fprintf(stderr, "Error: Requested --in-ch %u exceeds capture device channels (%u).\n",
                     static_cast<unsigned>(in_ch), static_cast<unsigned>(cap_fmt->nChannels));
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

    std::string midi_name;
    if (!midi_out_query.empty() && !open_midi_output(midi_out_query, &midi_handle, midi_name)) {
        cleanup();
        return 1;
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
    vt::SpscRing<DWORD, 512> midi_ring;
    std::atomic<bool> midi_stop{false};
    std::thread midi_thread;
    if (midi_handle != nullptr) {
        midi_thread = std::thread([&]() {
            DWORD msg = 0;
            while (!midi_stop.load(std::memory_order_acquire)) {
                while (midi_ring.pop(msg)) {
                    midiOutShortMsg(midi_handle, msg);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            while (midi_ring.pop(msg)) {
                midiOutShortMsg(midi_handle, msg);
            }
        });
    }

    if (FAILED(cap_client->Start()) || FAILED(ren_client->Start())) {
        std::fprintf(stderr, "Error: Failed to start WASAPI streams.\n");
        midi_stop.store(true, std::memory_order_release);
        if (midi_thread.joinable()) midi_thread.join();
        cleanup();
        return 1;
    }

    std::signal(SIGINT, handle_sig);
    SetConsoleCtrlHandler(handle_console_ctrl, TRUE);
    std::printf("voice-transducer WASAPI running (preset='%s', sr=%lu Hz)\n",
                preset.c_str(), static_cast<unsigned long>(cap_fmt->nSamplesPerSec));
    const std::string ch_desc = (in_ch > 0) ? ("ch " + std::to_string(in_ch)) : "mono mix";
    std::printf("  in : %s (%u ch, %s)\n",
                cap_name.c_str(),
                static_cast<unsigned>(cap_fmt->nChannels),
                ch_desc.c_str());
    std::printf("  out: %s (%u ch)\n",
                ren_name.c_str(),
                static_cast<unsigned>(ren_fmt->nChannels));
    if (midi_handle != nullptr) {
        std::printf("  midi: %s (ch 1; K=%u S=%u H=%u)\n",
                    midi_name.c_str(),
                    static_cast<unsigned>(kKickNote),
                    static_cast<unsigned>(kSnareNote),
                    static_cast<unsigned>(kHatNote));
    }
    std::printf("Ctrl+C to quit.\n");

    const int gate_off_frames = static_cast<int>(0.025 * static_cast<double>(cap_fmt->nSamplesPerSec));
    int kick_off_rem = 0;
    int snare_off_rem = 0;
    int hat_off_rem = 0;
    bool tonal_active = false;
    uint8_t tonal_note = 0;
    uint32_t tonal_tick_frames = 0;
    uint32_t midi_cc_decim = 0;
    const uint32_t ch_idx = (in_ch >= 1) ? (in_ch - 1) : 0;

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
                        if (in_ch >= 1) {
                            mono = read_sample(data, static_cast<size_t>(i) * ch + ch_idx, cap_sfmt);
                        } else {
                            for (uint32_t c = 0; c < ch; ++c) {
                                mono += read_sample(data, static_cast<size_t>(i) * ch + c, cap_sfmt);
                            }
                            mono /= static_cast<float>(ch);
                        }
                    }
                    ring.push(engine.process_sample(mono));

                    if (midi_handle != nullptr) {
                        const auto& pf = engine.last_percussion();
                        if (pf.triggered) {
                            const uint8_t vel = static_cast<uint8_t>(std::clamp(std::lround(pf.velocity * 127.0f), 1L, 127L));
                            if (pf.drum == vt::DrumClass::Kick) {
                                midi_ring.push(pack_midi_msg(0x90u, kKickNote, vel));
                                kick_off_rem = gate_off_frames;
                            } else if (pf.drum == vt::DrumClass::Snare) {
                                midi_ring.push(pack_midi_msg(0x90u, kSnareNote, vel));
                                snare_off_rem = gate_off_frames;
                            } else if (pf.drum == vt::DrumClass::HiHat) {
                                midi_ring.push(pack_midi_msg(0x90u, kHatNote, vel));
                                hat_off_rem = gate_off_frames;
                            }
                        }
                        if (kick_off_rem > 0 && --kick_off_rem == 0) {
                            midi_ring.push(pack_midi_msg(0x80u, kKickNote, 0));
                        }
                        if (snare_off_rem > 0 && --snare_off_rem == 0) {
                            midi_ring.push(pack_midi_msg(0x80u, kSnareNote, 0));
                        }
                        if (hat_off_rem > 0 && --hat_off_rem == 0) {
                            midi_ring.push(pack_midi_msg(0x80u, kHatNote, 0));
                        }

                        if (++tonal_tick_frames >= 64) {
                            tonal_tick_frames = 0;
                            const auto& tf = engine.last_tonal();
                            const bool tonal_enabled = !cfg.perc_only && !cfg.bypass && !cfg.tonal_mute;
                            if ((!tonal_enabled || !tf.voiced) && tonal_active) {
                                midi_ring.push(pack_midi_msg(0x80u, tonal_note, 0));
                                tonal_active = false;
                            } else if (tonal_enabled && tf.voiced) {
                                const float f_midi = 69.0f + 12.0f * std::log2(std::max(tf.f0_hz, 20.0f) / 440.0f);
                                if (!tonal_active) {
                                    const uint8_t note = static_cast<uint8_t>(std::clamp(std::lround(f_midi), 0L, 127L));
                                    const uint8_t vel = static_cast<uint8_t>(std::clamp(std::lround(tf.env * 255.0f), 1L, 127L));
                                    midi_ring.push(pack_midi_msg(0xE0u, 0x00u, 0x40u));  // center pitch bend
                                    midi_ring.push(pack_midi_msg(0x90u, note, vel));
                                    tonal_note = note;
                                    tonal_active = true;
                                    midi_cc_decim = 0;
                                } else if (std::abs(f_midi - static_cast<float>(tonal_note)) > kMidiRetriggerSt) {
                                    const uint8_t new_note = static_cast<uint8_t>(std::clamp(std::lround(f_midi), 0L, 127L));
                                    const uint8_t vel = static_cast<uint8_t>(std::clamp(std::lround(tf.env * 255.0f), 1L, 127L));
                                    midi_ring.push(pack_midi_msg(0x80u, tonal_note, 0));
                                    midi_ring.push(pack_midi_msg(0xE0u, 0x00u, 0x40u));  // center pitch bend
                                    midi_ring.push(pack_midi_msg(0x90u, new_note, vel));
                                    tonal_note = new_note;
                                    midi_cc_decim = 0;
                                } else if (++midi_cc_decim >= 4) {
                                    midi_cc_decim = 0;
                                    const float bend_semi = std::clamp(f_midi - static_cast<float>(tonal_note), -2.0f, 2.0f);
                                    const uint32_t bend_14 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(8192.0f + bend_semi * 4096.0f)), 0, 16383));
                                    midi_ring.push(pack_midi_msg(
                                        0xE0u,
                                        static_cast<uint8_t>(bend_14 & 0x7Fu),
                                        static_cast<uint8_t>((bend_14 >> 7) & 0x7Fu)));
                                    const uint8_t expr = static_cast<uint8_t>(std::clamp(std::lround(tf.env * 254.0f), 0L, 127L));
                                    midi_ring.push(pack_midi_msg(0xB0u, 11, expr));
                                    const uint8_t breath = static_cast<uint8_t>(std::clamp(std::lround(tf.noisiness * 127.0f), 0L, 127L));
                                    midi_ring.push(pack_midi_msg(0xB0u, 2, breath));
                                }
                            }
                        }
                    }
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
    SetConsoleCtrlHandler(handle_console_ctrl, FALSE);
    midi_stop.store(true, std::memory_order_release);
    if (midi_thread.joinable()) midi_thread.join();
    if (midi_handle != nullptr) {
        if (tonal_active) midiOutShortMsg(midi_handle, pack_midi_msg(0x80u, tonal_note, 0));
        if (kick_off_rem > 0) midiOutShortMsg(midi_handle, pack_midi_msg(0x80u, kKickNote, 0));
        if (snare_off_rem > 0) midiOutShortMsg(midi_handle, pack_midi_msg(0x80u, kSnareNote, 0));
        if (hat_off_rem > 0) midiOutShortMsg(midi_handle, pack_midi_msg(0x80u, kHatNote, 0));
    }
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
