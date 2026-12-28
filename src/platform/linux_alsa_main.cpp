// Zero-dependency Linux ALSA live audio host wrapping libdsp TransducerEngine with device discovery and channel isolation.

#if defined(__linux__)

#include <alsa/asoundlib.h>

#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"
#include "dsp/vt_c_api.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

volatile std::sig_atomic_t g_quit = 0;

void handle_sig(int) {
    g_quit = 1;
}

bool parse_double_strict(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parse_u32_strict(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '-' || s[0] == '+') return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || v > 0xFFFFFFFFul) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

void list_alsa_devices() {
    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) < 0 || !hints) {
        std::cout << "No ALSA PCM devices found.\n";
        return;
    }
    std::cout << "ALSA PCM Devices (pass via --in / --out):\n";
    for (void** n = hints; *n != nullptr; ++n) {
        char* name = snd_device_name_get_hint(*n, "NAME");
        char* desc = snd_device_name_get_hint(*n, "DESC");
        char* ioid = snd_device_name_get_hint(*n, "IOID");
        if (name && std::strcmp(name, "null") != 0) {
            std::cout << "  " << name;
            if (ioid) std::cout << " [" << ioid << "]";
            if (desc) {
                std::string d(desc);
                std::replace(d.begin(), d.end(), '\n', ' ');
                std::cout << " - " << d;
            }
            std::cout << "\n";
        }
        if (name) std::free(name);
        if (desc) std::free(desc);
        if (ioid) std::free(ioid);
    }
    snd_device_name_free_hint(hints);
}

bool configure_pcm(snd_pcm_t* pcm,
                   const char* role,
                   unsigned int& rate,
                   unsigned int& channels,
                   snd_pcm_uframes_t& period_frames,
                   bool& use_float) {
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    if (snd_pcm_hw_params_any(pcm, hw) < 0) {
        std::cerr << "Error: ALSA " << role << " hw_params_any failed\n";
        return false;
    }
    if (snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) < 0) {
        std::cerr << "Error: ALSA " << role << " failed to set interleaved access\n";
        return false;
    }
    if (snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_FLOAT_LE) == 0) {
        use_float = true;
    } else if (snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) == 0) {
        use_float = false;
    } else {
        std::cerr << "Error: ALSA " << role << " supports neither FLOAT_LE nor S16_LE\n";
        return false;
    }

    unsigned int req_ch = channels;
    if (snd_pcm_hw_params_set_channels_near(pcm, hw, &req_ch) < 0 || req_ch == 0) {
        std::cerr << "Error: ALSA " << role << " failed to negotiate channels\n";
        return false;
    }
    channels = req_ch;

    unsigned int req_rate = rate;
    if (snd_pcm_hw_params_set_rate_near(pcm, hw, &req_rate, nullptr) < 0 || req_rate == 0) {
        std::cerr << "Error: ALSA " << role << " failed to negotiate sample rate\n";
        return false;
    }
    rate = req_rate;

    snd_pcm_uframes_t req_period = period_frames;
    if (snd_pcm_hw_params_set_period_size_near(pcm, hw, &req_period, nullptr) < 0) {
        std::cerr << "Error: ALSA " << role << " failed to negotiate period size\n";
        return false;
    }
    period_frames = req_period;

    snd_pcm_uframes_t req_buf = period_frames * 3;
    (void)snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &req_buf);

    if (snd_pcm_hw_params(pcm, hw) < 0) {
        std::cerr << "Error: ALSA " << role << " snd_pcm_hw_params failed\n";
        return false;
    }
    return true;
}

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n\n"
              << "Zero-dependency Linux ALSA live host for voice-transducer v" << VT_VERSION_STRING << "\n\n"
              << "  --list-devices              List ALSA PCM devices and exit\n"
              << "  --list-presets              List presets with descriptions and exit\n"
              << "  --in <dev>                  ALSA capture device (default: default)\n"
              << "  --out <dev>                 ALSA playback device (default: default)\n"
              << "  --in-ch <1..N|0|all>        Capture channel (default: Ch 1 on multi-ch; 0/all downmixes)\n"
              << "  --sr <hz>                   Requested sample rate (default: 48000)\n"
              << "  --buffer <frames>           Requested ALSA period frames (default: 128)\n"
              << "  --preset <name>             Apply named preset (applied before overrides)\n"
              << "  --voice <name>              saw|sub|keys|harmonic|drone\n"
              << "  --dry-mix <0..1>            Dry voice monitor blend (default: 0.0)\n"
              << "  --input-gain <dB>           Input preamp trim [-24..+36] dB\n"
              << "  --output-trim <dB>          Output trim [-24..+24] dB\n"
              << "  --perc-level <0..2>         Percussion synth bus level\n"
              << "  --tonal-level <0..2>        Tonal synth bus level\n"
              << "  --gate <dB>                 Input noise gate [-90..-6] dB\n"
              << "  --hpf <hz>                  Wind/rumble HPF [5..300] Hz\n"
              << "  --thresh <dB>               Tonal enter threshold [-80..-10] dBFS\n"
              << "  --perc-thresh <scale>       Global percussion threshold scale [0.1..4.0]\n"
              << "  --tonal-only / --perc-only  Disable percussion or tonal path\n"
              << "  --no-duck                   Allow tonal/bass and drums to overlap\n"
              << "  --breath-bypass             Keep breath+formant resonators active while unvoiced\n"
              << "  --version, -V               Print version and exit\n"
              << "  --help, -h                  Show this help message and exit\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string in_dev = "default";
    std::string out_dev = "default";
    std::string preset = "default";
    uint32_t in_ch = 0;
    bool in_ch_explicit = false;
    unsigned int sr = 48000;
    snd_pcm_uframes_t period = 128;
    bool list_devs = false;
    bool list_presets = false;
    vt::EngineConfig cfg{};

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") { print_usage(argv[0]); return 0; }
        if (a == "--version" || a == "-V") { std::cout << "voice-transducer " << VT_VERSION_STRING << "\n"; return 0; }
    }

    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--preset") {
            preset = argv[i + 1];
            if (!vt::apply_preset(preset, cfg)) {
                std::cerr << "Error: unknown preset '" << preset << "'\n";
                return 1;
            }
        }
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "Error: missing value for " << flag << "\n";
                return false;
            }
            dst = argv[++i];
            return true;
        };
        auto need_float = [&](const char* flag, double lo, double hi, float& dst) -> bool {
            std::string v;
            if (!need(flag, v)) return false;
            double d = 0.0;
            if (!parse_double_strict(v, d) || d < lo || d > hi) {
                std::cerr << "Error: invalid " << flag << " value '" << v << "'\n";
                return false;
            }
            dst = static_cast<float>(d);
            return true;
        };

        if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
        else if (arg == "--version" || arg == "-V") { std::cout << "voice-transducer " << VT_VERSION_STRING << "\n"; return 0; }
        else if (arg == "--list-devices") list_devs = true;
        else if (arg == "--list-presets") list_presets = true;
        else if (arg == "--preset") { std::string skip; if (!need("--preset", skip)) return 1; }
        else if (arg == "--in") { if (!need("--in", in_dev)) return 1; }
        else if (arg == "--out") { if (!need("--out", out_dev)) return 1; }
        else if (arg == "--in-ch") {
            std::string v;
            if (!need("--in-ch", v)) return 1;
            in_ch_explicit = true;
            if (v == "all" || v == "0") {
                in_ch = 0;
            } else if (!parse_u32_strict(v, in_ch) || in_ch < 1 || in_ch > 128) {
                std::cerr << "Error: invalid --in-ch '" << v << "' (expected 0, all, or 1..128)\n";
                return 1;
            }
        }
        else if (arg == "--sr") {
            std::string v;
            if (!need("--sr", v)) return 1;
            uint32_t u = 0;
            if (!parse_u32_strict(v, u) || u < 8000 || u > 192000) {
                std::cerr << "Error: invalid --sr '" << v << "'\n";
                return 1;
            }
            sr = u;
        }
        else if (arg == "--buffer") {
            std::string v;
            if (!need("--buffer", v)) return 1;
            uint32_t u = 0;
            if (!parse_u32_strict(v, u) || u < 32 || u > 2048) {
                std::cerr << "Error: invalid --buffer '" << v << "'\n";
                return 1;
            }
            period = u;
        }
        else if (arg == "--voice") {
            std::string v;
            if (!need("--voice", v)) return 1;
            if (!vt::parse_voice_name(v, cfg.voice)) {
                std::cerr << "Error: unknown --voice '" << v << "'\n";
                return 1;
            }
        }
        else if (arg == "--dry-mix") { if (!need_float("--dry-mix", 0.0, 1.0, cfg.dry_mix)) return 1; }
        else if (arg == "--input-gain") {
            float db = 0.0f;
            if (!need_float("--input-gain", -24.0, 36.0, db)) return 1;
            cfg.input_gain = vt::db_to_lin(db);
        }
        else if (arg == "--output-trim") {
            float db = 0.0f;
            if (!need_float("--output-trim", -24.0, 24.0, db)) return 1;
            cfg.output_trim = vt::db_to_lin(db);
        }
        else if (arg == "--perc-level") { if (!need_float("--perc-level", 0.0, 2.0, cfg.perc_level)) return 1; }
        else if (arg == "--tonal-level") { if (!need_float("--tonal-level", 0.0, 2.0, cfg.tonal_level)) return 1; }
        else if (arg == "--gate") { if (!need_float("--gate", -90.0, -6.0, cfg.noise_gate_db)) return 1; }
        else if (arg == "--hpf") { if (!need_float("--hpf", 5.0, 300.0, cfg.wind_hpf_hz)) return 1; }
        else if (arg == "--thresh") {
            if (!need_float("--thresh", -80.0, -10.0, cfg.tonal_enter_db)) return 1;
            cfg.tonal_exit_db = cfg.tonal_enter_db - 4.0f;
        }
        else if (arg == "--perc-thresh") { if (!need_float("--perc-thresh", 0.1, 4.0, cfg.perc_thresh_scale)) return 1; }
        else if (arg == "--tonal-only" || arg == "--no-perc") cfg.tonal_only = true;
        else if (arg == "--perc-only" || arg == "--no-tonal") cfg.perc_only = true;
        else if (arg == "--no-duck") cfg.allow_overlap = true;
        else if (arg == "--breath-bypass") cfg.breath_bypass = true;
        else {
            std::cerr << "Error: unknown argument '" << arg << "'\n";
            return 1;
        }
    }

    if (list_presets) {
        for (const auto& info : vt::list_preset_infos()) {
            std::printf("%-14s - %s\n", info.name, info.description);
        }
        return 0;
    }
    if (list_devs) {
        list_alsa_devices();
        return 0;
    }
    if (cfg.tonal_only && cfg.perc_only) {
        std::cerr << "Error: --tonal-only and --perc-only cannot both be enabled\n";
        return 1;
    }

    snd_pcm_t* cap = nullptr;
    snd_pcm_t* pb = nullptr;
    if (snd_pcm_open(&cap, in_dev.c_str(), SND_PCM_STREAM_CAPTURE, 0) < 0) {
        std::cerr << "Error: unable to open ALSA capture device '" << in_dev << "'\n";
        return 1;
    }
    if (snd_pcm_open(&pb, out_dev.c_str(), SND_PCM_STREAM_PLAYBACK, 0) < 0) {
        std::cerr << "Error: unable to open ALSA playback device '" << out_dev << "'\n";
        snd_pcm_close(cap);
        return 1;
    }

    unsigned int cap_sr = sr, pb_sr = sr;
    unsigned int cap_ch = (in_ch_explicit && in_ch > 2) ? in_ch : 2u;
    unsigned int pb_ch = 2;
    snd_pcm_uframes_t cap_per = period, pb_per = period;
    bool cap_float = true, pb_float = true;

    if (!configure_pcm(cap, "capture", cap_sr, cap_ch, cap_per, cap_float) ||
        !configure_pcm(pb, "playback", pb_sr, pb_ch, pb_per, pb_float)) {
        snd_pcm_close(cap);
        snd_pcm_close(pb);
        return 1;
    }

    if (cap_sr != pb_sr) {
        std::cerr << "Warning: ALSA capture SR (" << cap_sr << " Hz) != playback SR (" << pb_sr << " Hz)\n";
    }

    uint32_t eff_in_ch = in_ch;
    if (!in_ch_explicit && cap_ch >= 2) {
        eff_in_ch = 1;  // Smart default: isolate vocal mic on Ch 1
    } else if (eff_in_ch == 0 && cap_ch > 2) {
        std::cerr << "Warning: downmixing all " << cap_ch << " ALSA input channels (--in-ch all)\n";
    }
    if (eff_in_ch > cap_ch) {
        std::cerr << "Error: --in-ch " << eff_in_ch << " exceeds capture device channels (" << cap_ch << ")\n";
        snd_pcm_close(cap);
        snd_pcm_close(pb);
        return 1;
    }

    cfg.sample_rate = static_cast<float>(cap_sr);
    vt::TransducerEngine engine;
    engine.configure(cfg);

    const snd_pcm_uframes_t blk = std::max<snd_pcm_uframes_t>(16, std::min(cap_per, pb_per));
    std::vector<float> cap_f(blk * cap_ch, 0.0f);
    std::vector<int16_t> cap_s16(blk * cap_ch, 0);
    std::vector<float> pb_f(blk * pb_ch, 0.0f);
    std::vector<int16_t> pb_s16(blk * pb_ch, 0);

    std::signal(SIGINT, handle_sig);
    std::signal(SIGTERM, handle_sig);

    std::cout << "voice-transducer ALSA v" << VT_VERSION_STRING << " running (preset='" << preset
              << "', " << cap_sr << " Hz, period=" << blk << ")\n"
              << "  in : " << in_dev << " (" << cap_ch << "ch, "
              << (eff_in_ch > 0 ? ("ch " + std::to_string(eff_in_ch)) : "all ch downmix") << ")\n"
              << "  out: " << out_dev << " (" << pb_ch << "ch)\n"
              << "Ctrl+C to stop.\n" << std::flush;

    (void)snd_pcm_prepare(cap);
    (void)snd_pcm_prepare(pb);

    while (!g_quit) {
        snd_pcm_sframes_t got = cap_float
                                    ? snd_pcm_readi(cap, cap_f.data(), blk)
                                    : snd_pcm_readi(cap, cap_s16.data(), blk);
        if (got < 0) {
            if (got == -EAGAIN || got == -EINTR) continue;
            got = snd_pcm_recover(cap, static_cast<int>(got), 1);
            if (got < 0) {
                std::cerr << "Error: ALSA capture failed: " << snd_strerror(static_cast<int>(got)) << "\n";
                break;
            }
            continue;
        }
        const size_t frames = static_cast<size_t>(got);
        for (size_t i = 0; i < frames; ++i) {
            float mono = 0.0f;
            if (eff_in_ch >= 1) {
                const size_t idx = i * cap_ch + (eff_in_ch - 1);
                mono = cap_float ? cap_f[idx] : (static_cast<float>(cap_s16[idx]) / 32768.0f);
            } else {
                for (unsigned int c = 0; c < cap_ch; ++c) {
                    const size_t idx = i * cap_ch + c;
                    mono += cap_float ? cap_f[idx] : (static_cast<float>(cap_s16[idx]) / 32768.0f);
                }
                mono /= static_cast<float>(cap_ch);
            }
            const vt::StereoSample s = engine.process_sample(mono);
            if (pb_float) {
                if (pb_ch >= 2) {
                    pb_f[i * pb_ch] = s.l;
                    pb_f[i * pb_ch + 1] = s.r;
                    for (unsigned int c = 2; c < pb_ch; ++c) pb_f[i * pb_ch + c] = 0.0f;
                } else {
                    pb_f[i] = 0.5f * (s.l + s.r);
                }
            } else {
                const auto to_s16 = [](float x) -> int16_t {
                    return static_cast<int16_t>(std::lround(vt::clampf(x, -1.0f, 1.0f) * 32767.0f));
                };
                if (pb_ch >= 2) {
                    pb_s16[i * pb_ch] = to_s16(s.l);
                    pb_s16[i * pb_ch + 1] = to_s16(s.r);
                    for (unsigned int c = 2; c < pb_ch; ++c) pb_s16[i * pb_ch + c] = 0;
                } else {
                    pb_s16[i] = to_s16(0.5f * (s.l + s.r));
                }
            }
        }

        size_t sent_total = 0;
        while (sent_total < frames && !g_quit) {
            const void* ptr = pb_float
                                  ? static_cast<const void*>(pb_f.data() + sent_total * pb_ch)
                                  : static_cast<const void*>(pb_s16.data() + sent_total * pb_ch);
            snd_pcm_sframes_t put = snd_pcm_writei(pb, ptr, frames - sent_total);
            if (put < 0) {
                if (put == -EAGAIN || put == -EINTR) continue;
                put = snd_pcm_recover(pb, static_cast<int>(put), 1);
                if (put < 0) {
                    std::cerr << "Error: ALSA playback failed: " << snd_strerror(static_cast<int>(put)) << "\n";
                    g_quit = 1;
                    break;
                }
                break;
            }
            sent_total += static_cast<size_t>(put);
        }
    }

    snd_pcm_drop(cap);
    snd_pcm_drain(pb);
    snd_pcm_close(cap);
    snd_pcm_close(pb);
    return 0;
}

#endif  // __linux__
