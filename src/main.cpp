// Parses routing/DSP/MIDI/offline flags, manages profiles, hot-plug recovery, calibration, live meter/hotkeys, and telemetry.

#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"
#include "audio/midi_io.hpp"
#include "dsp/presets.hpp"
#include "dsp/vt_c_api.h"
#include "dsp/wav_io.hpp"

#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <ctime>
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
        if (!isatty(STDIN_FILENO)) return;
        if (tcgetattr(STDIN_FILENO, &orig) != 0) return;
        termios raw = orig;
        raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) active = true;
    }
    void restore() {
        if (active) {
            tcsetattr(STDIN_FILENO, TCSANOW, &orig);
            active = false;
        }
    }
    ~TerminalRawGuard() { restore(); }
};

const char* drum_label(vt::DrumClass d) noexcept {
    switch (d) {
        case vt::DrumClass::Kick:  return "kick";
        case vt::DrumClass::Snare: return "snare";
        case vt::DrumClass::HiHat: return "hat";
        default:                   return "none";
    }
}

std::string timestamp_now() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t tt = system_clock::to_time_t(now);
    std::tm tm_buf{};
    localtime_r(&tt, &tm_buf);
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S")
        << "." << std::setw(3) << std::setfill('0') << ms.count();
    return oss.str();
}

void print_hotkey_help(std::ostream& os) {
    os << "Live hotkeys:\n"
       << "  m / Space : toggle bypass\n"
       << "  p         : toggle percussion mute\n"
       << "  t         : toggle tonal mute\n"
       << "  b         : toggle breath bypass\n"
       << "  v         : cycle synth voice (saw/sub/keys/harmonic/drone)\n"
       << "  , / .     : previous / next preset\n"
       << "  [ / ]     : dry mix -0.1 / +0.1\n"
       << "  - / = (+) : input gain -3 / +3 dB\n"
       << "  s / S     : sub-octave level -0.1 / +0.1\n"
       << "  k / K     : percussion bus level -0.1 / +0.1\n"
       << "  u / U     : tonal bus level -0.1 / +0.1\n"
       << "  l / L     : toggle lock-timbre (preserve voice/formants/levels across presets)\n"
       << "  f / F     : formant shift -1 / +1 semitone\n"
       << "  r / R     : resonator Q -0.2 / +0.2\n"
       << "  d / D     : drone level -0.05 / +0.05\n"
       << "  { / }     : percussion threshold scale -0.1 / +0.1\n"
       << "  ?         : full readable status\n"
       << "  h         : show this hotkey cheat sheet\n"
       << "  q         : quit\n" << std::flush;
}

void print_usage(std::ostream& os, const char* prog) {
    os << "Usage: " << prog << " [options]\n\n"
       << "Live Voice & Beatbox Musical Transducer (macOS CoreAudio AUHAL + portable libdsp)\n\n"
       << "Discovery & Setup:\n"
       << "  --list-devices              List CoreAudio devices and exit\n"
       << "  --json                      Format --list-devices output as JSON\n"
       << "  --list-presets              List presets with descriptions and exit\n"
       << "  --list-midi                 List CoreMIDI input/output ports and exit\n"
       << "  --check-setup               Check BlackHole, headphone safety, Bluetooth, and rates\n"
       << "  --calibrate <sec>           Measure ambient room noise and print recommended gate/hpf/thresh\n"
       << "  --version, -V               Print version string and exit\n"
       << "  --help, -h                  Show this help message and exit\n\n"
       << "Audio Routing & Clock:\n"
       << "  --in <id|substr>            Input microphone device (default: system default input)\n"
       << "  --out <id|substr>           Primary monitoring output (default: system default output)\n"
       << "  --aux-out <id|substr>       Optional secondary output (e.g. \"BlackHole 16ch\")\n"
       << "  --no-primary-out            Aux output only (alias: --aux-only; avoids DAW comb filtering)\n"
       << "  --midi-only                 Run trackers + --midi-out without any audio output bus\n"
       << "  --exact                     Require exact device name match (no substring fallback)\n"
       << "  --in-ch <1..N|0|all>        Capture channel (default: Ch 1 on multi-ch; 0/all downmixes)\n"
       << "  --out-ch <1..N>             Start primary stereo output at 1-based channel pair (default: 1)\n"
       << "  --stems                     Aux outputs stems starting at --stem-start-ch\n"
       << "  --stem-layout <layout>      stereo12 (default), stereo8, stereo6_3to8, mono6, or compact4\n"
       << "  --stem-start-ch <1..N>      Starting channel for stems (default: 1; 3 for stereo6_3to8)\n"
       << "  --buffer <frames>           Requested AUHAL buffer frames [32..512] (default: 64)\n"
       << "  --sr <hz|auto>              Sample rate [44100|48000|88200|96000|176400|192000|auto]\n"
       << "  --follow-clock              Keep existing CoreAudio device sample rates unchanged\n"
       << "  --safe-bt-mic               Use built-in mic instead of Bluetooth HFP headset mic\n"
       << "  --require-headphones        Refuse built-in speakers output (alias: --no-speakers)\n"
       << "  --wait-for-device           Wait and retry on startup until configured devices appear\n"
       << "  --watchdog-ms <ms>          Input-callback stall watchdog [250..10000] (auto 2000 w/ wait/fail-fast)\n"
       << "  --fail-fast                 Exit non-zero (2) immediately on USB unplug or SR reset\n"
       << "  --no-reconnect              Do not attempt automatic device reconnect on disconnect\n\n"
       << "DSP, Calibration & Presets:\n"
       << "  --preset <name>             Apply named preset (applied before explicit DSP flags)\n"
       << "  --voice <name>              Tonal oscillator: saw|sub|keys|harmonic|drone\n"
       << "  --dry-mix <0..1>            Dry voice monitor blend [0.0..1.0] (default: 0.0)\n"
       << "  --input-gain <dB>           Input preamp trim [-24..+36] dB (default: 0)\n"
       << "  --output-trim <dB>          Output trim before soft limiter [-24..+24] dB (default: 0)\n"
       << "  --perc-level <0..2>         Percussion synth bus level (default: 1.0)\n"
       << "  --tonal-level <0..2>        Tonal synth bus level (default: 1.0)\n"
       << "  --gate <dB>                 Stage-bleed input gate [-90..-6] dB (default: off)\n"
       << "  --hpf <hz>                  Wind/rumble high-pass filter [5..300] Hz (default: 5)\n"
       << "  --thresh <dB>               Tonal enter threshold [-80..-10] dBFS (default: -50)\n"
       << "  --perc-thresh <scale>       Global percussion threshold scale [0.1..4.0]\n"
       << "  --kick-thresh <scale>       Kick threshold scale [0.25..4.0]\n"
       << "  --snare-thresh <scale>      Snare threshold scale [0.25..4.0]\n"
       << "  --hat-thresh <scale>        Hi-hat threshold scale [0.25..4.0]\n"
       << "  --perc-cooldown <ms>        Percussion retrigger cooldown [15..200] ms (default: 35)\n"
       << "  --voicing-d-prime <0.2..0.65> CMNDF unvoicing threshold (default: 0.30; higher=rough bass)\n"
       << "  --tonal-only, --no-perc     Disable percussion triggers & suppression\n"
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
       << "  --kick-hz / --kick-decay / --snare-hz / --snare-decay / --hat-decay\n"
       << "  --start-bypassed            Begin in bypassed state\n"
       << "  --lock-timbre               Preserve voice/formants/levels when switching presets\n"
       << "  --bypass-mode <dry|mute>    dry=pass post-gain/gate dry, mute=silence wet output\n\n"
       << "MIDI, Control & Telemetry:\n"
       << "  --midi-out <virtual|substr> Emit drum notes + tonal pitch/CC via CoreMIDI\n"
       << "  --midi-in <all|substr>      Accept MIDI CC & Program Change preset switching\n"
       << "  --midi-in-ch <all|1..16>    Filter incoming MIDI CC/PC by channel (default: all)\n"
       << "  --midi-ch <1..16>           Default MIDI channel for drum & tonal output (default: 1)\n"
       << "  --midi-drum-ch <1..16>      Dedicated drum MIDI channel (overrides --midi-ch)\n"
       << "  --midi-tonal-ch <1..16>     Dedicated tonal MIDI channel (overrides --midi-ch)\n"
       << "  --midi-retrigger-st <0.5..12> Retrigger tonal MIDI note interval (default: 2.0; 1.0 for scat)\n"
       << "  --midi-kick / --midi-snare / --midi-hat <0..127>\n"
       << "  --bypass-cc <0..127>        CC controlling bypass (default: 64)\n"
       << "  --bypass-cc-mode <toggle|hold> Edge-toggle (default) or level-hold sustain pedal\n"
       << "  --bypass-note <0..127>      Note-On footswitch toggling bypass (default: off)\n"
       << "  --dry-cc / --perc-mute-cc / --tonal-mute-cc / --sub-cc / --drone-hz-cc <0..127>\n"
       << "  --kick-hz-cc / --kick-decay-cc / --snare-hz-cc / --snare-decay-cc / --hat-decay-cc\n"
       << "  --perc-thresh-cc / --kick-thresh-cc / --snare-thresh-cc / --hat-thresh-cc <0..127>\n"
       << "  --formant-shift-cc / --resonator-q-cc / --voice-cc <0..127>\n"
       << "  --meter                     Show opt-in 10 Hz single-line VU/pitch/trigger meter\n"
       << "  --hotkeys                   Live keys (m/Space p t b v ,/. [/] -/= s/S k/K u/U l/L f/F r/R d/D {/} ?=status h=help q=quit)\n"
       << "  --ready-chime               Play brief C5 chime on initial audio engine start\n"
       << "  --profile <name>            Load ~/.config/voice-transducer/<name>.cfg\n"
       << "  --save-profile <name>       Save current options as ~/.config/voice-transducer/<name>.cfg\n"
       << "  --save-only                 Exit cleanly after --save-profile without starting audio\n\n"
       << "Offline & Recording:\n"
       << "  --offline-in <in.wav>       Process WAV file offline without CoreAudio\n"
       << "  --offline-out <out.wav>     Write processed 32-bit float stereo WAV\n"
       << "  --offline-stems <prefix>    Write <prefix>_{mix,kick,snare,hat,tonal,dry}.wav\n"
       << "  --dump-features <out.csv>   Export strictly uniform-hop tracking features CSV in offline mode\n"
       << "  --dump-events               Also emit extra CSV rows at drum trigger / tonal onset samples\n"
       << "  --hop-ms <ms>               CSV uniform hop period in ms (default: 5.0)\n"
       << "  --record <out.wav>          Record live stereo output to WAV via lock-free ring\n";
}

bool parse_uint32_strict(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '-' || s[0] == '+') return false;
    char* end = nullptr;
    const unsigned long val = std::strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || val > 0xFFFFFFFFul) return false;
    out = static_cast<uint32_t>(val);
    return true;
}

bool parse_double_strict(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const double val = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0' || !std::isfinite(val)) return false;
    out = val;
    return true;
}

bool is_supported_sample_rate(double sr) {
    static constexpr double kRates[] = {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
    for (double r : kRates) {
        if (std::abs(sr - r) <= 0.5) return true;
    }
    return false;
}

bool is_valid_profile_name(const std::string& name) {
    return !name.empty() && name.find('/') == std::string::npos &&
           name.find('\\') == std::string::npos && name.find("..") == std::string::npos;
}

std::string profile_path(const std::string& name) {
    const char* home = std::getenv("HOME");
    std::string base = (home != nullptr) ? std::string(home) : ".";
    return base + "/.config/voice-transducer/" + name + ".cfg";
}

void ensure_profile_dir() {
    const char* home = std::getenv("HOME");
    if (home == nullptr) return;
    std::string d1 = std::string(home) + "/.config";
    std::string d2 = d1 + "/voice-transducer";
    mkdir(d1.c_str(), 0755);
    mkdir(d2.c_str(), 0755);
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool looks_like_webcam_or_virtual(const std::string& name) {
    const std::string lo = to_lower(name);
    return lo.find("iphone") != std::string::npos ||
           lo.find("webcam") != std::string::npos ||
           lo.find("camera") != std::string::npos ||
           lo.find("hdmi") != std::string::npos ||
           lo.find("display") != std::string::npos ||
           lo.find("blackhole") != std::string::npos ||
           lo.find("virtual") != std::string::npos;
}

struct CliOptions {
    bool list_devices = false;
    bool json_output = false;
    bool list_presets = false;
    bool list_midi = false;
    bool check_setup = false;
    bool version = false;
    bool help = false;
    float calibrate_sec = 0.0f;

    std::string in_query;
    std::string out_query;
    std::optional<std::string> aux_out_query;
    bool no_primary_out = false;
    bool midi_only = false;
    bool exact_device = false;
    uint32_t in_ch = 0;
    bool in_ch_explicit = false;
    uint32_t out_ch = 1;
    uint32_t stem_start_ch = 1;
    bool stem_start_ch_explicit = false;
    bool stems = false;
    vt::StemLayout stem_layout = vt::StemLayout::Stereo12;
    uint32_t buffer_frames = 64;
    double sample_rate = 48000.0;
    bool follow_clock = false;
    bool safe_bt_mic = false;
    bool require_headphones = false;
    bool wait_for_device = false;
    uint32_t watchdog_ms = 0;
    bool watchdog_explicit = false;
    bool fail_fast = false;
    bool no_reconnect = false;

    std::string preset_name;
    std::string profile_name;
    std::string save_profile_name;
    bool save_only = false;
    float dry_mix = 0.0f;
    bool dry_mix_explicit = false;
    float input_gain_db = 0.0f;
    float output_trim_db = 0.0f;
    vt::EngineConfig dsp{};

    std::optional<std::string> midi_out_target;
    std::optional<std::string> midi_in_target;
    uint32_t midi_in_ch = 0;  // 0 = all, 1..16 = filter incoming MIDI channel
    uint32_t midi_ch = 1;
    uint32_t midi_drum_ch = 0;
    uint32_t midi_tonal_ch = 0;
    float midi_retrigger_st = 2.0f;
    bool midi_retrigger_explicit = false;
    uint32_t midi_kick = 36;
    uint32_t midi_snare = 38;
    uint32_t midi_hat = 42;
    uint32_t bypass_cc = 64;
    bool bypass_cc_toggle = true;
    uint32_t bypass_note = 200;  // >= 128 = disabled
    uint32_t dry_cc = 1;
    uint32_t perc_mute_cc = 65;
    uint32_t tonal_mute_cc = 66;
    uint32_t sub_cc = 74;
    uint32_t drone_hz_cc = 200;
    uint32_t kick_hz_cc = 200;
    uint32_t kick_decay_cc = 200;
    uint32_t snare_hz_cc = 200;
    uint32_t snare_decay_cc = 200;
    uint32_t hat_decay_cc = 200;
    uint32_t perc_thresh_cc = 200;
    uint32_t kick_thresh_cc = 200;
    uint32_t snare_thresh_cc = 200;
    uint32_t hat_thresh_cc = 200;
    uint32_t formant_shift_cc = 200;
    uint32_t resonator_q_cc = 200;
    uint32_t voice_cc = 200;

    bool meter = false;
    bool hotkeys = false;
    bool ready_chime = false;
    bool lock_timbre = false;

    std::string offline_in;
    std::string offline_out;
    std::string offline_stems;
    std::string dump_features;
    bool dump_events = false;
    float hop_ms = 5.0f;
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
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#') continue;
        lines.push_back(line);
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (line.substr(0, eq) == "preset") {
            const std::string v = line.substr(eq + 1);
            opts.preset_name = v;
            vt::apply_preset(v, opts.dsp);
        }
    }
    for (const auto& entry : lines) {
        const size_t eq = entry.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = entry.substr(0, eq);
        const std::string v = entry.substr(eq + 1);
        double d = 0.0;
        uint32_t u = 0;
        vt::SynthVoice sv{};
        if (k == "preset") continue;
        else if (k == "in") opts.in_query = v;
        else if (k == "out") opts.out_query = v;
        else if (k == "aux_out" && !v.empty()) opts.aux_out_query = v;
        else if (k == "no_primary_out") opts.no_primary_out = (v == "1");
        else if (k == "midi_only") opts.midi_only = (v == "1");
        else if (k == "exact") opts.exact_device = (v == "1");
        else if (k == "in_ch") {
            opts.in_ch_explicit = true;
            if (v == "all" || v == "0") opts.in_ch = 0;
            else if (parse_uint32_strict(v, u)) opts.in_ch = u;
        }
        else if (k == "out_ch" && parse_uint32_strict(v, u) && u >= 1) opts.out_ch = u;
        else if (k == "stem_start_ch" && parse_uint32_strict(v, u) && u >= 1) {
            opts.stem_start_ch = u;
            if (u != 1) opts.stem_start_ch_explicit = true;
        }
        else if (k == "stem_layout") {
            if (v == "mono6") opts.stem_layout = vt::StemLayout::Mono6;
            else if (v == "compact4") opts.stem_layout = vt::StemLayout::Compact4;
            else if (v == "stereo8") opts.stem_layout = vt::StemLayout::Stereo8;
            else if (v == "stereo6_3to8") opts.stem_layout = vt::StemLayout::Stereo6_3to8;
            else opts.stem_layout = vt::StemLayout::Stereo12;
        }
        else if (k == "watchdog_ms" && parse_uint32_strict(v, u)) {
            opts.watchdog_ms = u;
            if (u > 0) opts.watchdog_explicit = true;
        }
        else if (k == "buffer" && parse_uint32_strict(v, u)) opts.buffer_frames = u;
        else if (k == "sr" && parse_double_strict(v, d)) opts.sample_rate = d;
        else if (k == "follow_clock") opts.follow_clock = (v == "1");
        else if (k == "safe_bt_mic") opts.safe_bt_mic = (v == "1");
        else if (k == "stems") opts.stems = (v == "1");
        else if (k == "voice" && vt::parse_voice_name(v, sv)) opts.dsp.voice = sv;
        else if (k == "dry_mix" && parse_double_strict(v, d)) { opts.dry_mix = static_cast<float>(d); opts.dry_mix_explicit = true; }
        else if (k == "input_gain_db" && parse_double_strict(v, d)) { opts.input_gain_db = static_cast<float>(d); opts.dsp.input_gain = vt::db_to_lin(opts.input_gain_db); }
        else if (k == "output_trim_db" && parse_double_strict(v, d)) { opts.output_trim_db = static_cast<float>(d); opts.dsp.output_trim = vt::db_to_lin(opts.output_trim_db); }
        else if (k == "perc_level" && parse_double_strict(v, d)) opts.dsp.perc_level = static_cast<float>(d);
        else if (k == "tonal_level" && parse_double_strict(v, d)) opts.dsp.tonal_level = static_cast<float>(d);
        else if (k == "thresh_db" && parse_double_strict(v, d)) { opts.dsp.tonal_enter_db = static_cast<float>(d); opts.dsp.tonal_exit_db = static_cast<float>(d - 4.0); }
        else if (k == "perc_thresh" && parse_double_strict(v, d)) opts.dsp.perc_thresh_scale = static_cast<float>(d);
        else if (k == "kick_thresh" && parse_double_strict(v, d)) opts.dsp.kick_thresh_scale = static_cast<float>(d);
        else if (k == "snare_thresh" && parse_double_strict(v, d)) opts.dsp.snare_thresh_scale = static_cast<float>(d);
        else if (k == "hat_thresh" && parse_double_strict(v, d)) opts.dsp.hat_thresh_scale = static_cast<float>(d);
        else if (k == "perc_cooldown" && parse_double_strict(v, d)) opts.dsp.perc_cooldown_ms = static_cast<float>(d);
        else if (k == "voicing_d_prime" && parse_double_strict(v, d)) opts.dsp.voicing_d_prime_exit = static_cast<float>(d);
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
        else if (k == "drone_ratio" && parse_double_strict(v, d)) opts.dsp.drone_ratio = static_cast<float>(d);
        else if (k == "kick_hz" && parse_double_strict(v, d)) opts.dsp.kick_freq_hz = static_cast<float>(d);
        else if (k == "kick_decay" && parse_double_strict(v, d)) opts.dsp.kick_decay_ms = static_cast<float>(d);
        else if (k == "snare_hz" && parse_double_strict(v, d)) opts.dsp.snare_freq_hz = static_cast<float>(d);
        else if (k == "snare_decay" && parse_double_strict(v, d)) opts.dsp.snare_decay_ms = static_cast<float>(d);
        else if (k == "hat_decay" && parse_double_strict(v, d)) opts.dsp.hat_decay_ms = static_cast<float>(d);
        else if (k == "bypass_mode") opts.dsp.bypass_mode = (v == "mute") ? vt::BypassMode::MuteWet : vt::BypassMode::Dry;
        else if (k == "midi_out" && !v.empty()) opts.midi_out_target = v;
        else if (k == "midi_in" && !v.empty()) opts.midi_in_target = v;
        else if (k == "midi_in_ch") {
            if (v == "all" || v == "0") opts.midi_in_ch = 0;
            else if (parse_uint32_strict(v, u) && u >= 1 && u <= 16) opts.midi_in_ch = u;
        }
        else if (k == "midi_ch" && parse_uint32_strict(v, u) && u >= 1 && u <= 16) opts.midi_ch = u;
        else if (k == "midi_drum_ch" && parse_uint32_strict(v, u) && u >= 1 && u <= 16) opts.midi_drum_ch = u;
        else if (k == "midi_tonal_ch" && parse_uint32_strict(v, u) && u >= 1 && u <= 16) opts.midi_tonal_ch = u;
        else if (k == "midi_retrigger_st" && parse_double_strict(v, d)) { opts.midi_retrigger_st = static_cast<float>(d); opts.midi_retrigger_explicit = true; }
        else if (k == "midi_kick" && parse_uint32_strict(v, u) && u <= 127) opts.midi_kick = u;
        else if (k == "midi_snare" && parse_uint32_strict(v, u) && u <= 127) opts.midi_snare = u;
        else if (k == "midi_hat" && parse_uint32_strict(v, u) && u <= 127) opts.midi_hat = u;
        else if (k == "bypass_cc" && parse_uint32_strict(v, u) && u <= 127) opts.bypass_cc = u;
        else if (k == "bypass_cc_mode") opts.bypass_cc_toggle = (v != "hold");
        else if (k == "bypass_note" && parse_uint32_strict(v, u) && u <= 127) opts.bypass_note = u;
        else if (k == "lock_timbre") opts.lock_timbre = (v == "1");
        else if (k == "dry_cc" && parse_uint32_strict(v, u) && u <= 127) opts.dry_cc = u;
        else if (k == "perc_mute_cc" && parse_uint32_strict(v, u) && u <= 127) opts.perc_mute_cc = u;
        else if (k == "tonal_mute_cc" && parse_uint32_strict(v, u) && u <= 127) opts.tonal_mute_cc = u;
        else if (k == "sub_cc" && parse_uint32_strict(v, u) && u <= 127) opts.sub_cc = u;
        else if (k == "drone_hz_cc" && parse_uint32_strict(v, u) && u <= 127) opts.drone_hz_cc = u;
        else if (k == "kick_hz_cc" && parse_uint32_strict(v, u) && u <= 127) opts.kick_hz_cc = u;
        else if (k == "kick_decay_cc" && parse_uint32_strict(v, u) && u <= 127) opts.kick_decay_cc = u;
        else if (k == "snare_hz_cc" && parse_uint32_strict(v, u) && u <= 127) opts.snare_hz_cc = u;
        else if (k == "snare_decay_cc" && parse_uint32_strict(v, u) && u <= 127) opts.snare_decay_cc = u;
        else if (k == "hat_decay_cc" && parse_uint32_strict(v, u) && u <= 127) opts.hat_decay_cc = u;
        else if (k == "perc_thresh_cc" && parse_uint32_strict(v, u) && u <= 127) opts.perc_thresh_cc = u;
        else if (k == "kick_thresh_cc" && parse_uint32_strict(v, u) && u <= 127) opts.kick_thresh_cc = u;
        else if (k == "snare_thresh_cc" && parse_uint32_strict(v, u) && u <= 127) opts.snare_thresh_cc = u;
        else if (k == "hat_thresh_cc" && parse_uint32_strict(v, u) && u <= 127) opts.hat_thresh_cc = u;
        else if (k == "formant_shift_cc" && parse_uint32_strict(v, u) && u <= 127) opts.formant_shift_cc = u;
        else if (k == "resonator_q_cc" && parse_uint32_strict(v, u) && u <= 127) opts.resonator_q_cc = u;
        else if (k == "voice_cc" && parse_uint32_strict(v, u) && u <= 127) opts.voice_cc = u;
        else if (k == "require_headphones") opts.require_headphones = (v == "1");
        else if (k == "wait_for_device") opts.wait_for_device = (v == "1");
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
        << "no_primary_out=" << (opts.no_primary_out ? 1 : 0) << "\n"
        << "midi_only=" << (opts.midi_only ? 1 : 0) << "\n"
        << "exact=" << (opts.exact_device ? 1 : 0) << "\n"
        << "in_ch=" << opts.in_ch << "\n"
        << "out_ch=" << opts.out_ch << "\n"
        << "stem_start_ch=" << opts.stem_start_ch << "\n"
        << "stem_layout=" << (opts.stem_layout == vt::StemLayout::Compact4 ? "compact4" : (opts.stem_layout == vt::StemLayout::Stereo6_3to8 ? "stereo6_3to8" : (opts.stem_layout == vt::StemLayout::Stereo8 ? "stereo8" : (opts.stem_layout == vt::StemLayout::Mono6 ? "mono6" : "stereo12")))) << "\n"
        << "watchdog_ms=" << opts.watchdog_ms << "\n"
        << "buffer=" << opts.buffer_frames << "\n"
        << "sr=" << opts.sample_rate << "\n"
        << "follow_clock=" << (opts.follow_clock ? 1 : 0) << "\n"
        << "safe_bt_mic=" << (opts.safe_bt_mic ? 1 : 0) << "\n"
        << "stems=" << (opts.stems ? 1 : 0) << "\n"
        << "preset=" << opts.preset_name << "\n"
        << "voice=" << vt::voice_name(opts.dsp.voice) << "\n"
        << "dry_mix=" << opts.dry_mix << "\n"
        << "input_gain_db=" << opts.input_gain_db << "\n"
        << "output_trim_db=" << opts.output_trim_db << "\n"
        << "perc_level=" << opts.dsp.perc_level << "\n"
        << "tonal_level=" << opts.dsp.tonal_level << "\n"
        << "thresh_db=" << opts.dsp.tonal_enter_db << "\n"
        << "perc_thresh=" << opts.dsp.perc_thresh_scale << "\n"
        << "kick_thresh=" << opts.dsp.kick_thresh_scale << "\n"
        << "snare_thresh=" << opts.dsp.snare_thresh_scale << "\n"
        << "hat_thresh=" << opts.dsp.hat_thresh_scale << "\n"
        << "perc_cooldown=" << opts.dsp.perc_cooldown_ms << "\n"
        << "voicing_d_prime=" << opts.dsp.voicing_d_prime_exit << "\n"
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
        << "drone_ratio=" << opts.dsp.drone_ratio << "\n"
        << "kick_hz=" << opts.dsp.kick_freq_hz << "\n"
        << "kick_decay=" << opts.dsp.kick_decay_ms << "\n"
        << "snare_hz=" << opts.dsp.snare_freq_hz << "\n"
        << "snare_decay=" << opts.dsp.snare_decay_ms << "\n"
        << "hat_decay=" << opts.dsp.hat_decay_ms << "\n"
        << "bypass_mode=" << (opts.dsp.bypass_mode == vt::BypassMode::MuteWet ? "mute" : "dry") << "\n"
        << "midi_out=" << opts.midi_out_target.value_or("") << "\n"
        << "midi_in=" << opts.midi_in_target.value_or("") << "\n"
        << "midi_in_ch=" << (opts.midi_in_ch ? std::to_string(opts.midi_in_ch) : "all") << "\n"
        << "midi_ch=" << opts.midi_ch << "\n"
        << "midi_drum_ch=" << (opts.midi_drum_ch ? opts.midi_drum_ch : opts.midi_ch) << "\n"
        << "midi_tonal_ch=" << (opts.midi_tonal_ch ? opts.midi_tonal_ch : opts.midi_ch) << "\n"
        << "midi_retrigger_st=" << opts.midi_retrigger_st << "\n"
        << "midi_kick=" << opts.midi_kick << "\n"
        << "midi_snare=" << opts.midi_snare << "\n"
        << "midi_hat=" << opts.midi_hat << "\n"
        << "bypass_cc=" << opts.bypass_cc << "\n"
        << "bypass_cc_mode=" << (opts.bypass_cc_toggle ? "toggle" : "hold") << "\n"
        << "bypass_note=" << opts.bypass_note << "\n"
        << "lock_timbre=" << (opts.lock_timbre ? 1 : 0) << "\n"
        << "dry_cc=" << opts.dry_cc << "\n"
        << "perc_mute_cc=" << opts.perc_mute_cc << "\n"
        << "tonal_mute_cc=" << opts.tonal_mute_cc << "\n"
        << "sub_cc=" << opts.sub_cc << "\n"
        << "drone_hz_cc=" << opts.drone_hz_cc << "\n"
        << "kick_hz_cc=" << opts.kick_hz_cc << "\n"
        << "kick_decay_cc=" << opts.kick_decay_cc << "\n"
        << "snare_hz_cc=" << opts.snare_hz_cc << "\n"
        << "snare_decay_cc=" << opts.snare_decay_cc << "\n"
        << "hat_decay_cc=" << opts.hat_decay_cc << "\n"
        << "perc_thresh_cc=" << opts.perc_thresh_cc << "\n"
        << "kick_thresh_cc=" << opts.kick_thresh_cc << "\n"
        << "snare_thresh_cc=" << opts.snare_thresh_cc << "\n"
        << "hat_thresh_cc=" << opts.hat_thresh_cc << "\n"
        << "formant_shift_cc=" << opts.formant_shift_cc << "\n"
        << "resonator_q_cc=" << opts.resonator_q_cc << "\n"
        << "voice_cc=" << opts.voice_cc << "\n"
        << "require_headphones=" << (opts.require_headphones ? 1 : 0) << "\n"
        << "wait_for_device=" << (opts.wait_for_device ? 1 : 0) << "\n"
        << "fail_fast=" << (opts.fail_fast ? 1 : 0) << "\n"
        << "no_reconnect=" << (opts.no_reconnect ? 1 : 0) << "\n"
        << "meter=" << (opts.meter ? 1 : 0) << "\n"
        << "hotkeys=" << (opts.hotkeys ? 1 : 0) << "\n"
        << "ready_chime=" << (opts.ready_chime ? 1 : 0) << "\n";
    return true;
}

bool parse_args(int argc, char* argv[], CliOptions& opts, std::string& err) {
    // Pass 1: load --profile first.
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--profile") {
            opts.profile_name = argv[i + 1];
            if (!load_profile(opts.profile_name, opts, err)) return false;
            break;
        }
    }
    // Pass 2: apply --preset BEFORE explicit DSP flags so flag order never clobbers overrides.
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--preset") {
            const std::string val = argv[i + 1];
            if (!vt::apply_preset(val, opts.dsp)) {
                err = "Unknown preset '" + val + "'. Run --list-presets to inspect available presets.";
                return false;
            }
            opts.preset_name = val;
            if (val == "vocal-coach" || val == "coach") {
                opts.dry_mix = opts.dsp.dry_mix;
            }
            if ((val == "scat" || val == "vocal") && !opts.midi_retrigger_explicit) {
                opts.midi_retrigger_st = 1.0f;
            }
        }
    }

    // Pass 3: parse all remaining flags (explicit flags always win).
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_value = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= argc) { err = std::string("Missing value for ") + flag; return false; }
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
        else if (arg == "--version" || arg == "-V") opts.version = true;
        else if (arg == "--help" || arg == "-h") opts.help = true;
        else if (arg == "--calibrate") { if (!parse_ranged_double("--calibrate", 0.5, 15.0, opts.calibrate_sec)) return false; }
        else if (arg == "--profile" || arg == "--preset") { std::string skip; if (!need_value(arg.c_str(), skip)) return false; }
        else if (arg == "--save-profile") { if (!need_value("--save-profile", opts.save_profile_name)) return false; }
        else if (arg == "--save-only") opts.save_only = true;
        else if (arg == "--in") { if (!need_value("--in", opts.in_query)) return false; }
        else if (arg == "--out") { if (!need_value("--out", opts.out_query)) return false; }
        else if (arg == "--aux-out") { std::string v; if (!need_value("--aux-out", v)) return false; opts.aux_out_query = v; }
        else if (arg == "--no-primary-out" || arg == "--aux-only") opts.no_primary_out = true;
        else if (arg == "--midi-only") { opts.midi_only = true; opts.no_primary_out = true; }
        else if (arg == "--exact") opts.exact_device = true;
        else if (arg == "--in-ch" || arg == "--in-channel") {
            std::string v;
            if (!need_value("--in-ch", v)) return false;
            opts.in_ch_explicit = true;
            if (v == "all" || v == "0") {
                opts.in_ch = 0;
            } else {
                uint32_t u = 0;
                if (!parse_uint32_strict(v, u) || u < 1 || u > 128) {
                    err = "Invalid --in-ch value '" + v + "': expected 0, all, or integer in [1, 128]";
                    return false;
                }
                opts.in_ch = u;
            }
        }
        else if (arg == "--out-ch") { if (!parse_ranged_u32("--out-ch", 1, 127, opts.out_ch)) return false; }
        else if (arg == "--stem-start-ch") { if (!parse_ranged_u32("--stem-start-ch", 1, 128, opts.stem_start_ch)) return false; opts.stem_start_ch_explicit = true; }
        else if (arg == "--stem-layout") {
            std::string v;
            if (!need_value("--stem-layout", v)) return false;
            if (v == "stereo12") opts.stem_layout = vt::StemLayout::Stereo12;
            else if (v == "stereo8") opts.stem_layout = vt::StemLayout::Stereo8;
            else if (v == "stereo6_3to8") opts.stem_layout = vt::StemLayout::Stereo6_3to8;
            else if (v == "mono6") opts.stem_layout = vt::StemLayout::Mono6;
            else if (v == "compact4") opts.stem_layout = vt::StemLayout::Compact4;
            else { err = "Invalid --stem-layout '" + v + "': expected stereo12, stereo8, stereo6_3to8, mono6, or compact4"; return false; }
        }
        else if (arg == "--stems") opts.stems = true;
        else if (arg == "--watchdog-ms") { if (!parse_ranged_u32("--watchdog-ms", 250, 10000, opts.watchdog_ms)) return false; opts.watchdog_explicit = true; }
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
        else if (arg == "--safe-bt-mic") opts.safe_bt_mic = true;
        else if (arg == "--require-headphones" || arg == "--no-speakers") opts.require_headphones = true;
        else if (arg == "--wait-for-device") opts.wait_for_device = true;
        else if (arg == "--fail-fast") opts.fail_fast = true;
        else if (arg == "--no-reconnect") opts.no_reconnect = true;
        else if (arg == "--voice") {
            std::string v;
            if (!need_value("--voice", v)) return false;
            if (!vt::parse_voice_name(v, opts.dsp.voice)) {
                err = "Unknown --voice '" + v + "': expected saw, sub, keys, harmonic, or drone";
                return false;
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
        else if (arg == "--output-trim") {
            if (!parse_ranged_double("--output-trim", -24.0, 24.0, opts.output_trim_db)) return false;
            opts.dsp.output_trim = vt::db_to_lin(opts.output_trim_db);
        }
        else if (arg == "--perc-level") { if (!parse_ranged_double("--perc-level", 0.0, 2.0, opts.dsp.perc_level)) return false; }
        else if (arg == "--tonal-level") { if (!parse_ranged_double("--tonal-level", 0.0, 2.0, opts.dsp.tonal_level)) return false; }
        else if (arg == "--gate") { if (!parse_ranged_double("--gate", -90.0, -6.0, opts.dsp.noise_gate_db)) return false; }
        else if (arg == "--hpf") { if (!parse_ranged_double("--hpf", 5.0, 300.0, opts.dsp.wind_hpf_hz)) return false; }
        else if (arg == "--thresh" || arg == "--threshold") {
            if (!parse_ranged_double("--thresh", -80.0, -10.0, opts.dsp.tonal_enter_db)) return false;
            opts.dsp.tonal_exit_db = opts.dsp.tonal_enter_db - 4.0f;
        }
        else if (arg == "--perc-thresh") { if (!parse_ranged_double("--perc-thresh", 0.1, 4.0, opts.dsp.perc_thresh_scale)) return false; }
        else if (arg == "--kick-thresh") { if (!parse_ranged_double("--kick-thresh", 0.25, 4.0, opts.dsp.kick_thresh_scale)) return false; }
        else if (arg == "--snare-thresh") { if (!parse_ranged_double("--snare-thresh", 0.25, 4.0, opts.dsp.snare_thresh_scale)) return false; }
        else if (arg == "--hat-thresh") { if (!parse_ranged_double("--hat-thresh", 0.25, 4.0, opts.dsp.hat_thresh_scale)) return false; }
        else if (arg == "--perc-cooldown") { if (!parse_ranged_double("--perc-cooldown", 15.0, 200.0, opts.dsp.perc_cooldown_ms)) return false; }
        else if (arg == "--voicing-d-prime") { if (!parse_ranged_double("--voicing-d-prime", 0.20, 0.65, opts.dsp.voicing_d_prime_exit)) return false; }
        else if (arg == "--tonal-only" || arg == "--no-perc" || arg == "--no-percussion") opts.dsp.tonal_only = true;
        else if (arg == "--perc-only" || arg == "--no-tonal") opts.dsp.perc_only = true;
        else if (arg == "--no-duck") opts.dsp.allow_overlap = true;
        else if (arg == "--breath-bypass") opts.dsp.breath_bypass = true;
        else if (arg == "--start-bypassed") opts.dsp.bypass = true;
        else if (arg == "--lock-timbre") opts.lock_timbre = true;
        else if (arg == "--bypass-mode") {
            std::string v;
            if (!need_value("--bypass-mode", v)) return false;
            if (v == "dry") opts.dsp.bypass_mode = vt::BypassMode::Dry;
            else if (v == "mute") opts.dsp.bypass_mode = vt::BypassMode::MuteWet;
            else { err = "Invalid --bypass-mode '" + v + "': expected dry or mute"; return false; }
        }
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
        else if (arg == "--midi-in-ch") {
            std::string v;
            if (!need_value("--midi-in-ch", v)) return false;
            if (v == "all" || v == "0") {
                opts.midi_in_ch = 0;
            } else {
                uint32_t u = 0;
                if (!parse_uint32_strict(v, u) || u < 1 || u > 16) {
                    err = "Invalid --midi-in-ch '" + v + "': expected all or 1..16";
                    return false;
                }
                opts.midi_in_ch = u;
            }
        }
        else if (arg == "--midi-ch") { if (!parse_ranged_u32("--midi-ch", 1, 16, opts.midi_ch)) return false; }
        else if (arg == "--midi-drum-ch") { if (!parse_ranged_u32("--midi-drum-ch", 1, 16, opts.midi_drum_ch)) return false; }
        else if (arg == "--midi-tonal-ch") { if (!parse_ranged_u32("--midi-tonal-ch", 1, 16, opts.midi_tonal_ch)) return false; }
        else if (arg == "--midi-retrigger-st") {
            if (!parse_ranged_double("--midi-retrigger-st", 0.5, 12.0, opts.midi_retrigger_st)) return false;
            opts.midi_retrigger_explicit = true;
        }
        else if (arg == "--midi-kick") { if (!parse_ranged_u32("--midi-kick", 0, 127, opts.midi_kick)) return false; }
        else if (arg == "--midi-snare") { if (!parse_ranged_u32("--midi-snare", 0, 127, opts.midi_snare)) return false; }
        else if (arg == "--midi-hat") { if (!parse_ranged_u32("--midi-hat", 0, 127, opts.midi_hat)) return false; }
        else if (arg == "--bypass-cc") { if (!parse_ranged_u32("--bypass-cc", 0, 127, opts.bypass_cc)) return false; }
        else if (arg == "--bypass-note") { if (!parse_ranged_u32("--bypass-note", 0, 127, opts.bypass_note)) return false; }
        else if (arg == "--bypass-cc-mode") {
            std::string v;
            if (!need_value("--bypass-cc-mode", v)) return false;
            if (v == "toggle") opts.bypass_cc_toggle = true;
            else if (v == "hold") opts.bypass_cc_toggle = false;
            else { err = "Invalid --bypass-cc-mode '" + v + "': expected toggle or hold"; return false; }
        }
        else if (arg == "--dry-cc") { if (!parse_ranged_u32("--dry-cc", 0, 127, opts.dry_cc)) return false; }
        else if (arg == "--perc-mute-cc") { if (!parse_ranged_u32("--perc-mute-cc", 0, 127, opts.perc_mute_cc)) return false; }
        else if (arg == "--tonal-mute-cc") { if (!parse_ranged_u32("--tonal-mute-cc", 0, 127, opts.tonal_mute_cc)) return false; }
        else if (arg == "--sub-cc") { if (!parse_ranged_u32("--sub-cc", 0, 127, opts.sub_cc)) return false; }
        else if (arg == "--drone-hz-cc") { if (!parse_ranged_u32("--drone-hz-cc", 0, 127, opts.drone_hz_cc)) return false; }
        else if (arg == "--kick-hz-cc") { if (!parse_ranged_u32("--kick-hz-cc", 0, 127, opts.kick_hz_cc)) return false; }
        else if (arg == "--kick-decay-cc") { if (!parse_ranged_u32("--kick-decay-cc", 0, 127, opts.kick_decay_cc)) return false; }
        else if (arg == "--snare-hz-cc") { if (!parse_ranged_u32("--snare-hz-cc", 0, 127, opts.snare_hz_cc)) return false; }
        else if (arg == "--snare-decay-cc") { if (!parse_ranged_u32("--snare-decay-cc", 0, 127, opts.snare_decay_cc)) return false; }
        else if (arg == "--hat-decay-cc") { if (!parse_ranged_u32("--hat-decay-cc", 0, 127, opts.hat_decay_cc)) return false; }
        else if (arg == "--perc-thresh-cc") { if (!parse_ranged_u32("--perc-thresh-cc", 0, 127, opts.perc_thresh_cc)) return false; }
        else if (arg == "--kick-thresh-cc") { if (!parse_ranged_u32("--kick-thresh-cc", 0, 127, opts.kick_thresh_cc)) return false; }
        else if (arg == "--snare-thresh-cc") { if (!parse_ranged_u32("--snare-thresh-cc", 0, 127, opts.snare_thresh_cc)) return false; }
        else if (arg == "--hat-thresh-cc") { if (!parse_ranged_u32("--hat-thresh-cc", 0, 127, opts.hat_thresh_cc)) return false; }
        else if (arg == "--formant-shift-cc") { if (!parse_ranged_u32("--formant-shift-cc", 0, 127, opts.formant_shift_cc)) return false; }
        else if (arg == "--resonator-q-cc") { if (!parse_ranged_u32("--resonator-q-cc", 0, 127, opts.resonator_q_cc)) return false; }
        else if (arg == "--voice-cc") { if (!parse_ranged_u32("--voice-cc", 0, 127, opts.voice_cc)) return false; }
        else if (arg == "--meter") opts.meter = true;
        else if (arg == "--hotkeys") opts.hotkeys = true;
        else if (arg == "--ready-chime") opts.ready_chime = true;
        else if (arg == "--offline-in") { if (!need_value("--offline-in", opts.offline_in)) return false; }
        else if (arg == "--offline-out") { if (!need_value("--offline-out", opts.offline_out)) return false; }
        else if (arg == "--offline-stems") { if (!need_value("--offline-stems", opts.offline_stems)) return false; }
        else if (arg == "--dump-features") { if (!need_value("--dump-features", opts.dump_features)) return false; }
        else if (arg == "--dump-events") opts.dump_events = true;
        else if (arg == "--hop-ms") { if (!parse_ranged_double("--hop-ms", 0.5, 500.0, opts.hop_ms)) return false; }
        else if (arg == "--record") { if (!need_value("--record", opts.record_wav)) return false; }
        else { err = "Unknown argument: " + arg; return false; }
    }
    if (opts.dsp.min_f0_hz >= opts.dsp.max_f0_hz) {
        err = "Invalid pitch range: --min-f0 must be strictly less than --max-f0";
        return false;
    }
    if (opts.dsp.tonal_only && opts.dsp.perc_only) {
        err = "Conflicting flags: --tonal-only and --perc-only cannot both be enabled";
        return false;
    }
    if (opts.midi_only && !opts.midi_out_target.has_value()) {
        err = "--midi-only requires --midi-out <virtual|substr>";
        return false;
    }
    if (opts.no_primary_out && !opts.aux_out_query.has_value() && !opts.midi_only) {
        err = "Cannot use --no-primary-out without --aux-out (or pass --midi-only with --midi-out)";
        return false;
    }
    if (opts.save_only && opts.save_profile_name.empty()) {
        err = "--save-only requires --save-profile <name>";
        return false;
    }
    if (!opts.watchdog_explicit && (opts.wait_for_device || opts.fail_fast)) {
        opts.watchdog_ms = 2000;
    }
    if (opts.stem_layout == vt::StemLayout::Stereo6_3to8 && !opts.stem_start_ch_explicit) {
        opts.stem_start_ch = 3;
    }
    return true;
}

std::string format_note_cents(float f0_hz) {
    if (f0_hz < 20.0f) return "--";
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
    if (opts.offline_in.empty() || (opts.offline_out.empty() && opts.offline_stems.empty() && opts.dump_features.empty())) {
        std::cerr << "Error: --offline-in requires --offline-out, --offline-stems, or --dump-features.\n";
        return 1;
    }

    vt::WavData in_wav;
    std::string err;
    if (!vt::read_wav_channel(opts.offline_in, opts.in_ch, in_wav, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }
    if (opts.in_ch == 0 && in_wav.channels > 2) {
        std::cerr << "Warning: Mono-summing " << in_wav.channels
                  << " input channels because --in-ch was omitted. Pass --in-ch <1.."
                  << in_wav.channels << "> to isolate your vocal mic.\n";
    }

    vt::EngineConfig cfg = opts.dsp;
    cfg.sample_rate = static_cast<float>(in_wav.sample_rate);
    cfg.dry_mix = opts.dry_mix;

    vt::TransducerEngine engine;
    engine.configure(cfg);

    const size_t n = in_wav.mono_samples.size();
    std::vector<vt::StereoSample> mix_frames(n);
    std::vector<vt::StereoSample> kick_frames, snare_frames, hat_frames, tonal_frames, dry_frames;
    if (!opts.offline_stems.empty()) {
        kick_frames.resize(n);
        snare_frames.resize(n);
        hat_frames.resize(n);
        tonal_frames.resize(n);
        dry_frames.resize(n);
    }

    std::ofstream csv;
    if (!opts.dump_features.empty()) {
        csv.open(opts.dump_features);
        if (!csv.is_open()) {
            std::cerr << "Error: Unable to open feature CSV for writing: " << opts.dump_features << "\n";
            return 1;
        }
        csv << "sample,time_s,is_event,drum,perc_vel,suppress_tonal,voiced,new_onset,f0_hz,d_prime_min,gate_gain,env,accent,noisiness,f1_hz,f2_hz\n";
    }

    const size_t hop = std::max<size_t>(1, static_cast<size_t>(std::lround(in_wav.sample_rate * (opts.hop_ms * 0.001f))));
    uint64_t kicks = 0, snares = 0, hats = 0;
    for (size_t i = 0; i < n; ++i) {
        vt::StemOutputs st{};
        mix_frames[i] = engine.process_sample_stems(in_wav.mono_samples[i], st);
        if (!opts.offline_stems.empty()) {
            kick_frames[i] = st.kick;
            snare_frames[i] = st.snare;
            hat_frames[i] = st.hat;
            tonal_frames[i] = st.tonal;
            dry_frames[i] = st.dry;
        }
        const auto& pf = engine.last_percussion();
        if (pf.triggered) {
            if (pf.drum == vt::DrumClass::Kick) ++kicks;
            else if (pf.drum == vt::DrumClass::Snare) ++snares;
            else if (pf.drum == vt::DrumClass::HiHat) ++hats;
        }
        const auto& tf = engine.last_tonal();
        const bool is_event = (pf.triggered || tf.new_onset);
        if (csv.is_open() && ((i % hop == 0) || (opts.dump_events && is_event))) {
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

    if (!opts.offline_out.empty() &&
        !vt::write_wav_stereo_f32(opts.offline_out, in_wav.sample_rate, mix_frames.data(), n, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }
    if (!opts.offline_stems.empty()) {
        const struct { const char* sfx; const std::vector<vt::StereoSample>& buf; } s[6] = {
            {"_mix.wav", mix_frames}, {"_kick.wav", kick_frames}, {"_snare.wav", snare_frames},
            {"_hat.wav", hat_frames}, {"_tonal.wav", tonal_frames}, {"_dry.wav", dry_frames}};
        for (const auto& it : s) {
            if (!vt::write_wav_stereo_f32(opts.offline_stems + it.sfx, in_wav.sample_rate, it.buf.data(), n, err)) {
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        }
    }

    const auto& sm = engine.safety_metrics();
    std::cout << std::fixed << std::setprecision(4)
              << "Offline complete: " << n << " frames @ " << in_wav.sample_rate << " Hz"
              << (opts.offline_out.empty() ? "" : (" -> " + opts.offline_out))
              << " | peak=" << sm.peak_abs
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
        if (d.is_default_output && d.is_built_in_speakers) def_out_speakers = true;
        if ((d.is_default_input || d.is_default_output) && d.is_bluetooth) {
            any_bt = true;
            std::cout << "  [WARN] Default Bluetooth device: [" << d.id << "] " << d.name
                      << " (HFP call mode / wireless latency >> 15 ms; use --safe-bt-mic)\n";
        }
        if (d.is_default_input && looks_like_webcam_or_virtual(d.name)) {
            std::cout << "  [WARN] Default input looks like a webcam/virtual device: [" << d.id << "] " << d.name << "\n";
        }
    }
    if (!has_blackhole) {
        std::cout << "  [INFO] BlackHole 16ch not found. Install via: brew install blackhole-16ch\n";
    }
    if (def_out_speakers) {
        std::cout << "  [WARN] Default output is built-in speakers — plug in wired headphones to avoid feedback.\n";
    } else {
        std::cout << "  [OK]   Default output is not built-in speakers.\n";
    }
    if (!any_bt) {
        std::cout << "  [OK]   Default devices are non-Bluetooth.\n";
    }
    std::cout << "  [INFO] Microphone access: System Settings -> Privacy & Security -> Microphone.\n";
}

std::optional<vt::AudioDeviceInfo> resolve_checked_or_report(const std::vector<vt::AudioDeviceInfo>& devices,
                                                             const std::string& query,
                                                             bool req_in,
                                                             bool req_out,
                                                             bool exact,
                                                             const char* label,
                                                             bool silent = false) {
    const auto res = vt::resolve_device_checked(devices, query, req_in, req_out, exact);
    if (res.device.has_value()) return res.device;
    if (!silent) {
        if (res.ambiguous) {
            std::cerr << "Error: Ambiguous " << label << " match '" << query << "' ("
                      << res.matches.size() << " candidates): ";
            for (size_t i = 0; i < res.matches.size(); ++i) {
                if (i > 0) std::cerr << ", ";
                std::cerr << "[" << res.matches[i].id << "] " << res.matches[i].name;
            }
            std::cerr << "\n";
        } else {
            std::cerr << "Error: Unable to resolve " << label
                      << (query.empty() ? "" : (" matching '" + query + "'"))
                      << ". Run --list-devices to inspect available devices.\n";
        }
    }
    return std::nullopt;
}

int run_calibrate(const CliOptions& opts, const vt::AudioDeviceInfo& in_dev, const vt::AudioDeviceInfo& out_dev) {
    vt::AuhalConfig cfg;
    cfg.input_device = in_dev;
    const bool no_out = (out_dev.output_channels == 0);
    if (!no_out) {
        cfg.output_device = out_dev;
    }
    cfg.no_primary_out = no_out;
    cfg.midi_only = no_out;
    cfg.buffer_frames = opts.buffer_frames;
    cfg.sample_rate = opts.sample_rate;
    cfg.follow_clock = true;
    cfg.in_channel_1based = opts.in_ch;
    cfg.dsp_config = opts.dsp;
    cfg.dsp_config.bypass = true;
    cfg.dsp_config.bypass_mode = vt::BypassMode::MuteWet;

    vt::AuhalEngine engine;
    std::string err;
    if (!engine.start(cfg, err)) {
        std::cerr << "Error starting calibration capture: " << err << "\n";
        return 1;
    }

    std::cout << "Calibrating ambient noise on [" << in_dev.id << "] " << in_dev.name
              << " (input-gain=" << std::fixed << std::setprecision(1) << opts.input_gain_db << " dB)"
              << " for " << opts.calibrate_sec
              << " s — please stay silent...\n" << std::flush;

    double rms_sum = 0.0;
    float peak_max = 0.0f;
    size_t samples = 0;
    const auto end_time = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<int>(opts.calibrate_sec * 1000.0f));
    while (std::chrono::steady_clock::now() < end_time && g_stop_requested == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto st = engine.snapshot_stats();
        rms_sum += st.in_clean_rms;
        peak_max = std::max(peak_max, st.in_clean_peak_abs);
        ++samples;
    }
    engine.stop();

    const float avg_rms = (samples > 0) ? static_cast<float>(rms_sum / samples) : 0.0f;
    const float post_avg_db = vt::lin_to_db(avg_rms);
    const float post_peak_db = vt::lin_to_db(peak_max);
    const float pre_avg_db = post_avg_db - opts.input_gain_db;
    const float impulse_ratio = (avg_rms > 1e-6f) ? (peak_max / avg_rms) : 1.0f;
    const float ratio_term = (impulse_ratio > 4.0f) ? (1.0f + 0.08f * (impulse_ratio - 4.0f)) : 1.0f;
    const float floor_term = (post_peak_db > -36.0f) ? (1.0f + 0.04f * (post_peak_db + 36.0f)) : 1.0f;
    const float rec_perc_thresh = std::clamp(std::round(std::max(ratio_term, floor_term) * 20.0f) / 20.0f, 0.5f, 3.0f);
    const float rec_gate = std::clamp(std::ceil(post_peak_db + 4.0f), -80.0f, -18.0f);
    const float rec_thresh = std::clamp(std::ceil(post_avg_db + 10.0f), -70.0f, -20.0f);
    const float rec_hpf = (post_avg_db > -55.0f) ? 80.0f : 40.0f;

    std::cout << std::fixed << std::setprecision(1)
              << "Ambient noise (pre-gain) : avg=" << pre_avg_db << " dBFS\n"
              << "Ambient noise (post-gain): avg=" << post_avg_db << " dBFS, peak=" << post_peak_db << " dBFS\n"
              << "Ambient impulse ratio    : " << std::setprecision(2) << impulse_ratio
              << "x -> recommended perc-thresh=" << rec_perc_thresh << "\n"
              << std::setprecision(1)
              << "Recommended flags (with --input-gain " << opts.input_gain_db << "):\n"
              << "  --input-gain " << opts.input_gain_db
              << " --gate " << rec_gate << " --hpf " << rec_hpf << " --thresh " << rec_thresh
              << " --perc-thresh " << std::setprecision(2) << rec_perc_thresh << "\n"
              << "Tip (Step 2 - Whisper / Quiet Beatbox): re-run with --preset whisper and --meter,\n"
              << "  perform softly for 2-3 s, and raise --input-gain until PK peaks near -12 to -6 dBFS\n"
              << "  (re-add " << std::showpos << opts.input_gain_db << std::noshowpos
              << " dB delta to --gate/--thresh if you change --input-gain).\n";
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    CliOptions opts;
    std::string parse_err;
    if (!parse_args(argc, argv, opts, parse_err)) {
        std::cerr << "Error: " << parse_err << "\n";
        return 1;
    }

    if (opts.help) { print_usage(std::cout, argv[0]); return 0; }
    if (opts.version) { std::cout << "voice-transducer " << VT_VERSION_STRING << "\n"; return 0; }
    if (opts.list_presets) {
        for (const auto& info : vt::list_preset_infos()) {
            std::cout << std::left << std::setw(14) << info.name << " - " << info.description << "\n";
        }
        return 0;
    }
    if (opts.list_midi) {
        std::cout << "MIDI Sources:\n";
        for (const auto& s : vt::MidiIo::list_sources()) std::cout << "  " << s << "\n";
        std::cout << "MIDI Destinations:\n";
        for (const auto& d : vt::MidiIo::list_destinations()) std::cout << "  " << d << "\n";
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
        if (opts.save_only) {
            return 0;
        }
    }
    if (!opts.offline_in.empty() || !opts.offline_out.empty() || !opts.offline_stems.empty()) {
        return run_offline(opts);
    }

    install_signal_handlers();

    std::vector<vt::AudioDeviceInfo> devices = vt::enumerate_devices();
    if (opts.list_devices) {
        if (opts.json_output) vt::print_device_list_json(devices, std::cout);
        else vt::print_device_list(devices, std::cout);
        return 0;
    }
    if (opts.check_setup) {
        run_check_setup(devices);
        return 0;
    }

    std::optional<vt::AudioDeviceInfo> in_dev;
    std::optional<vt::AudioDeviceInfo> out_dev;
    std::optional<vt::AudioDeviceInfo> aux_dev;

    bool waited_msg = false;
    while (g_stop_requested == 0) {
        devices = vt::enumerate_devices();
        in_dev = resolve_checked_or_report(devices, opts.in_query, true, false, opts.exact_device, "input device", opts.wait_for_device);
        if (!opts.no_primary_out) {
            out_dev = resolve_checked_or_report(devices, opts.out_query, false, true, opts.exact_device, "primary output device", opts.wait_for_device);
        }
        if (opts.aux_out_query.has_value()) {
            aux_dev = resolve_checked_or_report(devices, *opts.aux_out_query, false, true, opts.exact_device, "auxiliary output device", opts.wait_for_device);
        }
        const bool ok_in = in_dev.has_value();
        const bool ok_out = opts.no_primary_out || out_dev.has_value();
        const bool ok_aux = !opts.aux_out_query.has_value() || aux_dev.has_value();
        if (ok_in && ok_out && ok_aux) break;
        if (!opts.wait_for_device) return 1;
        if (!waited_msg) {
            std::cerr << "[" << timestamp_now() << "] Waiting for audio devices to appear (Ctrl+C to cancel)...\n";
            waited_msg = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (g_stop_requested != 0) return 0;

    // Bluetooth HFP auto-safety: optionally switch mic to built-in MacBook microphone.
    if (opts.safe_bt_mic && in_dev->is_bluetooth) {
        for (const auto& d : devices) {
            if (d.is_built_in_mic && d.input_channels > 0) {
                std::cerr << "Info: Switched input from Bluetooth HFP mic '" << in_dev->name
                          << "' to built-in mic '" << d.name << "' (--safe-bt-mic).\n";
                in_dev = d;
                break;
            }
        }
    }

    // Remember exact CoreAudio names (never ephemeral numeric IDs) AFTER --safe-bt-mic swap for safe reconnect.
    const std::string resolved_in_name = in_dev->name;
    const std::string resolved_out_name = out_dev.has_value() ? out_dev->name : "";
    const std::string resolved_aux_name = aux_dev.has_value() ? aux_dev->name : "";
    if (!opts.in_ch_explicit && in_dev->input_channels >= 2) {
        opts.in_ch = 1;  // Smart default: isolate vocal mic on Channel 1 instead of summing all channels.
        std::cerr << "Info: Defaulting capture to Channel 1 on '" << in_dev->name
                  << "' (" << in_dev->input_channels << "ch). Pass --in-ch 0 (or all) to downmix.\n";
    } else if (opts.in_ch == 0 && in_dev->input_channels > 2) {
        std::cerr << "Warning: Mono-summing " << in_dev->input_channels
                  << " input channels on '" << in_dev->name
                  << "' (--in-ch all). Pass --in-ch <1.."
                  << in_dev->input_channels << "> to isolate your vocal mic.\n";
    }
    if (opts.in_query.empty() && looks_like_webcam_or_virtual(in_dev->name)) {
        std::cerr << "Warning: Default input looks like a webcam/virtual device ('" << in_dev->name
                  << "'); pass --in <mic> if unintended.\n";
    }
    if (!opts.no_primary_out && opts.require_headphones && out_dev->is_built_in_speakers) {
        std::cerr << "Error: Refusing built-in speakers '" << out_dev->name
                  << "' (--require-headphones active). Plug in headphones or pass --out.\n";
        return 1;
    }

    if (opts.calibrate_sec > 0.0f) {
        const auto dummy_out = out_dev.has_value() ? *out_dev : (aux_dev.has_value() ? *aux_dev : *in_dev);
        return run_calibrate(opts, *in_dev, dummy_out);
    }

    const uint32_t stem_ch_count = (opts.stem_layout == vt::StemLayout::Compact4)
                                       ? 4u
                                       : ((opts.stem_layout == vt::StemLayout::Mono6 ||
                                           opts.stem_layout == vt::StemLayout::Stereo6_3to8)
                                              ? 6u
                                              : ((opts.stem_layout == vt::StemLayout::Stereo8) ? 8u : 12u));
    if (opts.stems && !aux_dev.has_value()) {
        std::cerr << "Warning: --stems only routes to --aux-out (e.g. --aux-out \"BlackHole 16ch\"); ignored without --aux-out.\n";
    } else if (opts.stems && aux_dev.has_value() && aux_dev->output_channels < opts.stem_start_ch + stem_ch_count - 1) {
        std::cerr << "Warning: Auxiliary device '" << aux_dev->name << "' has only "
                  << aux_dev->output_channels << " output channels; stem routing uses "
                  << stem_ch_count << " starting at ch " << opts.stem_start_ch << ".\n";
    }
    if (!opts.no_primary_out && out_dev->is_built_in_speakers) {
        std::cerr << "Warning: Output is built-in speakers ('" << out_dev->name
                  << "'); use wired headphones to prevent acoustic feedback.\n";
    }
    if (in_dev->is_bluetooth || (!opts.no_primary_out && out_dev->is_bluetooth)) {
        std::cerr << "Warning: Bluetooth device detected (wireless latency typically 100-250 ms, >> 15 ms target).\n";
    }

    vt::AuhalConfig cfg;
    cfg.input_device = *in_dev;
    if (out_dev.has_value()) cfg.output_device = *out_dev;
    cfg.aux_output_device = aux_dev;
    cfg.no_primary_out = opts.no_primary_out;
    cfg.midi_only = opts.midi_only;
    cfg.buffer_frames = opts.buffer_frames;
    cfg.sample_rate = opts.sample_rate;
    cfg.follow_clock = opts.follow_clock;
    cfg.in_channel_1based = opts.in_ch;
    cfg.out_channel_1based = opts.out_ch;
    cfg.stems_mode = opts.stems;
    cfg.stem_layout = opts.stem_layout;
    cfg.stem_start_ch_1based = opts.stem_start_ch;
    cfg.dry_mix = opts.dry_mix;
    cfg.dsp_config = opts.dsp;
    cfg.ready_chime = opts.ready_chime;
    cfg.enable_midi_events = opts.midi_out_target.has_value();
    cfg.midi_out.drum_channel = static_cast<uint8_t>((opts.midi_drum_ch ? opts.midi_drum_ch : opts.midi_ch) - 1);
    cfg.midi_out.tonal_channel = static_cast<uint8_t>((opts.midi_tonal_ch ? opts.midi_tonal_ch : opts.midi_ch) - 1);
    cfg.midi_out.kick_note = static_cast<uint8_t>(opts.midi_kick);
    cfg.midi_out.snare_note = static_cast<uint8_t>(opts.midi_snare);
    cfg.midi_out.hat_note = static_cast<uint8_t>(opts.midi_hat);
    cfg.midi_out.retrigger_semitones = opts.midi_retrigger_st;
    cfg.enable_record_ring = !opts.record_wav.empty();

    vt::AuhalEngine engine;
    vt::MidiIo midi;
    if (opts.midi_out_target.has_value()) {
        std::string midi_err;
        if (!midi.start_output(*opts.midi_out_target, midi_err)) {
            std::cerr << "Error: " << midi_err << "\n";
            return 1;
        }
    }

    const auto& preset_list = vt::list_preset_infos();
    std::atomic<int> live_preset_idx{0};
    for (size_t i = 0; i < preset_list.size(); ++i) {
        if (opts.preset_name == preset_list[i].name) live_preset_idx.store(static_cast<int>(i));
    }

    std::atomic<bool> live_bypass{opts.dsp.bypass};
    std::atomic<bool> live_lock_timbre{opts.lock_timbre};
    std::atomic<bool> prev_bypass_pedal_high{false};
    std::atomic<bool> live_perc_mute{opts.dsp.perc_mute};
    std::atomic<bool> live_tonal_mute{opts.dsp.tonal_mute};
    std::atomic<bool> live_breath_bypass{opts.dsp.breath_bypass};
    std::atomic<int> live_voice{static_cast<int>(opts.dsp.voice)};
    std::atomic<float> live_dry{opts.dry_mix};
    std::atomic<float> live_gain_db{opts.input_gain_db};
    std::atomic<float> live_perc_level{opts.dsp.perc_level};
    std::atomic<float> live_tonal_level{opts.dsp.tonal_level};
    std::atomic<float> live_sub_level{opts.dsp.sub_level};
    std::atomic<float> live_formant_st{12.0f * std::log2(std::max(0.5f, opts.dsp.formant_shift))};
    std::atomic<float> live_q_scale{opts.dsp.resonator_q_scale};
    std::atomic<float> live_drone_hz{opts.dsp.drone_hz};
    std::atomic<float> live_drone_level{opts.dsp.drone_level};
    std::atomic<float> live_perc_thresh{opts.dsp.perc_thresh_scale};
    std::atomic<float> live_kick_thresh{opts.dsp.kick_thresh_scale};
    std::atomic<float> live_snare_thresh{opts.dsp.snare_thresh_scale};
    std::atomic<float> live_hat_thresh{opts.dsp.hat_thresh_scale};
    std::atomic<float> live_perc_cooldown_ms{opts.dsp.perc_cooldown_ms};
    std::atomic<float> live_min_f0{opts.dsp.min_f0_hz};
    std::atomic<float> live_max_f0{opts.dsp.max_f0_hz};
    std::atomic<bool> live_tonal_only{opts.dsp.tonal_only};
    std::atomic<bool> live_perc_only{opts.dsp.perc_only};
    std::atomic<bool> live_allow_overlap{opts.dsp.allow_overlap};
    std::atomic<float> live_tonal_enter_db{opts.dsp.tonal_enter_db};
    std::atomic<float> live_tonal_exit_db{opts.dsp.tonal_exit_db};
    std::atomic<float> live_voicing_d_prime{opts.dsp.voicing_d_prime_exit};
    std::atomic<float> live_kick_hz{opts.dsp.kick_freq_hz};
    std::atomic<float> live_kick_decay{opts.dsp.kick_decay_ms};
    std::atomic<float> live_snare_hz{opts.dsp.snare_freq_hz};
    std::atomic<float> live_snare_decay{opts.dsp.snare_decay_ms};
    std::atomic<float> live_hat_decay{opts.dsp.hat_decay_ms};

    auto apply_preset_index = [&](int idx) {
        if (preset_list.empty()) return;
        const int n = static_cast<int>(preset_list.size());
        idx = ((idx % n) + n) % n;
        live_preset_idx.store(idx, std::memory_order_relaxed);
        vt::EngineConfig pc = opts.dsp;
        vt::apply_preset(preset_list[static_cast<size_t>(idx)].name, pc);
        if (live_lock_timbre.load(std::memory_order_relaxed)) {
            // Preserve user's active voice, formant/Q/breath/sub, drone, dry mix, and bus levels.
            pc.voice = static_cast<vt::SynthVoice>(live_voice.load(std::memory_order_relaxed));
            pc.formant_shift = std::pow(2.0f, live_formant_st.load(std::memory_order_relaxed) / 12.0f);
            pc.resonator_q_scale = live_q_scale.load(std::memory_order_relaxed);
            pc.sub_level = live_sub_level.load(std::memory_order_relaxed);
            pc.dry_mix = live_dry.load(std::memory_order_relaxed);
            pc.perc_level = live_perc_level.load(std::memory_order_relaxed);
            pc.tonal_level = live_tonal_level.load(std::memory_order_relaxed);
            pc.drone_hz = live_drone_hz.load(std::memory_order_relaxed);
            pc.drone_level = live_drone_level.load(std::memory_order_relaxed);
        }
        engine.apply_preset_config_rt(pc);
        live_dry.store(pc.dry_mix, std::memory_order_relaxed);
        live_voice.store(static_cast<int>(pc.voice), std::memory_order_relaxed);
        live_breath_bypass.store(pc.breath_bypass, std::memory_order_relaxed);
        live_sub_level.store(pc.sub_level, std::memory_order_relaxed);
        live_drone_hz.store(pc.drone_hz, std::memory_order_relaxed);
        live_drone_level.store(pc.drone_level, std::memory_order_relaxed);
        live_perc_thresh.store(pc.perc_thresh_scale, std::memory_order_relaxed);
        live_kick_thresh.store(pc.kick_thresh_scale, std::memory_order_relaxed);
        live_snare_thresh.store(pc.snare_thresh_scale, std::memory_order_relaxed);
        live_hat_thresh.store(pc.hat_thresh_scale, std::memory_order_relaxed);
        live_perc_cooldown_ms.store(pc.perc_cooldown_ms, std::memory_order_relaxed);
        live_min_f0.store(pc.min_f0_hz, std::memory_order_relaxed);
        live_max_f0.store(pc.max_f0_hz, std::memory_order_relaxed);
        live_tonal_only.store(pc.tonal_only, std::memory_order_relaxed);
        live_perc_only.store(pc.perc_only, std::memory_order_relaxed);
        live_allow_overlap.store(pc.allow_overlap, std::memory_order_relaxed);
        live_tonal_enter_db.store(pc.tonal_enter_db, std::memory_order_relaxed);
        live_tonal_exit_db.store(pc.tonal_exit_db, std::memory_order_relaxed);
        live_voicing_d_prime.store(pc.voicing_d_prime_exit, std::memory_order_relaxed);
        live_kick_hz.store(pc.kick_freq_hz, std::memory_order_relaxed);
        live_kick_decay.store(pc.kick_decay_ms, std::memory_order_relaxed);
        live_snare_hz.store(pc.snare_freq_hz, std::memory_order_relaxed);
        live_snare_decay.store(pc.snare_decay_ms, std::memory_order_relaxed);
        live_hat_decay.store(pc.hat_decay_ms, std::memory_order_relaxed);
        live_formant_st.store(12.0f * std::log2(std::max(0.5f, pc.formant_shift)), std::memory_order_relaxed);
        live_q_scale.store(pc.resonator_q_scale, std::memory_order_relaxed);
        if (opts.meter) {
            std::cout << "\r\033[KPreset: " << preset_list[static_cast<size_t>(idx)].name
                      << (live_lock_timbre.load(std::memory_order_relaxed) ? " [TIMBRE LOCK]" : "")
                      << "\n" << std::flush;
        } else {
            std::cout << "Preset: " << preset_list[static_cast<size_t>(idx)].name
                      << (live_lock_timbre.load(std::memory_order_relaxed) ? " [TIMBRE LOCK]" : "")
                      << " — " << preset_list[static_cast<size_t>(idx)].description << "\n" << std::flush;
        }
    };

    if (opts.midi_in_target.has_value()) {
        std::string midi_err;
        auto on_cc = [&](uint8_t ch, uint8_t cc, uint8_t val) {
            if (opts.midi_in_ch != 0 && static_cast<uint32_t>(ch + 1) != opts.midi_in_ch) {
                return;
            }
            const float norm = static_cast<float>(val) / 127.0f;
            if (cc == opts.bypass_cc) {
                const bool high = (val >= 64);
                if (opts.bypass_cc_toggle) {
                    const bool was_high = prev_bypass_pedal_high.exchange(high, std::memory_order_relaxed);
                    if (high && !was_high) {
                        const bool next = !live_bypass.load(std::memory_order_relaxed);
                        live_bypass.store(next, std::memory_order_relaxed);
                        engine.set_bypass(next);
                    }
                } else {
                    live_bypass.store(high, std::memory_order_relaxed);
                    engine.set_bypass(high);
                }
            } else if (cc == opts.dry_cc) {
                live_dry.store(norm, std::memory_order_relaxed);
                engine.set_dry_mix(norm);
            } else if (cc == opts.perc_mute_cc) {
                const bool m = (val >= 64);
                live_perc_mute.store(m, std::memory_order_relaxed);
                engine.set_perc_mute(m);
            } else if (cc == opts.tonal_mute_cc) {
                const bool m = (val >= 64);
                live_tonal_mute.store(m, std::memory_order_relaxed);
                engine.set_tonal_mute(m);
            } else if (cc == opts.sub_cc) {
                const float s = 2.0f * norm;
                live_sub_level.store(s, std::memory_order_relaxed);
                engine.set_sub_level(s);
            } else if (cc == opts.drone_hz_cc) {
                const float hz = 55.0f * std::pow(8.0f, norm);
                live_drone_hz.store(hz, std::memory_order_relaxed);
                engine.set_drone(hz, live_drone_level.load(std::memory_order_relaxed));
            } else if (cc == opts.kick_hz_cc) {
                const float hz = 25.0f + 95.0f * norm;
                live_kick_hz.store(hz, std::memory_order_relaxed);
                engine.set_drum_tuning(hz, live_kick_decay.load(), live_snare_hz.load(), live_snare_decay.load(), live_hat_decay.load());
            } else if (cc == opts.kick_decay_cc) {
                const float ms = 30.0f + 570.0f * norm;
                live_kick_decay.store(ms, std::memory_order_relaxed);
                engine.set_drum_tuning(live_kick_hz.load(), ms, live_snare_hz.load(), live_snare_decay.load(), live_hat_decay.load());
            } else if (cc == opts.snare_hz_cc) {
                const float hz = 100.0f + 300.0f * norm;
                live_snare_hz.store(hz, std::memory_order_relaxed);
                engine.set_drum_tuning(live_kick_hz.load(), live_kick_decay.load(), hz, live_snare_decay.load(), live_hat_decay.load());
            } else if (cc == opts.snare_decay_cc) {
                const float ms = 20.0f + 380.0f * norm;
                live_snare_decay.store(ms, std::memory_order_relaxed);
                engine.set_drum_tuning(live_kick_hz.load(), live_kick_decay.load(), live_snare_hz.load(), ms, live_hat_decay.load());
            } else if (cc == opts.hat_decay_cc) {
                const float ms = 10.0f + 190.0f * norm;
                live_hat_decay.store(ms, std::memory_order_relaxed);
                engine.set_drum_tuning(live_kick_hz.load(), live_kick_decay.load(), live_snare_hz.load(), live_snare_decay.load(), ms);
            } else if (cc == opts.perc_thresh_cc) {
                const float sc = 0.25f + 2.75f * norm;
                live_perc_thresh.store(sc, std::memory_order_relaxed);
                engine.set_perc_thresh(sc, live_kick_thresh.load(), live_snare_thresh.load(), live_hat_thresh.load(), live_perc_cooldown_ms.load());
            } else if (cc == opts.kick_thresh_cc) {
                const float sc = 0.25f + 3.75f * norm;
                live_kick_thresh.store(sc, std::memory_order_relaxed);
                engine.set_perc_thresh(live_perc_thresh.load(), sc, live_snare_thresh.load(), live_hat_thresh.load(), live_perc_cooldown_ms.load());
            } else if (cc == opts.snare_thresh_cc) {
                const float sc = 0.25f + 3.75f * norm;
                live_snare_thresh.store(sc, std::memory_order_relaxed);
                engine.set_perc_thresh(live_perc_thresh.load(), live_kick_thresh.load(), sc, live_hat_thresh.load(), live_perc_cooldown_ms.load());
            } else if (cc == opts.hat_thresh_cc) {
                const float sc = 0.25f + 3.75f * norm;
                live_hat_thresh.store(sc, std::memory_order_relaxed);
                engine.set_perc_thresh(live_perc_thresh.load(), live_kick_thresh.load(), live_snare_thresh.load(), sc, live_perc_cooldown_ms.load());
            } else if (cc == opts.formant_shift_cc) {
                const float st = -12.0f + 24.0f * norm;
                live_formant_st.store(st, std::memory_order_relaxed);
                engine.set_formant_shift(std::pow(2.0f, st / 12.0f));
            } else if (cc == opts.resonator_q_cc) {
                const float q = 0.25f + 3.75f * norm;
                live_q_scale.store(q, std::memory_order_relaxed);
                engine.set_resonator_q_scale(q);
            } else if (cc == opts.voice_cc) {
                const int v = std::clamp(static_cast<int>(std::lround(norm * 4.0f)), 0, 4);
                live_voice.store(v, std::memory_order_relaxed);
                engine.set_voice(static_cast<vt::SynthVoice>(v));
            }
        };
        auto on_pc = [&](uint8_t ch, uint8_t prog) {
            if (opts.midi_in_ch != 0 && static_cast<uint32_t>(ch + 1) != opts.midi_in_ch) {
                return;
            }
            if (prog < preset_list.size()) apply_preset_index(static_cast<int>(prog));
        };
        auto on_note = [&](uint8_t ch, uint8_t note, uint8_t /*vel*/) {
            if (opts.midi_in_ch != 0 && static_cast<uint32_t>(ch + 1) != opts.midi_in_ch) {
                return;
            }
            if (opts.bypass_note < 128 && note == opts.bypass_note) {
                const bool next = !live_bypass.load(std::memory_order_relaxed);
                live_bypass.store(next, std::memory_order_relaxed);
                engine.set_bypass(next);
            }
        };
        if (!midi.start_input(*opts.midi_in_target, on_cc, midi_err, on_pc, on_note)) {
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
    uint32_t recorder_sr = 0;
    std::string active_record_wav = opts.record_wav;
    if (!opts.record_wav.empty()) {
        std::string rec_err;
        recorder_sr = static_cast<uint32_t>(std::lround(engine.snapshot_stats().engine_sr));
        if (!recorder.open(opts.record_wav, recorder_sr, rec_err)) {
            std::cerr << "Error: " << rec_err << "\n";
            engine.stop();
            return 1;
        }
    }

    const vt::AuhalStats init_stats = engine.snapshot_stats();
    std::cout << std::fixed << std::setprecision(2)
              << "[" << timestamp_now() << "] voice-transducer v" << VT_VERSION_STRING << " running (Ctrl+C to stop)\n"
              << "  Input   : [" << in_dev->id << "] " << in_dev->name
              << " (" << in_dev->input_channels << "ch";
    if (opts.in_ch > 0) std::cout << ", ch " << opts.in_ch;
    std::cout << ", " << init_stats.actual_in_sr << " Hz, " << init_stats.actual_in_frames << " frames)\n";
    if (!opts.no_primary_out) {
        std::cout << "  Primary : [" << out_dev->id << "] " << out_dev->name
                  << " (" << out_dev->output_channels << "ch, ch " << opts.out_ch << "-" << (opts.out_ch + 1)
                  << ", " << init_stats.actual_out_sr << " Hz, " << init_stats.actual_out_frames << " frames)\n";
    }
    if (opts.midi_only) {
        std::cout << "  Output  : MIDI-only (" << opts.midi_out_target.value_or("virtual") << ")\n";
    }
    if (aux_dev.has_value()) {
        std::cout << "  Aux Out : [" << aux_dev->id << "] " << aux_dev->name
                  << " (" << aux_dev->output_channels << "ch, " << init_stats.actual_aux_sr
                  << " Hz, " << init_stats.actual_aux_frames << " frames"
                  << (opts.stems ? (", stems ch" + std::to_string(opts.stem_start_ch) + "-" + std::to_string(opts.stem_start_ch + stem_ch_count - 1)) : "") << ")\n";
    }
    if (init_stats.clock_mismatch) {
        std::cerr << "Warning: CLOCK MISMATCH detected (in=" << init_stats.actual_in_sr
                  << " Hz, out=" << init_stats.actual_out_sr << " Hz, aux=" << init_stats.actual_aux_sr
                  << " Hz) — drifting/resampling active. Align rates in Audio MIDI Setup for zero resampling.\n";
    }
    std::cout << "  Engine  : " << init_stats.engine_sr << " Hz, voice=" << vt::voice_name(opts.dsp.voice)
              << ", dry=" << opts.dry_mix << ", gain=" << opts.input_gain_db << " dB"
              << (opts.preset_name.empty() ? "" : (", preset=" + opts.preset_name)) << "\n" << std::flush;

    TerminalRawGuard tty_guard;
    if (opts.hotkeys) tty_guard.enable();

    auto print_status_line = [&]() {
        const auto st = engine.snapshot_stats();
        std::cout << std::fixed << std::setprecision(1)
                  << (live_bypass.load() ? "[BYP]" : "[LIVE]")
                  << (live_perc_mute.load() ? " [PMUTE]" : "")
                  << (live_tonal_mute.load() ? " [TMUTE]" : "")
                  << " preset=" << preset_list[static_cast<size_t>(live_preset_idx.load())].name
                  << " voice=" << vt::voice_name(static_cast<vt::SynthVoice>(live_voice.load()))
                  << " breath_bypass=" << (live_breath_bypass.load() ? "ON" : "OFF")
                  << " gain=" << live_gain_db.load() << "dB"
                  << " dry=" << live_dry.load()
                  << " perc_level=" << live_perc_level.load()
                  << " tonal_level=" << live_tonal_level.load()
                  << " sub=" << live_sub_level.load()
                  << " formant_shift=" << live_formant_st.load() << "st"
                  << " resonator_q=" << live_q_scale.load()
                  << " drone=" << live_drone_hz.load() << "Hz/" << live_drone_level.load()
                  << " pth=" << live_perc_thresh.load()
                  << " kick=" << live_kick_hz.load() << "Hz/" << live_kick_decay.load() << "ms"
                  << " snare=" << live_snare_hz.load() << "Hz/" << live_snare_decay.load() << "ms"
                  << " hat=" << live_hat_decay.load() << "ms"
                  << " in=" << vt::lin_to_db(st.in_clean_rms) << "dB"
                  << " out=" << vt::lin_to_db(st.out_rms) << "dB\n" << std::flush;
    };

    int exit_code = 0;
    bool reconnecting = false;
    std::vector<vt::MidiEvent> midi_buf(256);
    std::vector<vt::StereoSample> rec_buf(4096);
    auto last_meter = std::chrono::steady_clock::now();
    auto last_reconnect_try = std::chrono::steady_clock::now();
    uint64_t prev_k = 0, prev_s = 0, prev_h = 0;
    float hold_raw_db = -96.0f, hold_in_db = -96.0f, hold_out_db = -96.0f, hold_gr_db = 0.0f;
    auto hold_raw_t = last_meter, hold_in_t = last_meter, hold_out_t = last_meter, hold_gr_t = last_meter;

    const auto flush_midi = [&]() {
        if (opts.midi_out_target.has_value()) {
            const size_t n_midi = engine.drain_midi_events(midi_buf.data(), midi_buf.size());
            if (n_midi > 0) midi.send_batch(midi_buf.data(), n_midi);
            const auto offs = engine.active_note_offs();
            if (!offs.empty()) midi.send_batch(offs.data(), offs.size());
        }
    };

    const auto loop_sleep = opts.midi_out_target.has_value()
                                ? std::chrono::milliseconds(2)
                                : std::chrono::milliseconds(10);

    while (g_stop_requested == 0 && (engine.is_running() || reconnecting)) {
        if (opts.midi_out_target.has_value() && engine.is_running()) {
            const size_t n_midi = engine.drain_midi_events(midi_buf.data(), midi_buf.size());
            if (n_midi > 0) midi.send_batch(midi_buf.data(), n_midi);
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
                std::ostringstream speak;
                speak << std::fixed;
                if (ch == 'm' || ch == ' ') {
                    const bool b = !live_bypass.load(std::memory_order_relaxed);
                    live_bypass.store(b, std::memory_order_relaxed);
                    engine.set_bypass(b);
                    speak << "Bypass: " << (b ? "ON" : "OFF");
                } else if (ch == 'p') {
                    const bool m = !live_perc_mute.load(std::memory_order_relaxed);
                    live_perc_mute.store(m, std::memory_order_relaxed);
                    engine.set_perc_mute(m);
                    speak << "Percussion mute: " << (m ? "ON" : "OFF");
                } else if (ch == 't') {
                    const bool m = !live_tonal_mute.load(std::memory_order_relaxed);
                    live_tonal_mute.store(m, std::memory_order_relaxed);
                    engine.set_tonal_mute(m);
                    speak << "Tonal mute: " << (m ? "ON" : "OFF");
                } else if (ch == 'b') {
                    const bool bb = !live_breath_bypass.load(std::memory_order_relaxed);
                    live_breath_bypass.store(bb, std::memory_order_relaxed);
                    engine.set_breath_bypass(bb);
                    speak << "Breath bypass: " << (bb ? "ON" : "OFF");
                } else if (ch == 'v') {
                    const int v = (live_voice.load(std::memory_order_relaxed) + 1) % 5;
                    live_voice.store(v, std::memory_order_relaxed);
                    engine.set_voice(static_cast<vt::SynthVoice>(v));
                    speak << "Voice: " << vt::voice_name(static_cast<vt::SynthVoice>(v));
                } else if (ch == ',') {
                    apply_preset_index(live_preset_idx.load() - 1);
                } else if (ch == '.') {
                    apply_preset_index(live_preset_idx.load() + 1);
                } else if (ch == '[') {
                    const float d = std::max(0.0f, live_dry.load() - 0.1f);
                    live_dry.store(d); engine.set_dry_mix(d);
                    speak << "Dry mix: " << std::setprecision(2) << d;
                } else if (ch == ']') {
                    const float d = std::min(1.0f, live_dry.load() + 0.1f);
                    live_dry.store(d); engine.set_dry_mix(d);
                    speak << "Dry mix: " << std::setprecision(2) << d;
                } else if (ch == '-') {
                    const float g = std::max(-24.0f, live_gain_db.load() - 3.0f);
                    live_gain_db.store(g); engine.set_input_gain(vt::db_to_lin(g));
                    speak << "Input gain: " << std::setprecision(1) << g << " dB";
                } else if (ch == '=' || ch == '+') {
                    const float g = std::min(36.0f, live_gain_db.load() + 3.0f);
                    live_gain_db.store(g); engine.set_input_gain(vt::db_to_lin(g));
                    speak << "Input gain: " << std::setprecision(1) << g << " dB";
                } else if (ch == 's') {
                    const float s = std::max(0.0f, live_sub_level.load() - 0.1f);
                    live_sub_level.store(s); engine.set_sub_level(s);
                    speak << "Sub level: " << std::setprecision(2) << s;
                } else if (ch == 'S') {
                    const float s = std::min(2.0f, live_sub_level.load() + 0.1f);
                    live_sub_level.store(s); engine.set_sub_level(s);
                    speak << "Sub level: " << std::setprecision(2) << s;
                } else if (ch == 'k') {
                    const float v = std::max(0.0f, live_perc_level.load() - 0.1f);
                    live_perc_level.store(v); engine.set_perc_level(v);
                    speak << "Perc level: " << std::setprecision(2) << v;
                } else if (ch == 'K') {
                    const float v = std::min(2.0f, live_perc_level.load() + 0.1f);
                    live_perc_level.store(v); engine.set_perc_level(v);
                    speak << "Perc level: " << std::setprecision(2) << v;
                } else if (ch == 'u') {
                    const float v = std::max(0.0f, live_tonal_level.load() - 0.1f);
                    live_tonal_level.store(v); engine.set_tonal_level(v);
                    speak << "Tonal level: " << std::setprecision(2) << v;
                } else if (ch == 'U') {
                    const float v = std::min(2.0f, live_tonal_level.load() + 0.1f);
                    live_tonal_level.store(v); engine.set_tonal_level(v);
                    speak << "Tonal level: " << std::setprecision(2) << v;
                } else if (ch == 'l' || ch == 'L') {
                    const bool lt = !live_lock_timbre.load(std::memory_order_relaxed);
                    live_lock_timbre.store(lt, std::memory_order_relaxed);
                    speak << "Lock timbre: " << (lt ? "ON" : "OFF");
                } else if (ch == 'f') {
                    const float st = std::max(-12.0f, live_formant_st.load() - 1.0f);
                    live_formant_st.store(st); engine.set_formant_shift(std::pow(2.0f, st / 12.0f));
                    speak << "Formant shift: " << std::setprecision(1) << st << " st";
                } else if (ch == 'F') {
                    const float st = std::min(12.0f, live_formant_st.load() + 1.0f);
                    live_formant_st.store(st); engine.set_formant_shift(std::pow(2.0f, st / 12.0f));
                    speak << "Formant shift: " << std::setprecision(1) << st << " st";
                } else if (ch == 'r') {
                    const float q = std::max(0.25f, live_q_scale.load() - 0.2f);
                    live_q_scale.store(q); engine.set_resonator_q_scale(q);
                    speak << "Resonator Q: " << std::setprecision(2) << q;
                } else if (ch == 'R') {
                    const float q = std::min(4.0f, live_q_scale.load() + 0.2f);
                    live_q_scale.store(q); engine.set_resonator_q_scale(q);
                    speak << "Resonator Q: " << std::setprecision(2) << q;
                } else if (ch == 'd') {
                    const float lv = std::max(0.0f, live_drone_level.load() - 0.05f);
                    live_drone_level.store(lv);
                    engine.set_drone(live_drone_hz.load(), lv, opts.dsp.drone_ratio);
                    speak << "Drone level: " << std::setprecision(2) << lv;
                } else if (ch == 'D') {
                    const float lv = std::min(1.0f, live_drone_level.load() + 0.05f);
                    float hz = live_drone_hz.load();
                    if (hz <= 0.0f) { hz = 130.81f; live_drone_hz.store(hz); }
                    live_drone_level.store(lv);
                    engine.set_drone(hz, lv, opts.dsp.drone_ratio);
                    speak << "Drone level: " << std::setprecision(2) << lv;
                } else if (ch == '{') {
                    const float sc = std::max(0.1f, live_perc_thresh.load() - 0.1f);
                    live_perc_thresh.store(sc); engine.set_perc_thresh(sc, live_kick_thresh.load(), live_snare_thresh.load(), live_hat_thresh.load(), live_perc_cooldown_ms.load());
                    speak << "Perc thresh: " << std::setprecision(2) << sc;
                } else if (ch == '}') {
                    const float sc = std::min(4.0f, live_perc_thresh.load() + 0.1f);
                    live_perc_thresh.store(sc); engine.set_perc_thresh(sc, live_kick_thresh.load(), live_snare_thresh.load(), live_hat_thresh.load(), live_perc_cooldown_ms.load());
                    speak << "Perc thresh: " << std::setprecision(2) << sc;
                } else if (ch == 'h') {
                    print_hotkey_help(std::cout);
                } else if (ch == '?') {
                    print_status_line();
                } else if (ch == 'q') {
                    g_stop_requested = 1;
                }
                const std::string msg = speak.str();
                if (!msg.empty()) {
                    if (opts.meter) {
                        std::cout << "\r\033[K" << msg << "\n" << std::flush;
                    } else {
                        std::cout << msg << "\n" << std::flush;
                    }
                }
            }
        }

        if (!reconnecting && (engine.device_lost() || engine.sample_rate_changed() || engine.is_stalled(opts.watchdog_ms))) {
            const char* reason = engine.device_lost()
                                     ? "Audio device disconnected"
                                     : (engine.sample_rate_changed() ? "Sample rate changed" : "Input callback watchdog timeout");
            if (opts.fail_fast || opts.no_reconnect) {
                std::cerr << "\n[" << timestamp_now() << "] Error: " << reason << " — exiting (--fail-fast/--no-reconnect).\n";
                exit_code = 2;
                break;
            }
            std::cerr << "\n[" << timestamp_now() << "] Warning: " << reason << " — waiting to reconnect (Ctrl+C to stop)...\n";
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
                // Always reconnect by exact device name (never ephemeral numeric ID) to prevent silent fallback.
                const std::string in_target = resolved_in_name.empty() ? opts.in_query : resolved_in_name;
                const auto r_in = vt::resolve_device_checked(fresh, in_target, true, false, true).device;
                std::optional<vt::AudioDeviceInfo> r_out;
                if (!opts.no_primary_out) {
                    const std::string out_target = resolved_out_name.empty() ? opts.out_query : resolved_out_name;
                    r_out = vt::resolve_device_checked(fresh, out_target, false, true, true).device;
                }
                std::optional<vt::AudioDeviceInfo> r_aux;
                if (opts.aux_out_query.has_value()) {
                    const std::string aux_target = resolved_aux_name.empty() ? *opts.aux_out_query : resolved_aux_name;
                    r_aux = vt::resolve_device_checked(fresh, aux_target, false, true, true).device;
                }
                const bool safe_out = opts.no_primary_out || (r_out.has_value() && (!opts.require_headphones || !r_out->is_built_in_speakers));
                if (r_in.has_value() && safe_out && (!opts.aux_out_query.has_value() || r_aux.has_value())) {
                    cfg.input_device = *r_in;
                    if (r_out.has_value()) cfg.output_device = *r_out;
                    cfg.aux_output_device = r_aux;
                    cfg.ready_chime = false;  // Do not re-trigger chime on reconnect.
                    cfg.dry_mix = live_dry.load(std::memory_order_relaxed);
                    cfg.dsp_config.dry_mix = cfg.dry_mix;
                    cfg.dsp_config.bypass = live_bypass.load(std::memory_order_relaxed);
                    cfg.dsp_config.perc_mute = live_perc_mute.load(std::memory_order_relaxed);
                    cfg.dsp_config.tonal_mute = live_tonal_mute.load(std::memory_order_relaxed);
                    cfg.dsp_config.breath_bypass = live_breath_bypass.load(std::memory_order_relaxed);
                    cfg.dsp_config.voice = static_cast<vt::SynthVoice>(live_voice.load(std::memory_order_relaxed));
                    cfg.dsp_config.formant_shift = std::pow(2.0f, live_formant_st.load(std::memory_order_relaxed) / 12.0f);
                    cfg.dsp_config.resonator_q_scale = live_q_scale.load(std::memory_order_relaxed);
                    cfg.dsp_config.drone_hz = live_drone_hz.load(std::memory_order_relaxed);
                    cfg.dsp_config.drone_level = live_drone_level.load(std::memory_order_relaxed);
                    cfg.dsp_config.input_gain = vt::db_to_lin(live_gain_db.load(std::memory_order_relaxed));
                    cfg.dsp_config.sub_level = live_sub_level.load(std::memory_order_relaxed);
                    cfg.dsp_config.perc_level = live_perc_level.load(std::memory_order_relaxed);
                    cfg.dsp_config.tonal_level = live_tonal_level.load(std::memory_order_relaxed);
                    cfg.dsp_config.perc_thresh_scale = live_perc_thresh.load(std::memory_order_relaxed);
                    cfg.dsp_config.kick_thresh_scale = live_kick_thresh.load(std::memory_order_relaxed);
                    cfg.dsp_config.snare_thresh_scale = live_snare_thresh.load(std::memory_order_relaxed);
                    cfg.dsp_config.hat_thresh_scale = live_hat_thresh.load(std::memory_order_relaxed);
                    cfg.dsp_config.perc_cooldown_ms = live_perc_cooldown_ms.load(std::memory_order_relaxed);
                    cfg.dsp_config.min_f0_hz = live_min_f0.load(std::memory_order_relaxed);
                    cfg.dsp_config.max_f0_hz = live_max_f0.load(std::memory_order_relaxed);
                    cfg.dsp_config.tonal_only = live_tonal_only.load(std::memory_order_relaxed);
                    cfg.dsp_config.perc_only = live_perc_only.load(std::memory_order_relaxed);
                    cfg.dsp_config.allow_overlap = live_allow_overlap.load(std::memory_order_relaxed);
                    cfg.dsp_config.tonal_enter_db = live_tonal_enter_db.load(std::memory_order_relaxed);
                    cfg.dsp_config.tonal_exit_db = live_tonal_exit_db.load(std::memory_order_relaxed);
                    cfg.dsp_config.voicing_d_prime_exit = live_voicing_d_prime.load(std::memory_order_relaxed);
                    cfg.dsp_config.kick_freq_hz = live_kick_hz.load(std::memory_order_relaxed);
                    cfg.dsp_config.kick_decay_ms = live_kick_decay.load(std::memory_order_relaxed);
                    cfg.dsp_config.snare_freq_hz = live_snare_hz.load(std::memory_order_relaxed);
                    cfg.dsp_config.snare_decay_ms = live_snare_decay.load(std::memory_order_relaxed);
                    cfg.dsp_config.hat_decay_ms = live_hat_decay.load(std::memory_order_relaxed);
                    std::string re_err;
                    if (engine.start(cfg, re_err)) {
                        reconnecting = false;
                        std::cerr << "[" << timestamp_now() << "] Reconnected successfully.\n";
                        const uint32_t new_sr = static_cast<uint32_t>(std::lround(engine.snapshot_stats().engine_sr));
                        if (!opts.record_wav.empty() && recorder.is_open() && new_sr > 0 && new_sr != recorder_sr) {
                            recorder.close();
                            const std::string base = (opts.record_wav.size() > 4 &&
                                                      opts.record_wav.substr(opts.record_wav.size() - 4) == ".wav")
                                                         ? opts.record_wav.substr(0, opts.record_wav.size() - 4)
                                                         : opts.record_wav;
                            const std::string next_wav = base + "_" + std::to_string(new_sr) + "Hz.wav";
                            std::string rec_err;
                            if (recorder.open(next_wav, new_sr, rec_err)) {
                                recorder_sr = new_sr;
                                active_record_wav = next_wav;
                                std::cerr << "[" << timestamp_now()
                                          << "] Warning: Sample rate changed; reopened recording as '"
                                          << next_wav << "' @ " << new_sr << " Hz.\n";
                            } else {
                                std::cerr << "[" << timestamp_now()
                                          << "] Warning: Failed to reopen recording after sample-rate change: "
                                          << rec_err << "\n";
                            }
                        }
                    } else {
                        std::cerr << "[" << timestamp_now() << "] Reconnect attempt failed: " << re_err << "\n";
                    }
                }
            }
        }

        if (opts.meter && !reconnecting) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_meter >= std::chrono::milliseconds(100)) {
                last_meter = now;
                const auto st = engine.snapshot_stats();
                const float raw_pk_db = std::max(-96.0f, vt::lin_to_db(st.in_raw_peak_abs));
                const float in_db = std::max(-96.0f, vt::lin_to_db(st.in_clean_rms));
                const float pk_db = std::max(-96.0f, vt::lin_to_db(st.in_clean_peak_abs));
                const float out_db = std::max(-96.0f, vt::lin_to_db(st.out_rms));
                const float out_pk_db = std::max(-96.0f, vt::lin_to_db(st.out_peak_abs));
                constexpr auto kHold = std::chrono::milliseconds(1500);
                if (raw_pk_db >= hold_raw_db || now - hold_raw_t >= kHold) { hold_raw_db = raw_pk_db; hold_raw_t = now; }
                if (pk_db >= hold_in_db || now - hold_in_t >= kHold) { hold_in_db = pk_db; hold_in_t = now; }
                if (out_pk_db >= hold_out_db || now - hold_out_t >= kHold) { hold_out_db = out_pk_db; hold_out_t = now; }
                if (st.gr_db <= hold_gr_db || now - hold_gr_t >= kHold) { hold_gr_db = st.gr_db; hold_gr_t = now; }
                const char k_ch = (st.kick_count > prev_k) ? 'K' : '.';
                const char s_ch = (st.snare_count > prev_s) ? 'S' : '.';
                const char h_ch = (st.hat_count > prev_h) ? 'H' : '.';
                prev_k = st.kick_count;
                prev_s = st.snare_count;
                prev_h = st.hat_count;
                std::cout << "\r" << std::fixed << std::setprecision(1)
                          << "RAW:" << std::setw(5) << hold_raw_db << "dB "
                          << "IN:" << std::setw(5) << in_db << "(pk" << std::setw(5) << hold_in_db << ") "
                          << "GAIN:" << std::setw(4) << live_gain_db.load() << " "
                          << "G:" << (st.gate_gain > 0.5f ? "O" : "-") << " "
                          << "GR:" << std::setw(4) << hold_gr_db << " "
                          << "OUT:" << std::setw(5) << out_db << "(pk" << std::setw(5) << hold_out_db << ") "
                          << "DRY:" << std::setprecision(2) << live_dry.load() << " "
                          << "SUB:" << live_sub_level.load() << " "
                          << std::setprecision(1)
                          << "F0:" << std::setw(5) << (st.last_voiced ? st.last_f0_hz : 0.0f) << "("
                          << (st.last_voiced ? format_note_cents(st.last_f0_hz) : "--") << ") "
                          << "F1:" << std::setw(3) << static_cast<int>(st.last_f1_hz) << " "
                          << "F2:" << std::setw(4) << static_cast<int>(st.last_f2_hz) << " "
                          << "[" << k_ch << s_ch << h_ch << "] "
                          << (live_bypass.load() ? (opts.dsp.bypass_mode == vt::BypassMode::MuteWet ? "[MUTE]" : "[BYP]") : "[LIVE]")
                          << (live_lock_timbre.load() ? "[LK]" : "")
                          << (live_perc_mute.load() ? "[PMUTE]" : "")
                          << (live_tonal_mute.load() ? "[TMUTE]" : "")
                          << "  " << std::flush;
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
              << "\n[" << timestamp_now() << "] --- voice-transducer summary ---\n"
              << "  Callbacks (in/out/aux) : " << final_stats.input_callbacks << " / "
              << final_stats.output_callbacks << " / " << final_stats.aux_callbacks << "\n";
    if (!opts.no_primary_out) {
        std::cout << "  Primary xruns (u/o)    : " << final_stats.primary_underruns << " / "
                  << final_stats.primary_overruns << "\n";
    }
    if (aux_dev.has_value()) {
        std::cout << "  Aux xruns (u/o)        : " << final_stats.aux_underruns << " / "
                  << final_stats.aux_overruns << "\n";
    }
    std::cout << "  Callback time avg/max  : " << final_stats.avg_callback_ms << " ms / "
              << final_stats.max_callback_ms << " ms\n"
              << "  Peak / GR / non-fin    : " << final_stats.peak_abs << " / "
              << final_stats.gr_db << " dB / " << final_stats.non_finite_count << "\n"
              << "  Triggers (K / S / H)   : " << final_stats.kick_count << " / "
              << final_stats.snare_count << " / " << final_stats.hat_count << "\n";
    if (!opts.record_wav.empty()) {
        std::cout << "  Recorded WAV           : " << active_record_wav
                  << " (" << recorder.frames_written() << " frames)\n";
    }

    return exit_code;
}
