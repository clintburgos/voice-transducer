// Parses device/buffer/routing flags, runs the live audio engine, and reports real-time latency and xrun statistics on the main thread.

#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handle_signal(int /*sig*/) {
    g_stop_requested = 1;
}

void install_signal_handlers() {
    struct sigaction sa{};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
}

void print_usage(std::ostream& os, const char* prog) {
    os << "Usage: " << prog << " [options]\n\n"
       << "Live Voice & Beatbox Musical Transducer (CoreAudio AUHAL)\n\n"
       << "Options:\n"
       << "  --list-devices          List CoreAudio devices and exit\n"
       << "  --in <id|substr>        Input microphone device (default: system default input)\n"
       << "  --out <id|substr>       Primary monitoring output (default: system default output)\n"
       << "  --aux-out <id|substr>   Optional auxiliary output (e.g. \"BlackHole 16ch\")\n"
       << "  --buffer <frames>       Requested AUHAL buffer frames [32..512] (default: 64)\n"
       << "  --sr <hz>               Requested nominal sample rate [44100|48000] (default: 48000)\n"
       << "  --dry-mix <0..1>        Dry monitor blend [0.0..1.0] (default: 0.0)\n"
       << "  --help, -h              Show this help message and exit\n";
}

bool parse_uint32_strict(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '-' || s[0] == '+') {
        return false;
    }
    char* end = nullptr;
    const unsigned long val = std::strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || val > 0xFFFFFFFFul) {
        return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
}

bool parse_double_strict(const std::string& s, double& out) {
    if (s.empty()) {
        return false;
    }
    char* end = nullptr;
    const double val = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0' || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

struct CliOptions {
    bool list_devices = false;
    bool help = false;
    std::string in_query;
    std::string out_query;
    std::optional<std::string> aux_out_query;
    uint32_t buffer_frames = 64;
    double sample_rate = 48000.0;
    float dry_mix = 0.0f;
};

bool parse_args(int argc, char* argv[], CliOptions& opts, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_value = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= argc) {
                err = std::string("Missing value for ") + flag;
                return false;
            }
            dst = argv[++i];
            return true;
        };

        if (arg == "--list-devices") {
            opts.list_devices = true;
        } else if (arg == "--help" || arg == "-h") {
            opts.help = true;
        } else if (arg == "--in") {
            if (!need_value("--in", opts.in_query)) {
                return false;
            }
        } else if (arg == "--out") {
            if (!need_value("--out", opts.out_query)) {
                return false;
            }
        } else if (arg == "--aux-out") {
            std::string val;
            if (!need_value("--aux-out", val)) {
                return false;
            }
            opts.aux_out_query = val;
        } else if (arg == "--buffer") {
            std::string val;
            if (!need_value("--buffer", val)) {
                return false;
            }
            uint32_t frames = 0;
            if (!parse_uint32_strict(val, frames) || frames < 32 || frames > 512) {
                err = "Invalid --buffer value '" + val + "': expected integer in [32, 512]";
                return false;
            }
            opts.buffer_frames = frames;
        } else if (arg == "--sr") {
            std::string val;
            if (!need_value("--sr", val)) {
                return false;
            }
            double sr = 0.0;
            if (!parse_double_strict(val, sr) || (std::abs(sr - 44100.0) > 0.5 && std::abs(sr - 48000.0) > 0.5)) {
                err = "Invalid --sr value '" + val + "': expected 44100 or 48000";
                return false;
            }
            opts.sample_rate = (std::abs(sr - 44100.0) <= 0.5) ? 44100.0 : 48000.0;
        } else if (arg == "--dry-mix") {
            std::string val;
            if (!need_value("--dry-mix", val)) {
                return false;
            }
            double mix = 0.0;
            if (!parse_double_strict(val, mix) || mix < 0.0 || mix > 1.0) {
                err = "Invalid --dry-mix value '" + val + "': expected float in [0.0, 1.0]";
                return false;
            }
            opts.dry_mix = static_cast<float>(mix);
        } else {
            err = "Unknown argument: " + arg;
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    CliOptions opts;
    std::string parse_err;
    if (!parse_args(argc, argv, opts, parse_err)) {
        std::cerr << "Error: " << parse_err << "\n\n";
        print_usage(std::cerr, argv[0]);
        return 1;
    }

    if (opts.help) {
        print_usage(std::cout, argv[0]);
        return 0;
    }

    const std::vector<vt::AudioDeviceInfo> devices = vt::enumerate_devices();
    if (opts.list_devices) {
        vt::print_device_list(devices, std::cout);
        return 0;
    }

    const auto in_dev = vt::resolve_device(devices, opts.in_query, true, false);
    if (!in_dev.has_value()) {
        std::cerr << "Error: Unable to resolve input device"
                  << (opts.in_query.empty() ? "" : (" matching '" + opts.in_query + "'"))
                  << ". Run --list-devices to inspect available devices.\n";
        return 1;
    }

    const auto out_dev = vt::resolve_device(devices, opts.out_query, false, true);
    if (!out_dev.has_value()) {
        std::cerr << "Error: Unable to resolve primary output device"
                  << (opts.out_query.empty() ? "" : (" matching '" + opts.out_query + "'"))
                  << ". Run --list-devices to inspect available devices.\n";
        return 1;
    }

    std::optional<vt::AudioDeviceInfo> aux_dev;
    if (opts.aux_out_query.has_value()) {
        if (opts.aux_out_query->empty()) {
            std::cerr << "Error: --aux-out cannot be empty.\n";
            return 1;
        }
        aux_dev = vt::resolve_device(devices, *opts.aux_out_query, false, true);
        if (!aux_dev.has_value()) {
            std::cerr << "Error: Unable to resolve auxiliary output device matching '"
                      << *opts.aux_out_query
                      << "'. Run --list-devices to inspect available devices.\n";
            return 1;
        }
    }

    vt::AuhalConfig cfg;
    cfg.input_device = *in_dev;
    cfg.output_device = *out_dev;
    cfg.aux_output_device = aux_dev;
    cfg.buffer_frames = opts.buffer_frames;
    cfg.sample_rate = opts.sample_rate;
    cfg.dry_mix = opts.dry_mix;

    install_signal_handlers();

    vt::AuhalEngine engine;
    std::string start_err;
    if (!engine.start(cfg, start_err)) {
        std::cerr << "Error starting audio engine: " << start_err << "\n";
        return 1;
    }

    const vt::AuhalStats init_stats = engine.snapshot_stats();
    const double in_ms = 1000.0 * static_cast<double>(init_stats.actual_in_frames) / init_stats.actual_in_sr;
    const double prefill_ms = 1000.0 * static_cast<double>(init_stats.target_prefill_primary) / init_stats.engine_sr;
    const double out_ms = 1000.0 * static_cast<double>(init_stats.actual_out_frames) / init_stats.actual_out_sr;

    std::cout << std::fixed << std::setprecision(2)
              << "voice-transducer running (Ctrl+C to stop)\n"
              << "  Input   : [" << in_dev->id << "] " << in_dev->name
              << " (" << in_dev->input_channels << "ch, " << init_stats.actual_in_sr
              << " Hz, " << init_stats.actual_in_frames << " frames)\n"
              << "  Primary : [" << out_dev->id << "] " << out_dev->name
              << " (" << out_dev->output_channels << "ch, " << init_stats.actual_out_sr
              << " Hz, " << init_stats.actual_out_frames << " frames, prefill "
              << init_stats.target_prefill_primary << " frames)\n";
    if (aux_dev.has_value()) {
        std::cout << "  Aux Out : [" << aux_dev->id << "] " << aux_dev->name
                  << " (" << aux_dev->output_channels << "ch, " << init_stats.actual_aux_sr
                  << " Hz, " << init_stats.actual_aux_frames << " frames, prefill "
                  << init_stats.target_prefill_aux << " frames)\n";
    }
    std::cout << "  Engine  : " << init_stats.engine_sr << " Hz, dry-mix " << opts.dry_mix
              << ", software+buffer round-trip ~" << (in_ms + prefill_ms + out_ms) << " ms\n"
              << std::flush;

    while (g_stop_requested == 0 && engine.is_running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    engine.stop();
    const vt::AuhalStats final_stats = engine.snapshot_stats();

    std::cout << std::fixed << std::setprecision(3)
              << "\n--- voice-transducer summary ---\n"
              << "  Callbacks (in/out/aux) : " << final_stats.input_callbacks << " / "
              << final_stats.output_callbacks << " / " << final_stats.aux_callbacks << "\n"
              << "  Primary xruns (u/o)    : " << final_stats.primary_underruns << " / "
              << final_stats.primary_overruns << "\n";
    if (aux_dev.has_value()) {
        std::cout << "  Aux xruns (u/o)        : " << final_stats.aux_underruns << " / "
                  << final_stats.aux_overruns << "\n";
    }
    std::cout << "  Callback time avg/max  : " << final_stats.avg_callback_ms << " ms / "
              << final_stats.max_callback_ms << " ms\n"
              << "  Peak abs / non-finite  : " << final_stats.peak_abs << " / "
              << final_stats.non_finite_count << "\n";

    return 0;
}
