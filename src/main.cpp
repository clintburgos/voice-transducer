// Parses routing/DSP/MIDI/offline flags, manages profiles, hot-plug recovery, live meter/hotkeys, and reports real-time telemetry.

#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"
#include "audio/midi_io.hpp"
#include "dsp/presets.hpp"
#include "dsp/wav_io.hpp"

#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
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

struct TerminalRawGuard {
    bool active = false;
    termios orig{};
    void enable() {
        if (!isatty(STDIN_FILENO)) {
            return;
        }
        if (tcgetattr(STDIN_FILENO, &orig) != 0) {
            return;
        }
        termios raw = orig;
        raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
            active = true;
        }
    }
    void restore() {
        if (active) {
            tcsetattr(STDIN_FILENO, TCSANOW, &orig);
            active = false;
        }
    }
    ~TerminalRawGuard() { restore(); }
};

void print_usage(std::ostream& os, const char* prog) {
    os << "Usage: " << prog << " [options]\n\n"
       << "Live Voice & Beatbox Musical Transducer (macOS CoreAudio AUHAL + portable libdsp)\n\n"
       << "Discovery & Setup:\n"
       << "  --list-devices              List CoreAudio devices and exit\n"
       << "  --json                      Format --list-devices output as JSON\n"
       << "  --list-presets              List available synth/kit presets and exit\n"
       << "  --list-midi                 List CoreMIDI input/output ports and exit\n"
       << "  --check-setup               Check BlackHole, headphone safety, Bluetooth, and rates\n"
       << "  --help, -h                  Show this help message and exit\n\n"
       << "Audio Routing & Clock:\n"
       << "  --in <id|substr>            Input microphone device (default: system default input)\n"
       << "  --out <id|substr>           Primary monitoring output (default: system default output)\n"
       << "  --aux-out <id|substr>       Optional secondary output (e.g. \"BlackHole 16ch\")\n"
       << "  --in-ch <1..N>              Capture only 1-based input channel (default: mono average)\n"
       << "  --stems                     Aux outputs mix(1-2), kick(3-4), snare(5-6), hat(7-8), tonal(9-10), dry(11-12)\n"
       << "  --buffer <frames>           Requested AUHAL buffer frames [32..512] (default: 64)\n"
       << "  --sr <hz|auto>              Sample rate [44100|48000|88200|96000|176400|192000|auto] (default: 48000)\n"
       << "  --follow-clock              Keep existing CoreAudio device sample rates unchanged\n"
       << "  --require-headphones        Refuse built-in speakers output (alias: --no-speakers)\n"
       << "  --fail-fast                 Exit non-zero (2) immediately on USB unplug or SR reset\n"
       << "  --no-reconnect              Do not attempt automatic device reconnect on disconnect\n\n"
       << "DSP, Calibration & Presets:\n"
       << "  --preset <name>             Apply named preset (see --list-presets)\n"
       << "  --dry-mix <0..1>            Dry voice monitor blend [0.0..1.0] (default: 0.0)\n"
       << "  --input-gain <dB>           Input preamp trim [-24..+36] dB (default: 0)\n"
       << "  --gate <dB>                 Stage-bleed input gate [-90..-6] dB (default: off)\n"
       << "  --hpf <hz>                  Wind/rumble high-pass filter [5..300] Hz (default: 5)\n"
       << "  --thresh <dB>               Tonal enter threshold [-80..-10] dBFS (default: -50)\n"
       << "  --perc-thresh <scale>       Percussion threshold scale [0.1..4.0] (<1 more sensitive)\n"
       << "  --tonal-only, --no-perc     Disable percussion triggers & tonal suppression\n"
       << "  --perc-only, --no-tonal     Disable tonal synth (beatbox drums only)\n"
       << "  --no-duck                   Allow bass/tonal and drums to overlap without ducking\n"
       << "  --breath-bypass             Keep breath+formant resonators active while unvoiced\n"
       << "  --min-f0 <hz>               Lowest tracked pitch [30..200] Hz (default: 75)\n"
       << "  --max-f0 <hz>               Highest tracked pitch [200..2000] Hz (default: 800)\n"
       << "  --formant-shift <st>        Shift F1/F2 formants [-12..+12] semitones (default: 0)\n"
       << "  --resonator-q <scale>       Formant resonator Q scale [0.25..4.0] (default: 1.0)\n"
       << "  --breath <0..2>             Breath noise multiplier (default: 1.0)\n"
       << "  --sub-level <0..2>          Sub-octave sine level (default: 0.25)\n"
       << "  --drone-hz <hz>             Optional Sa tonic drone frequency (e.g. 130.81)\n"
       << "  --drone-level <0..1>        Tonic Sa/Pa drone level (default: 0.0)\n"
       << "  --kick-hz <hz>              Kick base pitch [25..120] Hz (default: 48)\n"
       << "  --kick-decay <ms>           Kick decay tau [30..600] ms (default: 140)\n"
       << "  --snare-hz <hz>             Snare body pitch [100..400] Hz (default: 185)\n"
       << "  --snare-decay <ms>          Snare noise decay tau [20..400] ms (default: 75)\n"
       << "  --hat-decay <ms>            Hi-hat base decay tau [10..200] ms (default: 38)\n\n"
       << "MIDI, Control & Telemetry:\n"
       << "  --midi-out <virtual|substr> Emit drum notes + tonal pitch/CC via CoreMIDI\n"
       << "  --midi-in <all|substr>      Accept MIDI CC control (footswitch bypass/dry/sub)\n"
       << "  --midi-ch <1..16>           MIDI channel for note/CC output (default: 1)\n"
       << "  --midi-kick <0..127>        Kick MIDI note (default: 36)\n"
       << "  --midi-snare <0..127>       Snare MIDI note (default: 38)\n"
       << "  --midi-hat <0..127>         Hi-hat MIDI note (default: 42)\n"
       << "  --bypass-cc <0..127>        CC toggling bypass/mute (default: 64 sustain pedal)\n"
       << "  --dry-cc <0..127>           CC controlling dry-mix (default: 1 mod wheel)\n"
       << "  --perc-mute-cc <0..127>     CC toggling percussion mute (default: 65)\n"
       << "  --sub-cc <0..127>           CC controlling sub-octave level (default: 74)\n"
       << "  --meter                     Show opt-in 10 Hz single-line VU/pitch/trigger meter\n"
       << "  --hotkeys                   Enable live keys: m=bypass p=perc t=tonal [/]=dry -=/+=gain q=quit\n"
       << "  --ready-chime               Play brief C5 chime when audio engine starts\n"
       << "  --profile <name>            Load saved profile from ~/.config/voice-transducer/<name>.cfg\n"
       << "  --save-profile <name>       Save current options as ~/.config/voice-transducer/<name>.cfg\n\n"
       << "Offline & Recording:\n"
       << "  --offline-in <in.wav>       Process WAV file offline without CoreAudio\n"
       << "  --offline-out <out.wav>     Write processed 32-bit float stereo WAV\n"
       << "  --dump-features <out.csv>   Export per-hop tracking features CSV in offline mode\n"
       << "  --record <out.wav>          Record live stereo output to WAV via lock-free ring\n";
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

bool is_supported_sample_rate(double sr) {
    static constexpr double kRates[] = {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
    for (double r : kRates) {
        if (std::abs(sr - r) <= 0.5) {
            return true;
        }
    }
    return false;
}

bool is_valid_profile_name(const std::string& name) {
    if (name.empty() || name.find('/') != std::string::npos ||
        name.find('\\') != std::string::npos || name.find("..") != std::string::npos) {
        return false;
    }
    return true;
}

std::string profile_path(const std::string& name) {
    const char* home = std::getenv("HOME");
    std::string base = (home != nullptr) ? std::string(home) : ".";
    return base + "/.config/voice-transducer/" + name + ".cfg";
}

void ensure_profile_dir() {
    const char* home = std::getenv("HOME");
    if (home == nullptr) {
        return;
    }
    std::string d1 = std::string(home) + "/.config";
    std::string d2 = d1 + "/voice-transducer";
    mkdir(d1.c_str(), 0755);
    mkdir(d2.c_str(), 0755);
}

struct CliOptions {
    bool list_devices = false;
    bool json_output = false;
    bool list_presets = false;
    bool list_midi = false;
    bool check_setup = false;
    bool help = false;

    std::string in_query;
    std::string out_query;
    std::optional<std::string> aux_out_query;
    uint32_t in_ch = 0;
    bool stems = false;
    uint32_t buffer_frames = 64;
    double sample_rate = 48000.0;
    bool follow_clock = false;
    bool require_headphones = false;
    bool fail_fast = false;
    bool no_reconnect = false;

    std::string preset_name;
    std::string profile_name;
    std::string save_profile_name;
    float dry_mix = 0.0f;
    bool dry_mix_explicit = false;
    float input_gain_db = 0.0f;
    vt::EngineConfig dsp{};

    std::optional<std::string> midi_out_target;
    std::optional<std::string> midi_in_target;
    uint32_t midi_ch = 1;
    uint32_t midi_kick = 36;
    uint32_t midi_snare = 38;
    uint32_t midi_hat = 42;
    uint32_t bypass_cc = 64;
    uint32_t dry_cc = 1;
    uint32_t perc_mute_cc = 65;
    uint32_t sub_cc = 74;

    bool meter = false;
    bool hotkeys = false;
    bool ready_chime = false;

    std::string offline_in;
    std::string offline_out;
    std::string dump_features;
    std::string record_wav;
};

bool load_profile(const std::string& name, CliOptions& opts, std::string& err) {
    if (!is_valid_profile_name(name)) {
        err = "Invalid profile name '" + name + "'";
        return false;
    }
    const std::string path = profile_path(name);
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        err = "Unable to open profile: " + path;
        return false;
    }
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        double d = 0.0;
        uint32_t u = 0;
        if (k == "in") opts.in_query = v;
        else if (k == "out") opts.out_query = v;
        else if (k == "aux_out" && !v.empty()) opts.aux_out_query = v;
        else if (k == "in_ch" && parse_uint32_strict(v, u)) opts.in_ch = u;
        else if (k == "buffer" && parse_uint32_strict(v, u)) opts.buffer_frames = u;
        else if (k == "sr" && parse_double_strict(v, d)) opts.sample_rate = d;
        else if (k == "follow_clock") opts.follow_clock = (v == "1");
        else if (k == "stems") opts.stems = (v == "1");
        else if (k == "preset") { opts.preset_name = v; vt::apply_preset(v, opts.dsp); }
        else if (k == "dry_mix" && parse_double_strict(v, d)) { opts.dry_mix = static_cast<float>(d); opts.dry_mix_explicit = true; }
        else if (k == "input_gain_db" && parse_double_strict(v, d)) { opts.input_gain_db = static_cast<float>(d); opts.dsp.input_gain = vt::db_to_lin(opts.input_gain_db); }
        else if (k == "thresh_db" && parse_double_strict(v, d)) { opts.dsp.tonal_enter_db = static_cast<float>(d); opts.dsp.tonal_exit_db = static_cast<float>(d - 4.0); }
        else if (k == "perc_thresh" && parse_double_strict(v, d)) opts.dsp.perc_thresh_scale = static_cast<float>(d);
        else if (k == "gate_db" && parse_double_strict(v, d)) opts.dsp.noise_gate_db = static_cast<float>(d);
        else if (k == "hpf_hz" && parse_double_strict(v, d)) opts.dsp.wind_hpf_hz = static_cast<float>(d);
        else if (k == "tonal_only") opts.dsp.tonal_only = (v == "1");
        else if (k == "perc_only") opts.dsp.perc_only = (v == "1");
        else if (k == "allow_overlap") opts.dsp.allow_overlap = (v == "1");
        else if (k == "breath_bypass") opts.dsp.breath_bypass = (v == "1");
        else if (k == "min_f0" && parse_double_strict(v, d)) opts.dsp.min_f0_hz = static_cast<float>(d);
        else if (k == "max_f0" && parse_double_strict(v, d)) opts.dsp.max_f0_hz = static_cast<float>(d);
        else if (k == "formant_shift" && parse_double_strict(v, d)) opts.dsp.formant_shift = static_cast<float>(d);
        else if (k == "resonator_q" && parse_double_strict(v, d)) opts.dsp.resonator_q_scale = static_cast<float>(d);
        else if (k == "breath_gain" && parse_double_strict(v, d)) opts.dsp.breath_gain = static_cast<float>(d);
        else if (k == "sub_level" && parse_double_strict(v, d)) opts.dsp.sub_level = static_cast<float>(d);
        else if (k == "drone_hz" && parse_double_strict(v, d)) opts.dsp.drone_hz = static_cast<float>(d);
        else if (k == "drone_level" && parse_double_strict(v, d)) opts.dsp.drone_level = static_cast<float>(d);
        else if (k == "kick_hz" && parse_double_strict(v, d)) opts.dsp.kick_freq_hz = static_cast<float>(d);
        else if (k == "kick_decay" && parse_double_strict(v, d)) opts.dsp.kick_decay_ms = static_cast<float>(d);
        else if (k == "snare_hz" && parse_double_strict(v, d)) opts.dsp.snare_freq_hz = static_cast<float>(d);
        else if (k == "snare_decay" && parse_double_strict(v, d)) opts.dsp.snare_decay_ms = static_cast<float>(d);
        else if (k == "hat_decay" && parse_double_strict(v, d)) opts.dsp.hat_decay_ms = static_cast<float>(d);
        else if (k == "midi_out" && !v.empty()) opts.midi_out_target = v;
        else if (k == "midi_in" && !v.empty()) opts.midi_in_target = v;
        else if (k == "midi_ch" && parse_uint32_strict(v, u) && u >= 1 && u <= 16) opts.midi_ch = u;
        else if (k == "midi_kick" && parse_uint32_strict(v, u) && u <= 127) opts.midi_kick = u;
        else if (k == "midi_snare" && parse_uint32_strict(v, u) && u <= 127) opts.midi_snare = u;
        else if (k == "midi_hat" && parse_uint32_strict(v, u) && u <= 127) opts.midi_hat = u;
        else if (k == "bypass_cc" && parse_uint32_strict(v, u) && u <= 127) opts.bypass_cc = u;
        else if (k == "dry_cc" && parse_uint32_strict(v, u) && u <= 127) opts.dry_cc = u;
        else if (k == "perc_mute_cc" && parse_uint32_strict(v, u) && u <= 127) opts.perc_mute_cc = u;
        else if (k == "sub_cc" && parse_uint32_strict(v, u) && u <= 127) opts.sub_cc = u;
        else if (k == "require_headphones") opts.require_headphones = (v == "1");
        else if (k == "fail_fast") opts.fail_fast = (v == "1");
        else if (k == "no_reconnect") opts.no_reconnect = (v == "1");
        else if (k == "meter") opts.meter = (v == "1");
        else if (k == "hotkeys") opts.hotkeys = (v == "1");
        else if (k == "ready_chime") opts.ready_chime = (v == "1");
    }
    return true;
}

bool save_profile(const std::string& name, const CliOptions& opts, std::string& err) {
    if (!is_valid_profile_name(name)) {
        err = "Invalid profile name '" + name + "'";
        return false;
    }
    ensure_profile_dir();
    const std::string path = profile_path(name);
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        err = "Unable to write profile: " + path;
        return false;
    }
    ofs << "in=" << opts.in_query << "\n"
        << "out=" << opts.out_query << "\n"
        << "aux_out=" << opts.aux_out_query.value_or("") << "\n"
        << "in_ch=" << opts.in_ch << "\n"
        << "buffer=" << opts.buffer_frames << "\n"
        << "sr=" << opts.sample_rate << "\n"
        << "follow_clock=" << (opts.follow_clock ? 1 : 0) << "\n"
        << "stems=" << (opts.stems ? 1 : 0) << "\n"
        << "preset=" << opts.preset_name << "\n"
        << "dry_mix=" << opts.dry_mix << "\n"
        << "input_gain_db=" << opts.input_gain_db << "\n"
        << "thresh_db=" << opts.dsp.tonal_enter_db << "\n"
        << "perc_thresh=" << opts.dsp.perc_thresh_scale << "\n"
        << "gate_db=" << opts.dsp.noise_gate_db << "\n"
        << "hpf_hz=" << opts.dsp.wind_hpf_hz << "\n"
        << "tonal_only=" << (opts.dsp.tonal_only ? 1 : 0) << "\n"
        << "perc_only=" << (opts.dsp.perc_only ? 1 : 0) << "\n"
        << "allow_overlap=" << (opts.dsp.allow_overlap ? 1 : 0) << "\n"
        << "breath_bypass=" << (opts.dsp.breath_bypass ? 1 : 0) << "\n"
        << "min_f0=" << opts.dsp.min_f0_hz << "\n"
        << "max_f0=" << opts.dsp.max_f0_hz << "\n"
        << "formant_shift=" << opts.dsp.formant_shift << "\n"
        << "resonator_q=" << opts.dsp.resonator_q_scale << "\n"
        << "breath_gain=" << opts.dsp.breath_gain << "\n"
        << "sub_level=" << opts.dsp.sub_level << "\n"
        << "drone_hz=" << opts.dsp.drone_hz << "\n"
        << "drone_level=" << opts.dsp.drone_level << "\n"
        << "kick_hz=" << opts.dsp.kick_freq_hz << "\n"
        << "kick_decay=" << opts.dsp.kick_decay_ms << "\n"
        << "snare_hz=" << opts.dsp.snare_freq_hz << "\n"
        << "snare_decay=" << opts.dsp.snare_decay_ms << "\n"
        << "hat_decay=" << opts.dsp.hat_decay_ms << "\n"
        << "midi_out=" << opts.midi_out_target.value_or("") << "\n"
        << "midi_in=" << opts.midi_in_target.value_or("") << "\n"
        << "midi_ch=" << opts.midi_ch << "\n"
        << "midi_kick=" << opts.midi_kick << "\n"
        << "midi_snare=" << opts.midi_snare << "\n"
        << "midi_hat=" << opts.midi_hat << "\n"
        << "bypass_cc=" << opts.bypass_cc << "\n"
        << "dry_cc=" << opts.dry_cc << "\n"
        << "perc_mute_cc=" << opts.perc_mute_cc << "\n"
        << "sub_cc=" << opts.sub_cc << "\n"
        << "require_headphones=" << (opts.require_headphones ? 1 : 0) << "\n"
        << "fail_fast=" << (opts.fail_fast ? 1 : 0) << "\n"
        << "no_reconnect=" << (opts.no_reconnect ? 1 : 0) << "\n"
        << "meter=" << (opts.meter ? 1 : 0) << "\n"
        << "hotkeys=" << (opts.hotkeys ? 1 : 0) << "\n"
        << "ready_chime=" << (opts.ready_chime ? 1 : 0) << "\n";
    return true;
}

bool parse_args(int argc, char* argv[], CliOptions& opts, std::string& err) {
    // Load --profile first so explicit CLI flags override profile values.
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--profile") {
            opts.profile_name = argv[i + 1];
            if (!load_profile(opts.profile_name, opts, err)) {
                return false;
            }
            break;
        }
    }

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
        auto parse_ranged_double = [&](const char* flag, double lo, double hi, float& dst) -> bool {
            std::string val;
            if (!need_value(flag, val)) return false;
            double d = 0.0;
            if (!parse_double_strict(val, d) || d < lo || d > hi) {
                std::ostringstream oss;
                oss << "Invalid " << flag << " value '" << val << "': expected float in [" << lo << ", " << hi << "]";
                err = oss.str();
                return false;
            }
            dst = static_cast<float>(d);
            return true;
        };
        auto parse_ranged_u32 = [&](const char* flag, uint32_t lo, uint32_t hi, uint32_t& dst) -> bool {
            std::string val;
            if (!need_value(flag, val)) return false;
            uint32_t u = 0;
            if (!parse_uint32_strict(val, u) || u < lo || u > hi) {
                std::ostringstream oss;
                oss << "Invalid " << flag << " value '" << val << "': expected integer in [" << lo << ", " << hi << "]";
                err = oss.str();
                return false;
            }
            dst = u;
            return true;
        };

        if (arg == "--list-devices") opts.list_devices = true;
        else if (arg == "--json") opts.json_output = true;
        else if (arg == "--list-presets") opts.list_presets = true;
        else if (arg == "--list-midi") opts.list_midi = true;
        else if (arg == "--check-setup") opts.check_setup = true;
        else if (arg == "--help" || arg == "-h") opts.help = true;
        else if (arg == "--profile") { std::string skip; if (!need_value("--profile", skip)) return false; }
        else if (arg == "--save-profile") { if (!need_value("--save-profile", opts.save_profile_name)) return false; }
        else if (arg == "--in") { if (!need_value("--in", opts.in_query)) return false; }
        else if (arg == "--out") { if (!need_value("--out", opts.out_query)) return false; }
        else if (arg == "--aux-out") { std::string v; if (!need_value("--aux-out", v)) return false; opts.aux_out_query = v; }
        else if (arg == "--in-ch" || arg == "--in-channel") { if (!parse_ranged_u32("--in-ch", 1, 128, opts.in_ch)) return false; }
        else if (arg == "--stems") opts.stems = true;
        else if (arg == "--buffer") { if (!parse_ranged_u32("--buffer", 32, 512, opts.buffer_frames)) return false; }
        else if (arg == "--sr") {
            std::string val;
            if (!need_value("--sr", val)) return false;
            if (val == "auto" || val == "follow") {
                opts.follow_clock = true;
            } else {
                double sr = 0.0;
                if (!parse_double_strict(val, sr) || !is_supported_sample_rate(sr)) {
                    err = "Invalid --sr value '" + val + "': expected 44100, 48000, 88200, 96000, 176400, 192000, or auto";
                    return false;
                }
                opts.sample_rate = std::round(sr);
            }
        }
        else if (arg == "--follow-clock") opts.follow_clock = true;
        else if (arg == "--require-headphones" || arg == "--no-speakers") opts.require_headphones = true;
        else if (arg == "--fail-fast") opts.fail_fast = true;
        else if (arg == "--no-reconnect") opts.no_reconnect = true;
        else if (arg == "--preset") {
            std::string val;
            if (!need_value("--preset", val)) return false;
            if (!vt::apply_preset(val, opts.dsp)) {
                err = "Unknown preset '" + val + "'. Run --list-presets to inspect available presets.";
                return false;
            }
            opts.preset_name = val;
            if ((val == "vocal-coach" || val == "coach") && !opts.dry_mix_explicit) {
                opts.dry_mix = opts.dsp.dry_mix;
            }
        }
        else if (arg == "--dry-mix") {
            if (!parse_ranged_double("--dry-mix", 0.0, 1.0, opts.dry_mix)) return false;
            opts.dry_mix_explicit = true;
        }
        else if (arg == "--input-gain" || arg == "--gain") {
            if (!parse_ranged_double("--input-gain", -24.0, 36.0, opts.input_gain_db)) return false;
            opts.dsp.input_gain = vt::db_to_lin(opts.input_gain_db);
        }
        else if (arg == "--gate") { if (!parse_ranged_double("--gate", -90.0, -6.0, opts.dsp.noise_gate_db)) return false; }
        else if (arg == "--hpf") { if (!parse_ranged_double("--hpf", 5.0, 300.0, opts.dsp.wind_hpf_hz)) return false; }
        else if (arg == "--thresh" || arg == "--threshold") {
            if (!parse_ranged_double("--thresh", -80.0, -10.0, opts.dsp.tonal_enter_db)) return false;
            opts.dsp.tonal_exit_db = opts.dsp.tonal_enter_db - 4.0f;
        }
        else if (arg == "--perc-thresh") { if (!parse_ranged_double("--perc-thresh", 0.1, 4.0, opts.dsp.perc_thresh_scale)) return false; }
        else if (arg == "--tonal-only" || arg == "--no-perc" || arg == "--no-percussion") opts.dsp.tonal_only = true;
        else if (arg == "--perc-only" || arg == "--no-tonal") opts.dsp.perc_only = true;
        else if (arg == "--no-duck") opts.dsp.allow_overlap = true;
        else if (arg == "--breath-bypass") opts.dsp.breath_bypass = true;
        else if (arg == "--min-f0") { if (!parse_ranged_double("--min-f0", 30.0, 200.0, opts.dsp.min_f0_hz)) return false; }
        else if (arg == "--max-f0") { if (!parse_ranged_double("--max-f0", 200.0, 2000.0, opts.dsp.max_f0_hz)) return false; }
        else if (arg == "--formant-shift") {
            float st = 0.0f;
            if (!parse_ranged_double("--formant-shift", -12.0, 12.0, st)) return false;
            opts.dsp.formant_shift = std::pow(2.0f, st / 12.0f);
        }
        else if (arg == "--resonator-q") { if (!parse_ranged_double("--resonator-q", 0.25, 4.0, opts.dsp.resonator_q_scale)) return false; }
        else if (arg == "--breath") { if (!parse_ranged_double("--breath", 0.0, 2.0, opts.dsp.breath_gain)) return false; }
        else if (arg == "--sub-level") { if (!parse_ranged_double("--sub-level", 0.0, 2.0, opts.dsp.sub_level)) return false; }
        else if (arg == "--drone-hz") { if (!parse_ranged_double("--drone-hz", 30.0, 1000.0, opts.dsp.drone_hz)) return false; }
        else if (arg == "--drone-level") { if (!parse_ranged_double("--drone-level", 0.0, 1.0, opts.dsp.drone_level)) return false; }
        else if (arg == "--kick-hz") { if (!parse_ranged_double("--kick-hz", 25.0, 120.0, opts.dsp.kick_freq_hz)) return false; }
        else if (arg == "--kick-decay") { if (!parse_ranged_double("--kick-decay", 30.0, 600.0, opts.dsp.kick_decay_ms)) return false; }
        else if (arg == "--snare-hz") { if (!parse_ranged_double("--snare-hz", 100.0, 400.0, opts.dsp.snare_freq_hz)) return false; }
        else if (arg == "--snare-decay") { if (!parse_ranged_double("--snare-decay", 20.0, 400.0, opts.dsp.snare_decay_ms)) return false; }
        else if (arg == "--hat-decay") { if (!parse_ranged_double("--hat-decay", 10.0, 200.0, opts.dsp.hat_decay_ms)) return false; }
        else if (arg == "--midi-out") { std::string v; if (!need_value("--midi-out", v)) return false; opts.midi_out_target = v; }
        else if (arg == "--midi-in") { std::string v; if (!need_value("--midi-in", v)) return false; opts.midi_in_target = v; }
        else if (arg == "--midi-ch") { if (!parse_ranged_u32("--midi-ch", 1, 16, opts.midi_ch)) return false; }
        else if (arg == "--midi-kick") { if (!parse_ranged_u32("--midi-kick", 0, 127, opts.midi_kick)) return false; }
        else if (arg == "--midi-snare") { if (!parse_ranged_u32("--midi-snare", 0, 127, opts.midi_snare)) return false; }
        else if (arg == "--midi-hat") { if (!parse_ranged_u32("--midi-hat", 0, 127, opts.midi_hat)) return false; }
        else if (arg == "--bypass-cc") { if (!parse_ranged_u32("--bypass-cc", 0, 127, opts.bypass_cc)) return false; }
        else if (arg == "--dry-cc") { if (!parse_ranged_u32("--dry-cc", 0, 127, opts.dry_cc)) return false; }
        else if (arg == "--perc-mute-cc") { if (!parse_ranged_u32("--perc-mute-cc", 0, 127, opts.perc_mute_cc)) return false; }
        else if (arg == "--sub-cc") { if (!parse_ranged_u32("--sub-cc", 0, 127, opts.sub_cc)) return false; }
        else if (arg == "--meter") opts.meter = true;
        else if (arg == "--hotkeys") opts.hotkeys = true;
        else if (arg == "--ready-chime") opts.ready_chime = true;
        else if (arg == "--offline-in") { if (!need_value("--offline-in", opts.offline_in)) return false; }
        else if (arg == "--offline-out") { if (!need_value("--offline-out", opts.offline_out)) return false; }
        else if (arg == "--dump-features") { if (!need_value("--dump-features", opts.dump_features)) return false; }
        else if (arg == "--record") { if (!need_value("--record", opts.record_wav)) return false; }
        else {
            err = "Unknown argument: " + arg;
            return false;
        }
    }
    if (opts.dsp.min_f0_hz >= opts.dsp.max_f0_hz) {
        err = "Invalid pitch range: --min-f0 must be strictly less than --max-f0";
        return false;
    }
    if (opts.dsp.tonal_only && opts.dsp.perc_only) {
        err = "Conflicting flags: --tonal-only and --perc-only cannot both be enabled";
        return false;
    }
    return true;
}

std::string format_note_cents(float f0_hz) {
    if (f0_hz < 20.0f) {
        return "--";
    }
    static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const float midi = 69.0f + 12.0f * std::log2(f0_hz / 440.0f);
    const int nearest = static_cast<int>(std::lround(midi));
    const int cents = static_cast<int>(std::lround((midi - static_cast<float>(nearest)) * 100.0f));
    const int pc = ((nearest % 12) + 12) % 12;
    const int oct = (nearest / 12) - 1;
    std::ostringstream oss;
    oss << kNames[pc] << oct << (cents >= 0 ? "+" : "") << cents << "c";
    return oss.str();
}

int run_offline(const CliOptions& opts) {
    if (opts.offline_in.empty() || opts.offline_out.empty()) {
        std::cerr << "Error: --offline-in and --offline-out must both be specified.\n";
        return 1;
    }

    vt::WavData in_wav;
    std::string err;
    if (!vt::read_wav_mono(opts.offline_in, in_wav, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    vt::EngineConfig cfg = opts.dsp;
    cfg.sample_rate = static_cast<float>(in_wav.sample_rate);
    cfg.dry_mix = opts.dry_mix;

    vt::TransducerEngine engine;
    engine.configure(cfg);

    const size_t n = in_wav.mono_samples.size();
    std::vector<vt::StereoSample> out_frames(n);
    std::ofstream csv;
    if (!opts.dump_features.empty()) {
        csv.open(opts.dump_features);
        if (!csv.is_open()) {
            std::cerr << "Error: Unable to open feature CSV for writing: " << opts.dump_features << "\n";
            return 1;
        }
        csv << "sample,time_s,drum,perc_vel,voiced,f0_hz,env,noisiness,f1_hz,f2_hz\n";
    }

    const size_t hop = std::max<size_t>(1, in_wav.sample_rate / 200);
    uint64_t kicks = 0, snares = 0, hats = 0;
    for (size_t i = 0; i < n; ++i) {
        out_frames[i] = engine.process_sample(in_wav.mono_samples[i]);
        const auto& pf = engine.last_percussion();
        if (pf.triggered) {
            if (pf.drum == vt::DrumClass::Kick) ++kicks;
            else if (pf.drum == vt::DrumClass::Snare) ++snares;
            else if (pf.drum == vt::DrumClass::HiHat) ++hats;
        }
        if (csv.is_open() && (pf.triggered || (i % hop == 0))) {
            const auto& tf = engine.last_tonal();
            csv << i << ","
                << std::fixed << std::setprecision(5) << (static_cast<double>(i) / in_wav.sample_rate) << ","
                << static_cast<int>(pf.triggered ? pf.drum : vt::DrumClass::None) << ","
                << std::setprecision(3) << (pf.triggered ? pf.velocity : 0.0f) << ","
                << (tf.voiced ? 1 : 0) << ","
                << std::setprecision(2) << tf.f0_hz << ","
                << std::setprecision(4) << tf.env << ","
                << std::setprecision(3) << tf.noisiness << ","
                << std::setprecision(1) << tf.f1_hz << ","
                << tf.f2_hz << "\n";
        }
    }

    if (!vt::write_wav_stereo_f32(opts.offline_out, in_wav.sample_rate, out_frames.data(), out_frames.size(), err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    const auto& sm = engine.safety_metrics();
    std::cout << std::fixed << std::setprecision(4)
              << "Offline complete: " << n << " frames @ " << in_wav.sample_rate << " Hz -> "
              << opts.offline_out << " | peak=" << sm.peak_abs
              << " non_finite=" << sm.non_finite_count
              << " triggers(K/S/H)=" << kicks << "/" << snares << "/" << hats << "\n";
    return 0;
}

void run_check_setup(const std::vector<vt::AudioDeviceInfo>& devices) {
    bool has_blackhole = false;
    bool def_out_speakers = false;
    bool any_bt = false;
    std::cout << "voice-transducer setup check:\n";
    for (const auto& d : devices) {
        if (d.name.find("BlackHole") != std::string::npos) {
            has_blackhole = true;
            std::cout << "  [OK]   Virtual bus: [" << d.id << "] " << d.name
                      << " (" << d.output_channels << "ch @ " << d.nominal_sample_rate << " Hz)\n";
        }
        if (d.is_default_output && d.is_built_in_speakers) {
            def_out_speakers = true;
        }
        if ((d.is_default_input || d.is_default_output) && d.is_bluetooth) {
            any_bt = true;
            std::cout << "  [WARN] Default Bluetooth device: [" << d.id << "] " << d.name
                      << " (HFP call mode / wireless latency >> 15 ms)\n";
        }
    }
    if (!has_blackhole) {
        std::cout << "  [INFO] BlackHole 16ch not found. Install via: brew install blackhole-16ch (or https://existential.audio/blackhole/)\n";
    }
    if (def_out_speakers) {
        std::cout << "  [WARN] Default output is built-in speakers — plug in wired headphones to avoid feedback.\n";
    } else {
        std::cout << "  [OK]   Default output is not built-in speakers.\n";
    }
    if (!any_bt) {
        std::cout << "  [OK]   Default devices are non-Bluetooth.\n";
    }
    std::cout << "  [INFO] If input is silent, grant Microphone access in System Settings -> Privacy & Security -> Microphone.\n";
}

std::optional<vt::AudioDeviceInfo> resolve_checked_or_report(const std::vector<vt::AudioDeviceInfo>& devices,
                                                             const std::string& query,
                                                             bool req_in,
                                                             bool req_out,
                                                             const char* label) {
    const auto res = vt::resolve_device_checked(devices, query, req_in, req_out);
    if (res.device.has_value()) {
        return res.device;
    }
    if (res.ambiguous) {
        std::cerr << "Error: Ambiguous " << label << " match '" << query << "' ("
                  << res.matches.size() << " candidates): ";
        for (size_t i = 0; i < res.matches.size(); ++i) {
            if (i > 0) std::cerr << ", ";
            std::cerr << "[" << res.matches[i].id << "] " << res.matches[i].name;
        }
        std::cerr << "\n";
        return std::nullopt;
    }
    std::cerr << "Error: Unable to resolve " << label
              << (query.empty() ? "" : (" matching '" + query + "'"))
              << ". Run --list-devices to inspect available devices.\n";
    return std::nullopt;
}

}  // namespace

int main(int argc, char* argv[]) {
    CliOptions opts;
    std::string parse_err;
    if (!parse_args(argc, argv, opts, parse_err)) {
        std::cerr << "Error: " << parse_err << "\n";
        return 1;
    }

    if (opts.help) {
        print_usage(std::cout, argv[0]);
        return 0;
    }
    if (opts.list_presets) {
        for (const char* name : vt::list_preset_names()) {
            std::cout << name << "\n";
        }
        return 0;
    }
    if (opts.list_midi) {
        std::cout << "MIDI Sources:\n";
        for (const auto& s : vt::MidiIo::list_sources()) {
            std::cout << "  " << s << "\n";
        }
        std::cout << "MIDI Destinations:\n";
        for (const auto& d : vt::MidiIo::list_destinations()) {
            std::cout << "  " << d << "\n";
        }
        return 0;
    }
    if (!opts.save_profile_name.empty()) {
        std::string save_err;
        if (!save_profile(opts.save_profile_name, opts, save_err)) {
            std::cerr << "Error: " << save_err << "\n";
            return 1;
        }
        std::cout << "Saved profile '" << opts.save_profile_name << "' to "
                  << profile_path(opts.save_profile_name) << "\n";
    }
    if (!opts.offline_in.empty() || !opts.offline_out.empty()) {
        return run_offline(opts);
    }

    const std::vector<vt::AudioDeviceInfo> devices = vt::enumerate_devices();
    if (opts.list_devices) {
        if (opts.json_output) {
            vt::print_device_list_json(devices, std::cout);
        } else {
            vt::print_device_list(devices, std::cout);
        }
        return 0;
    }
    if (opts.check_setup) {
        run_check_setup(devices);
        return 0;
    }

    const auto in_dev = resolve_checked_or_report(devices, opts.in_query, true, false, "input device");
    if (!in_dev.has_value()) {
        return 1;
    }
    const auto out_dev = resolve_checked_or_report(devices, opts.out_query, false, true, "primary output device");
    if (!out_dev.has_value()) {
        return 1;
    }
    if (opts.require_headphones && out_dev->is_built_in_speakers) {
        std::cerr << "Error: Refusing built-in speakers '" << out_dev->name
                  << "' (--require-headphones active). Plug in headphones or pass --out.\n";
        return 1;
    }

    std::optional<vt::AudioDeviceInfo> aux_dev;
    if (opts.aux_out_query.has_value()) {
        if (opts.aux_out_query->empty()) {
            std::cerr << "Error: --aux-out cannot be empty.\n";
            return 1;
        }
        aux_dev = resolve_checked_or_report(devices, *opts.aux_out_query, false, true, "auxiliary output device");
        if (!aux_dev.has_value()) {
            return 1;
        }
    }

    if (opts.stems && !aux_dev.has_value()) {
        std::cerr << "Warning: --stems only routes to --aux-out (e.g. --aux-out \"BlackHole 16ch\"); ignored without --aux-out.\n";
    } else if (opts.stems && aux_dev.has_value() && aux_dev->output_channels < 12) {
        std::cerr << "Warning: Auxiliary device '" << aux_dev->name << "' has only "
                  << aux_dev->output_channels << " output channels; stem routing uses up to 12.\n";
    }
    if (out_dev->is_built_in_speakers) {
        std::cerr << "Warning: Output is built-in speakers ('" << out_dev->name
                  << "'); use wired headphones to prevent acoustic feedback.\n";
    }
    if (in_dev->is_bluetooth || out_dev->is_bluetooth) {
        std::cerr << "Warning: Bluetooth device detected (HFP call mode / wireless latency typically exceeds 15 ms target).\n";
    }

    vt::AuhalConfig cfg;
    cfg.input_device = *in_dev;
    cfg.output_device = *out_dev;
    cfg.aux_output_device = aux_dev;
    cfg.buffer_frames = opts.buffer_frames;
    cfg.sample_rate = opts.sample_rate;
    cfg.follow_clock = opts.follow_clock;
    cfg.in_channel_1based = opts.in_ch;
    cfg.stems_mode = opts.stems;
    cfg.dry_mix = opts.dry_mix;
    cfg.dsp_config = opts.dsp;
    cfg.ready_chime = opts.ready_chime;
    cfg.enable_midi_events = opts.midi_out_target.has_value();
    cfg.midi_out.channel = static_cast<uint8_t>(opts.midi_ch - 1);
    cfg.midi_out.kick_note = static_cast<uint8_t>(opts.midi_kick);
    cfg.midi_out.snare_note = static_cast<uint8_t>(opts.midi_snare);
    cfg.midi_out.hat_note = static_cast<uint8_t>(opts.midi_hat);
    cfg.enable_record_ring = !opts.record_wav.empty();

    install_signal_handlers();

    vt::AuhalEngine engine;
    vt::MidiIo midi;
    if (opts.midi_out_target.has_value()) {
        std::string midi_err;
        if (!midi.start_output(*opts.midi_out_target, midi_err)) {
            std::cerr << "Error: " << midi_err << "\n";
            return 1;
        }
    }

    std::atomic<bool> live_bypass{opts.dsp.bypass};
    std::atomic<bool> live_perc_mute{opts.dsp.perc_mute};
    std::atomic<bool> live_tonal_mute{opts.dsp.tonal_mute};
    std::atomic<float> live_dry{opts.dry_mix};
    std::atomic<float> live_gain_db{opts.input_gain_db};
    std::atomic<float> live_sub_level{opts.dsp.sub_level};

    if (opts.midi_in_target.has_value()) {
        std::string midi_err;
        auto on_cc = [&](uint8_t /*ch*/, uint8_t cc, uint8_t val) {
            if (cc == opts.bypass_cc) {
                const bool b = (val >= 64);
                live_bypass.store(b, std::memory_order_relaxed);
                engine.set_bypass(b);
            } else if (cc == opts.dry_cc) {
                const float d = static_cast<float>(val) / 127.0f;
                live_dry.store(d, std::memory_order_relaxed);
                engine.set_dry_mix(d);
            } else if (cc == opts.perc_mute_cc) {
                const bool m = (val >= 64);
                live_perc_mute.store(m, std::memory_order_relaxed);
                engine.set_perc_mute(m);
            } else if (cc == opts.sub_cc) {
                const float s = 2.0f * static_cast<float>(val) / 127.0f;
                live_sub_level.store(s, std::memory_order_relaxed);
                engine.set_sub_level(s);
            }
        };
        if (!midi.start_input(*opts.midi_in_target, on_cc, midi_err)) {
            std::cerr << "Error: " << midi_err << "\n";
            return 1;
        }
    }

    std::string start_err;
    if (!engine.start(cfg, start_err)) {
        std::cerr << "Error starting audio engine: " << start_err << "\n";
        return 1;
    }

    vt::WavStreamWriter recorder;
    if (!opts.record_wav.empty()) {
        std::string rec_err;
        if (!recorder.open(opts.record_wav, static_cast<uint32_t>(std::lround(engine.snapshot_stats().engine_sr)), rec_err)) {
            std::cerr << "Error: " << rec_err << "\n";
            engine.stop();
            return 1;
        }
    }

    const vt::AuhalStats init_stats = engine.snapshot_stats();
    const double in_ms = 1000.0 * static_cast<double>(init_stats.actual_in_frames) / init_stats.actual_in_sr;
    const double prefill_ms = 1000.0 * static_cast<double>(init_stats.target_prefill_primary) / init_stats.engine_sr;
    const double out_ms = 1000.0 * static_cast<double>(init_stats.actual_out_frames) / init_stats.actual_out_sr;

    std::cout << std::fixed << std::setprecision(2)
              << "voice-transducer running (Ctrl+C to stop)\n"
              << "  Input   : [" << in_dev->id << "] " << in_dev->name
              << " (" << in_dev->input_channels << "ch";
    if (opts.in_ch > 0) std::cout << ", ch " << opts.in_ch;
    std::cout << ", " << init_stats.actual_in_sr << " Hz, " << init_stats.actual_in_frames << " frames)\n"
              << "  Primary : [" << out_dev->id << "] " << out_dev->name
              << " (" << out_dev->output_channels << "ch, " << init_stats.actual_out_sr
              << " Hz, " << init_stats.actual_out_frames << " frames, prefill "
              << init_stats.target_prefill_primary << " frames)\n";
    if (aux_dev.has_value()) {
        std::cout << "  Aux Out : [" << aux_dev->id << "] " << aux_dev->name
                  << " (" << aux_dev->output_channels << "ch, " << init_stats.actual_aux_sr
                  << " Hz, " << init_stats.actual_aux_frames << " frames, prefill "
                  << init_stats.target_prefill_aux << " frames"
                  << (opts.stems ? ", stems ch1-12" : "") << ")\n";
    }
    std::cout << "  Engine  : " << init_stats.engine_sr << " Hz, dry-mix " << opts.dry_mix
              << ", gain " << opts.input_gain_db << " dB"
              << (opts.preset_name.empty() ? "" : (", preset " + opts.preset_name))
              << ", software+buffer round-trip ~" << (in_ms + prefill_ms + out_ms) << " ms\n"
              << std::flush;

    TerminalRawGuard tty_guard;
    if (opts.hotkeys) {
        tty_guard.enable();
    }

    int exit_code = 0;
    bool reconnecting = false;
    std::vector<vt::MidiEvent> midi_buf(256);
    std::vector<vt::StereoSample> rec_buf(4096);
    auto last_meter = std::chrono::steady_clock::now();
    auto last_reconnect_try = std::chrono::steady_clock::now();
    uint64_t prev_k = 0, prev_s = 0, prev_h = 0;

    const auto flush_midi = [&]() {
        if (opts.midi_out_target.has_value()) {
            const size_t n_midi = engine.drain_midi_events(midi_buf.data(), midi_buf.size());
            if (n_midi > 0) {
                midi.send_batch(midi_buf.data(), n_midi);
            }
            const auto offs = engine.active_note_offs();
            if (!offs.empty()) {
                midi.send_batch(offs.data(), offs.size());
            }
        }
    };

    const auto loop_sleep = opts.midi_out_target.has_value()
                                ? std::chrono::milliseconds(2)
                                : std::chrono::milliseconds(10);

    while (g_stop_requested == 0 && (engine.is_running() || reconnecting)) {
        if (opts.midi_out_target.has_value() && engine.is_running()) {
            const size_t n_midi = engine.drain_midi_events(midi_buf.data(), midi_buf.size());
            if (n_midi > 0) {
                midi.send_batch(midi_buf.data(), n_midi);
            }
        }
        if (recorder.is_open() && engine.is_running()) {
            size_t n_rec = engine.drain_record_samples(rec_buf.data(), rec_buf.size());
            while (n_rec > 0) {
                recorder.append(rec_buf.data(), n_rec);
                n_rec = engine.drain_record_samples(rec_buf.data(), rec_buf.size());
            }
        }
        if (opts.hotkeys && tty_guard.active) {
            char ch = 0;
            while (read(STDIN_FILENO, &ch, 1) == 1) {
                if (ch == 'm' || ch == ' ') {
                    const bool b = !live_bypass.load(std::memory_order_relaxed);
                    live_bypass.store(b, std::memory_order_relaxed);
                    engine.set_bypass(b);
                } else if (ch == 'p') {
                    const bool m = !live_perc_mute.load(std::memory_order_relaxed);
                    live_perc_mute.store(m, std::memory_order_relaxed);
                    engine.set_perc_mute(m);
                } else if (ch == 't') {
                    const bool m = !live_tonal_mute.load(std::memory_order_relaxed);
                    live_tonal_mute.store(m, std::memory_order_relaxed);
                    engine.set_tonal_mute(m);
                } else if (ch == '[') {
                    const float d = std::max(0.0f, live_dry.load(std::memory_order_relaxed) - 0.1f);
                    live_dry.store(d, std::memory_order_relaxed);
                    engine.set_dry_mix(d);
                } else if (ch == ']') {
                    const float d = std::min(1.0f, live_dry.load(std::memory_order_relaxed) + 0.1f);
                    live_dry.store(d, std::memory_order_relaxed);
                    engine.set_dry_mix(d);
                } else if (ch == '-') {
                    const float g = std::max(-24.0f, live_gain_db.load(std::memory_order_relaxed) - 3.0f);
                    live_gain_db.store(g, std::memory_order_relaxed);
                    engine.set_input_gain(vt::db_to_lin(g));
                } else if (ch == '=' || ch == '+') {
                    const float g = std::min(36.0f, live_gain_db.load(std::memory_order_relaxed) + 3.0f);
                    live_gain_db.store(g, std::memory_order_relaxed);
                    engine.set_input_gain(vt::db_to_lin(g));
                } else if (ch == 'q') {
                    g_stop_requested = 1;
                }
            }
        }

        if (!reconnecting && (engine.device_lost() || engine.sample_rate_changed())) {
            const char* reason = engine.device_lost() ? "Audio device disconnected" : "Sample rate changed";
            if (opts.fail_fast || opts.no_reconnect) {
                std::cerr << "\nError: " << reason << " — exiting (--fail-fast/--no-reconnect).\n";
                exit_code = 2;
                break;
            }
            std::cerr << "\nWarning: " << reason << " — waiting to reconnect (Ctrl+C to stop)...\n";
            flush_midi();
            engine.stop();
            reconnecting = true;
            last_reconnect_try = std::chrono::steady_clock::now() - std::chrono::milliseconds(400);
        }

        if (reconnecting) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_reconnect_try >= std::chrono::milliseconds(400)) {
                last_reconnect_try = now;
                const auto fresh = vt::enumerate_devices();
                const auto r_in = vt::resolve_device_checked(fresh, opts.in_query, true, false).device;
                const auto r_out = vt::resolve_device_checked(fresh, opts.out_query, false, true).device;
                std::optional<vt::AudioDeviceInfo> r_aux;
                if (opts.aux_out_query.has_value()) {
                    r_aux = vt::resolve_device_checked(fresh, *opts.aux_out_query, false, true).device;
                }
                const bool safe_out = r_out.has_value() && (!opts.require_headphones || !r_out->is_built_in_speakers);
                if (r_in.has_value() && safe_out && (!opts.aux_out_query.has_value() || r_aux.has_value())) {
                    cfg.input_device = *r_in;
                    cfg.output_device = *r_out;
                    cfg.aux_output_device = r_aux;
                    cfg.dry_mix = live_dry.load(std::memory_order_relaxed);
                    cfg.dsp_config.bypass = live_bypass.load(std::memory_order_relaxed);
                    cfg.dsp_config.perc_mute = live_perc_mute.load(std::memory_order_relaxed);
                    cfg.dsp_config.tonal_mute = live_tonal_mute.load(std::memory_order_relaxed);
                    cfg.dsp_config.input_gain = vt::db_to_lin(live_gain_db.load(std::memory_order_relaxed));
                    cfg.dsp_config.sub_level = live_sub_level.load(std::memory_order_relaxed);
                    std::string re_err;
                    if (engine.start(cfg, re_err)) {
                        reconnecting = false;
                        std::cerr << "Reconnected successfully.\n";
                    }
                }
            }
        }

        if (opts.meter && !reconnecting) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_meter >= std::chrono::milliseconds(100)) {
                last_meter = now;
                const auto st = engine.snapshot_stats();
                const float in_db = vt::lin_to_db(st.in_rms);
                const float out_db = vt::lin_to_db(st.out_rms);
                const char k_ch = (st.kick_count > prev_k) ? 'K' : '.';
                const char s_ch = (st.snare_count > prev_s) ? 'S' : '.';
                const char h_ch = (st.hat_count > prev_h) ? 'H' : '.';
                prev_k = st.kick_count;
                prev_s = st.snare_count;
                prev_h = st.hat_count;
                std::cout << "\r" << std::fixed << std::setprecision(1)
                          << "IN:" << std::setw(5) << in_db << "dB "
                          << "OUT:" << std::setw(5) << out_db << "dB "
                          << "KNEE:" << st.clipped_count << " "
                          << "F0:" << std::setw(6) << (st.last_voiced ? st.last_f0_hz : 0.0f) << "Hz("
                          << (st.last_voiced ? format_note_cents(st.last_f0_hz) : "--") << ") "
                          << "F1:" << std::setw(3) << static_cast<int>(st.last_f1_hz) << " "
                          << "F2:" << std::setw(4) << static_cast<int>(st.last_f2_hz) << " "
                          << "[" << k_ch << s_ch << h_ch << "] "
                          << (live_bypass.load(std::memory_order_relaxed) ? "[BYP]" : "[LIVE]")
                          << "   " << std::flush;
            }
        }

        std::this_thread::sleep_for(loop_sleep);
    }

    tty_guard.restore();
    engine.stop();
    flush_midi();
    if (recorder.is_open()) {
        size_t n_rec = engine.drain_record_samples(rec_buf.data(), rec_buf.size());
        while (n_rec > 0) {
            recorder.append(rec_buf.data(), n_rec);
            n_rec = engine.drain_record_samples(rec_buf.data(), rec_buf.size());
        }
        recorder.close();
    }
    midi.stop();

    const vt::AuhalStats final_stats = engine.snapshot_stats();
    std::cout << (opts.meter ? "\n" : "")
              << std::fixed << std::setprecision(3)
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
              << "  Peak / knee / non-fin  : " << final_stats.peak_abs << " / "
              << final_stats.clipped_count << " / " << final_stats.non_finite_count << "\n"
              << "  Triggers (K / S / H)   : " << final_stats.kick_count << " / "
              << final_stats.snare_count << " / " << final_stats.hat_count << "\n";
    if (!opts.record_wav.empty()) {
        std::cout << "  Recorded WAV           : " << opts.record_wav
                  << " (" << recorder.frames_written() << " frames)\n";
    }

    return exit_code;
}
