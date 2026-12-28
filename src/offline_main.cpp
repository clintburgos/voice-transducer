// Provides a portable zero-OS-dependency CLI (vt-offline) for WAV processing, stem rendering, and uniform-hop feature CSV export.

#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"
#include "dsp/vt_c_api.h"
#include "dsp/wav_io.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct OfflineSummary {
    std::string in_path;
    std::string out_path;
    bool ok = false;
    std::string error;
    size_t frames = 0;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint32_t in_ch = 0;
    float peak_abs = 0.0f;
    float max_gr_db = 0.0f;
    uint64_t non_finite_count = 0;
    uint64_t kicks = 0;
    uint64_t snares = 0;
    uint64_t hats = 0;
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

void print_summary_json(std::ostream& os, const OfflineSummary& s, const std::string& indent = "") {
    os << indent << "{\n"
       << indent << "  \"file\": \"" << json_escape(s.in_path) << "\",\n"
       << indent << "  \"out\": \"" << json_escape(s.out_path) << "\",\n"
       << indent << "  \"ok\": " << (s.ok ? "true" : "false") << ",\n";
    if (!s.ok) {
        os << indent << "  \"error\": \"" << json_escape(s.error) << "\"\n"
           << indent << "}";
        return;
    }
    os << std::fixed << std::setprecision(4)
       << indent << "  \"frames\": " << s.frames << ",\n"
       << indent << "  \"sample_rate\": " << s.sample_rate << ",\n"
       << indent << "  \"channels\": " << s.channels << ",\n"
       << indent << "  \"peak_abs\": " << s.peak_abs << ",\n"
       << indent << "  \"max_gr_db\": " << std::setprecision(2) << s.max_gr_db << ",\n"
       << indent << "  \"non_finite\": " << s.non_finite_count << ",\n"
       << indent << "  \"triggers\": { \"kick\": " << s.kicks
       << ", \"snare\": " << s.snares << ", \"hat\": " << s.hats << " }\n"
       << indent << "}";
}

bool has_wav_extension(const fs::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".wav";
}

const char* drum_label(vt::DrumClass d) noexcept {
    switch (d) {
        case vt::DrumClass::Kick:  return "kick";
        case vt::DrumClass::Snare: return "snare";
        case vt::DrumClass::HiHat: return "hat";
        default:                   return "none";
    }
}

OfflineSummary run_single_file(const std::string& in_path,
                               const std::string& out_path,
                               const std::string& stems_prefix,
                               const std::string& csv_path,
                               uint32_t in_ch,
                               float hop_ms,
                               bool dump_events,
                               const vt::EngineConfig& base_cfg,
                               bool quiet_warnings) {
    OfflineSummary sum;
    sum.in_path = in_path;
    sum.out_path = out_path;
    sum.in_ch = in_ch;

    vt::WavData in_wav;
    std::string err;
    if (!vt::read_wav_channel(in_path, in_ch, in_wav, err)) {
        sum.error = err;
        return sum;
    }
    if (!quiet_warnings && in_ch == 0 && in_wav.channels > 2) {
        std::cerr << "Warning: Mono-summing " << in_wav.channels
                  << " input channels because --in-ch was omitted. Pass --in-ch <1.."
                  << in_wav.channels << "> to isolate your vocal mic.\n";
    }

    vt::EngineConfig cfg = base_cfg;
    cfg.sample_rate = static_cast<float>(in_wav.sample_rate);
    vt::TransducerEngine engine;
    engine.configure(cfg);

    const size_t n = in_wav.mono_samples.size();
    std::vector<vt::StereoSample> mix_frames;
    std::vector<vt::StereoSample> kick_frames, snare_frames, hat_frames, tonal_frames, dry_frames;
    if (!out_path.empty() || !stems_prefix.empty()) mix_frames.resize(n);
    if (!stems_prefix.empty()) {
        kick_frames.resize(n);
        snare_frames.resize(n);
        hat_frames.resize(n);
        tonal_frames.resize(n);
        dry_frames.resize(n);
    }

    std::ofstream csv;
    if (!csv_path.empty()) {
        csv.open(csv_path);
        if (!csv.is_open()) {
            sum.error = "Unable to open CSV for writing: " + csv_path;
            return sum;
        }
        csv << "sample,time_s,is_event,drum,perc_vel,suppress_tonal,voiced,new_onset,f0_hz,d_prime_min,gate_gain,env,accent,noisiness,f1_hz,f2_hz\n";
    }

    const size_t hop = std::max<size_t>(1, static_cast<size_t>(std::lround(in_wav.sample_rate * (hop_ms * 0.001f))));
    for (size_t i = 0; i < n; ++i) {
        vt::StemOutputs st{};
        const vt::StereoSample mix = engine.process_sample_stems(in_wav.mono_samples[i], st);
        if (!mix_frames.empty()) mix_frames[i] = mix;
        if (!stems_prefix.empty()) {
            kick_frames[i] = st.kick;
            snare_frames[i] = st.snare;
            hat_frames[i] = st.hat;
            tonal_frames[i] = st.tonal;
            dry_frames[i] = st.dry;
        }
        const auto& pf = engine.last_percussion();
        if (pf.triggered) {
            if (pf.drum == vt::DrumClass::Kick) ++sum.kicks;
            else if (pf.drum == vt::DrumClass::Snare) ++sum.snares;
            else if (pf.drum == vt::DrumClass::HiHat) ++sum.hats;
        }
        const auto& tf = engine.last_tonal();
        const bool is_event = (pf.triggered || tf.new_onset);
        if (csv.is_open() && ((i % hop == 0) || (dump_events && is_event))) {
            csv << i << ","
                << std::fixed << std::setprecision(5) << (static_cast<double>(i) / in_wav.sample_rate) << ","
                << (is_event ? 1 : 0) << ","
                << drum_label(pf.triggered ? pf.drum : vt::DrumClass::None) << ","
                << std::setprecision(3) << (pf.triggered ? pf.velocity : 0.0f) << ","
                << (pf.suppress_tonal ? 1 : 0) << ","
                << (tf.voiced ? 1 : 0) << ","
                << (tf.new_onset ? 1 : 0) << ","
                << std::setprecision(2) << tf.f0_hz << ","
                << std::setprecision(4) << engine.last_d_prime_min() << ","
                << std::setprecision(3) << engine.last_gate_gain() << ","
                << std::setprecision(4) << tf.env << ","
                << std::setprecision(3) << tf.accent << ","
                << tf.noisiness << ","
                << std::setprecision(1) << tf.f1_hz << ","
                << tf.f2_hz << "\n";
        }
    }

    if (!out_path.empty()) {
        if (!vt::write_wav_stereo_f32(out_path, in_wav.sample_rate, mix_frames.data(), n, err)) {
            sum.error = err;
            return sum;
        }
    }
    if (!stems_prefix.empty()) {
        const struct { const char* suffix; const std::vector<vt::StereoSample>& buf; } stems[6] = {
            {"_mix.wav", mix_frames},
            {"_kick.wav", kick_frames},
            {"_snare.wav", snare_frames},
            {"_hat.wav", hat_frames},
            {"_tonal.wav", tonal_frames},
            {"_dry.wav", dry_frames},
        };
        for (const auto& s : stems) {
            if (!vt::write_wav_stereo_f32(stems_prefix + s.suffix, in_wav.sample_rate, s.buf.data(), n, err)) {
                sum.error = err;
                return sum;
            }
        }
    }

    const auto& sm = engine.safety_metrics();
    sum.ok = true;
    sum.frames = n;
    sum.sample_rate = in_wav.sample_rate;
    sum.channels = in_wav.channels;
    sum.peak_abs = sm.peak_abs;
    sum.max_gr_db = sm.max_gr_db;
    sum.non_finite_count = sm.non_finite_count;
    return sum;
}

bool parse_double_strict(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const double val = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0' || !std::isfinite(val)) return false;
    out = val;
    return true;
}

bool parse_u32_strict(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '-' || s[0] == '+') return false;
    char* end = nullptr;
    const unsigned long val = std::strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || val > 0xFFFFFFFFul) return false;
    out = static_cast<uint32_t>(val);
    return true;
}

void print_usage(std::ostream& os, const char* prog) {
    os << "Usage: " << prog << " --offline-in <in.wav> [--offline-out <out.wav>] [options]\n\n"
       << "Portable offline WAV/stem processor and feature extractor (Linux / Windows / macOS)\n\n"
       << "General:\n"
       << "  --list-presets              List presets with descriptions and exit\n"
       << "  --version, -V               Print version string and exit\n"
       << "  --help, -h                  Show this help message and exit\n\n"
       << "Input, Output & Feature Export:\n"
       << "  --offline-in <in.wav>       Input WAV file (PCM16/PCM24/Float32)\n"
       << "  --offline-out <out.wav>     Output stereo Float32 WAV mix\n"
       << "  --offline-stems <prefix>    Write <prefix>_{mix,kick,snare,hat,tonal,dry}.wav\n"
       << "  --offline-dir <in_dir>      Batch-process all *.wav files in a directory\n"
       << "  --offline-out-dir <out_dir> Output directory for --offline-dir batch mode\n"
       << "  --json                      Emit machine-readable JSON summary output\n"
       << "  --in-ch <1..N>              Select 1-based channel from multichannel WAV (default: downmix)\n"
       << "  --dump-features <out.csv>   Export strictly uniform-hop tracking CSV\n"
       << "  --dump-events               Also emit extra CSV rows at drum trigger / tonal onset samples\n"
       << "  --hop-ms <ms>               CSV uniform hop period in ms (default: 5.0)\n\n"
       << "Presets, Modes & Mix:\n"
       << "  --preset <name>             Apply named preset (applied before explicit DSP flags)\n"
       << "  --voice <name>              saw|sub|keys|harmonic|drone\n"
       << "  --dry-mix <0..1>            Dry voice blend (default: 0.0)\n"
       << "  --input-gain <dB>           Input trim [-24..+36] dB (default: 0)\n"
       << "  --output-trim <dB>          Output trim [-24..+24] dB (default: 0)\n"
       << "  --perc-level <0..2>         Percussion synth bus level (default: 1.0)\n"
       << "  --tonal-level <0..2>        Tonal synth bus level (default: 1.0)\n"
       << "  --tonal-only / --perc-only  Disable percussion or tonal path\n"
       << "  --no-duck                   Allow tonal/bass and drums to overlap without ducking\n"
       << "  --breath-bypass             Keep breath+formant resonators active while unvoiced\n"
       << "  --start-bypassed            Begin in bypassed state\n"
       << "  --bypass-mode <dry|mute>    dry=pass post-gain/gate dry, mute=silence wet output\n\n"
       << "Tracking & Thresholds:\n"
       << "  --gate <dB>                 Input gate [-90..-6] dB (default: off)\n"
       << "  --hpf <hz>                  Wind/rumble HPF [5..300] Hz (default: 5)\n"
       << "  --thresh <dB>               Tonal enter threshold [-80..-10] dBFS (default: -50)\n"
       << "  --perc-thresh <scale>       Global percussion threshold scale [0.1..4.0]\n"
       << "  --kick-thresh <scale>       Kick threshold scale [0.25..4.0]\n"
       << "  --snare-thresh <scale>      Snare threshold scale [0.25..4.0]\n"
       << "  --hat-thresh <scale>        Hi-hat threshold scale [0.25..4.0]\n"
       << "  --perc-cooldown <ms>        Percussion retrigger cooldown [15..200] ms (default: 35)\n"
       << "  --voicing-d-prime <0.2..0.65> CMNDF unvoicing threshold (default: 0.30)\n"
       << "  --min-f0 <hz> / --max-f0 <hz>\n\n"
       << "Sound Design & Drum Tuning:\n"
       << "  --formant-shift <st> / --resonator-q <scale> / --breath <0..2> / --sub-level <0..2>\n"
       << "  --drone-hz <hz> / --drone-level <0..1>\n"
       << "  --kick-hz / --kick-decay / --snare-hz / --snare-decay / --hat-decay\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string in_path;
    std::string out_path;
    std::string in_dir;
    std::string out_dir;
    std::string stems_prefix;
    std::string csv_path;
    uint32_t in_ch = 0;
    float hop_ms = 5.0f;
    bool dump_events = false;
    bool json_output = false;
    bool list_presets = false;
    bool show_version = false;
    bool help = false;
    std::string preset_name;
    vt::EngineConfig cfg{};

    auto fail = [](const std::string& msg) -> int {
        std::cerr << "Error: " << msg << "\n";
        return 1;
    };

    // First pass: apply --preset so explicit DSP flags always override regardless of order.
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--preset") {
            preset_name = argv[i + 1];
            if (!vt::apply_preset(preset_name, cfg)) {
                return fail("Unknown preset '" + preset_name + "'. Run --list-presets to inspect.");
            }
        }
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "Error: Missing value for " << flag << "\n";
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
                std::cerr << "Error: Invalid " << flag << " value '" << v << "'\n";
                return false;
            }
            dst = static_cast<float>(d);
            return true;
        };

        if (arg == "--help" || arg == "-h") help = true;
        else if (arg == "--version" || arg == "-V") show_version = true;
        else if (arg == "--list-presets") list_presets = true;
        else if (arg == "--dump-events") dump_events = true;
        else if (arg == "--json") json_output = true;
        else if (arg == "--preset") { std::string skip; if (!need("--preset", skip)) return 1; }
        else if (arg == "--offline-in") { if (!need("--offline-in", in_path)) return 1; }
        else if (arg == "--offline-out") { if (!need("--offline-out", out_path)) return 1; }
        else if (arg == "--offline-dir") { if (!need("--offline-dir", in_dir)) return 1; }
        else if (arg == "--offline-out-dir") { if (!need("--offline-out-dir", out_dir)) return 1; }
        else if (arg == "--offline-stems") { if (!need("--offline-stems", stems_prefix)) return 1; }
        else if (arg == "--dump-features") { if (!need("--dump-features", csv_path)) return 1; }
        else if (arg == "--in-ch") {
            std::string v;
            if (!need("--in-ch", v)) return 1;
            if (!parse_u32_strict(v, in_ch) || in_ch < 1 || in_ch > 128) return fail("Invalid --in-ch");
        }
        else if (arg == "--hop-ms") { if (!need_float("--hop-ms", 0.5, 500.0, hop_ms)) return 1; }
        else if (arg == "--voice") {
            std::string v;
            if (!need("--voice", v)) return 1;
            if (!vt::parse_voice_name(v, cfg.voice)) return fail("Unknown --voice '" + v + "'");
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
        else if (arg == "--start-bypassed") cfg.bypass = true;
        else if (arg == "--bypass-mode") {
            std::string v;
            if (!need("--bypass-mode", v)) return 1;
            if (v == "dry") cfg.bypass_mode = vt::BypassMode::Dry;
            else if (v == "mute") cfg.bypass_mode = vt::BypassMode::MuteWet;
            else return fail("Invalid --bypass-mode '" + v + "': expected dry or mute");
        }
        else if (arg == "--gate") { if (!need_float("--gate", -90.0, -6.0, cfg.noise_gate_db)) return 1; }
        else if (arg == "--hpf") { if (!need_float("--hpf", 5.0, 300.0, cfg.wind_hpf_hz)) return 1; }
        else if (arg == "--thresh") {
            if (!need_float("--thresh", -80.0, -10.0, cfg.tonal_enter_db)) return 1;
            cfg.tonal_exit_db = cfg.tonal_enter_db - 4.0f;
        }
        else if (arg == "--perc-thresh") { if (!need_float("--perc-thresh", 0.1, 4.0, cfg.perc_thresh_scale)) return 1; }
        else if (arg == "--kick-thresh") { if (!need_float("--kick-thresh", 0.25, 4.0, cfg.kick_thresh_scale)) return 1; }
        else if (arg == "--snare-thresh") { if (!need_float("--snare-thresh", 0.25, 4.0, cfg.snare_thresh_scale)) return 1; }
        else if (arg == "--hat-thresh") { if (!need_float("--hat-thresh", 0.25, 4.0, cfg.hat_thresh_scale)) return 1; }
        else if (arg == "--perc-cooldown") { if (!need_float("--perc-cooldown", 15.0, 200.0, cfg.perc_cooldown_ms)) return 1; }
        else if (arg == "--voicing-d-prime") { if (!need_float("--voicing-d-prime", 0.20, 0.65, cfg.voicing_d_prime_exit)) return 1; }
        else if (arg == "--tonal-only" || arg == "--no-perc") cfg.tonal_only = true;
        else if (arg == "--perc-only" || arg == "--no-tonal") cfg.perc_only = true;
        else if (arg == "--no-duck") cfg.allow_overlap = true;
        else if (arg == "--breath-bypass") cfg.breath_bypass = true;
        else if (arg == "--min-f0") { if (!need_float("--min-f0", 30.0, 200.0, cfg.min_f0_hz)) return 1; }
        else if (arg == "--max-f0") { if (!need_float("--max-f0", 200.0, 2000.0, cfg.max_f0_hz)) return 1; }
        else if (arg == "--formant-shift") {
            float st = 0.0f;
            if (!need_float("--formant-shift", -12.0, 12.0, st)) return 1;
            cfg.formant_shift = std::pow(2.0f, st / 12.0f);
        }
        else if (arg == "--resonator-q") { if (!need_float("--resonator-q", 0.25, 4.0, cfg.resonator_q_scale)) return 1; }
        else if (arg == "--breath") { if (!need_float("--breath", 0.0, 2.0, cfg.breath_gain)) return 1; }
        else if (arg == "--sub-level") { if (!need_float("--sub-level", 0.0, 2.0, cfg.sub_level)) return 1; }
        else if (arg == "--drone-hz") { if (!need_float("--drone-hz", 30.0, 1000.0, cfg.drone_hz)) return 1; }
        else if (arg == "--drone-level") { if (!need_float("--drone-level", 0.0, 1.0, cfg.drone_level)) return 1; }
        else if (arg == "--kick-hz") { if (!need_float("--kick-hz", 25.0, 120.0, cfg.kick_freq_hz)) return 1; }
        else if (arg == "--kick-decay") { if (!need_float("--kick-decay", 30.0, 600.0, cfg.kick_decay_ms)) return 1; }
        else if (arg == "--snare-hz") { if (!need_float("--snare-hz", 100.0, 400.0, cfg.snare_freq_hz)) return 1; }
        else if (arg == "--snare-decay") { if (!need_float("--snare-decay", 20.0, 400.0, cfg.snare_decay_ms)) return 1; }
        else if (arg == "--hat-decay") { if (!need_float("--hat-decay", 10.0, 200.0, cfg.hat_decay_ms)) return 1; }
        else return fail("Unknown argument: " + arg);
    }

    if (help) {
        print_usage(std::cout, argv[0]);
        return 0;
    }
    if (show_version) {
        std::cout << "vt-offline " << VT_VERSION_STRING << "\n";
        return 0;
    }
    if (list_presets) {
        for (const auto& info : vt::list_preset_infos()) {
            std::cout << std::left << std::setw(14) << info.name << " - " << info.description << "\n";
        }
        return 0;
    }
    if (cfg.min_f0_hz >= cfg.max_f0_hz) {
        return fail("--min-f0 must be strictly less than --max-f0");
    }
    if (cfg.tonal_only && cfg.perc_only) {
        return fail("--tonal-only and --perc-only cannot both be enabled");
    }

    if (!in_dir.empty()) {
        if (out_dir.empty()) {
            return fail("--offline-dir requires --offline-out-dir <dir>");
        }
        if (!stems_prefix.empty() || !csv_path.empty()) {
            return fail("--offline-stems and --dump-features are only supported with --offline-in (single file mode)");
        }
        std::error_code ec;
        if (!fs::is_directory(in_dir, ec) || ec) {
            return fail("Input directory does not exist: " + in_dir);
        }
        fs::create_directories(out_dir, ec);
        if (ec) {
            return fail("Unable to create output directory '" + out_dir + "': " + ec.message());
        }
        std::vector<fs::path> wavs;
        fs::directory_iterator it(in_dir, ec);
        if (ec) {
            return fail("Unable to read input directory '" + in_dir + "': " + ec.message());
        }
        for (const fs::directory_iterator end; it != end; it.increment(ec)) {
            if (ec) {
                return fail("Error scanning input directory '" + in_dir + "': " + ec.message());
            }
            std::error_code entry_ec;
            if (it->is_regular_file(entry_ec) && !entry_ec && has_wav_extension(it->path())) {
                wavs.push_back(it->path());
            }
        }
        std::sort(wavs.begin(), wavs.end());

        std::vector<OfflineSummary> results;
        size_t ok_count = 0;
        size_t fail_count = 0;
        for (const auto& wp : wavs) {
            const fs::path dst = fs::path(out_dir) / wp.filename();
            const auto sum = run_single_file(wp.string(), dst.string(), "", "", in_ch, hop_ms, dump_events, cfg, json_output);
            if (sum.ok) ++ok_count;
            else ++fail_count;
            results.push_back(sum);
            if (!json_output) {
                if (sum.ok) {
                    std::cout << std::fixed << std::setprecision(4)
                              << "[OK] " << wp.filename().string()
                              << " (" << sum.frames << " frames @ " << sum.sample_rate << " Hz)"
                              << " | peak=" << sum.peak_abs
                              << " gr=" << std::setprecision(2) << sum.max_gr_db << "dB"
                              << " triggers(K/S/H)=" << sum.kicks << "/" << sum.snares << "/" << sum.hats << "\n";
                } else {
                    std::cerr << "[FAIL] " << wp.filename().string() << ": " << sum.error << "\n";
                }
            }
        }
        if (json_output) {
            std::cout << "{\n"
                      << "  \"in_dir\": \"" << json_escape(in_dir) << "\",\n"
                      << "  \"out_dir\": \"" << json_escape(out_dir) << "\",\n"
                      << "  \"count\": " << results.size() << ",\n"
                      << "  \"ok\": " << ok_count << ",\n"
                      << "  \"failed\": " << fail_count << ",\n"
                      << "  \"files\": [\n";
            for (size_t i = 0; i < results.size(); ++i) {
                print_summary_json(std::cout, results[i], "    ");
                std::cout << (i + 1 < results.size() ? ",\n" : "\n");
            }
            std::cout << "  ]\n}\n";
        } else {
            std::cout << "Batch complete: " << ok_count << "/" << results.size() << " succeeded"
                      << (fail_count > 0 ? (", " + std::to_string(fail_count) + " failed") : "") << "\n";
        }
        return (fail_count == 0) ? 0 : 1;
    }

    if (in_path.empty() || (out_path.empty() && stems_prefix.empty() && csv_path.empty())) {
        return fail("Specify --offline-in (or --offline-dir/--offline-out-dir) and at least one of --offline-out, --offline-stems, or --dump-features.");
    }

    const auto sum = run_single_file(in_path, out_path, stems_prefix, csv_path, in_ch, hop_ms, dump_events, cfg, json_output);
    if (!sum.ok) {
        if (json_output) {
            print_summary_json(std::cout, sum);
            std::cout << "\n";
        }
        return fail(sum.error);
    }

    if (json_output) {
        print_summary_json(std::cout, sum);
        std::cout << "\n";
    } else {
        std::cout << std::fixed << std::setprecision(4)
                  << "Offline complete: " << sum.frames << " frames @ " << sum.sample_rate << " Hz"
                  << (in_ch > 0 ? (" (ch " + std::to_string(in_ch) + ")") : "")
                  << " | peak=" << sum.peak_abs
                  << " gr=" << std::setprecision(2) << sum.max_gr_db << "dB"
                  << " non_finite=" << sum.non_finite_count
                  << " triggers(K/S/H)=" << sum.kicks << "/" << sum.snares << "/" << sum.hats << "\n";
    }
    return 0;
}
