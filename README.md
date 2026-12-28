# voice-transducer

Ultra-low-latency causal Live Voice & Beatbox Musical Transducer in zero-dependency C++20.

- **macOS standalone CLI (`voice-transducer`)**: CoreAudio AUHAL + CoreMIDI (`44.1`–`192 kHz`, follow-clock mode, dual-stream BlackHole stems, live meter/hotkeys).
- **Portable DSP library (`libdsp.a` + `src/dsp/vt_c_api.h`)**: Zero OS dependencies; builds cleanly on macOS, Linux (`make CXX=g++ libdsp.a test-dsp`), and cross-platform CMake hosts (PipeWire/JACK, Rust FFI, JUCE/VST3, Windows).
- **License**: [MIT](LICENSE).

## Quickstart

Prebuilt macOS binaries are attached to tagged GitHub Releases (`voice-transducer-macos-arm64.tar.gz`). To build from source (requires Xcode Command Line Tools on macOS):

```sh
make all
make test
```

Optional install (`PREFIX=/usr/local` by default):

```sh
sudo make install
```

Build a clickable macOS launcher bundle (`dist/VoiceTransducer.app`):

```sh
./packaging/macos/build_app.sh
```

Run the setup doctor first (checks BlackHole 16ch, headphones, Bluetooth, and sample rates):

```sh
./voice-transducer --check-setup
```

> **Safety Warning**: Plug in **wired headphones** before launching. Default routing to built-in MacBook speakers risks acoustic feedback (`--require-headphones` / `--no-speakers` blocks built-in speakers). Avoid Bluetooth headphones (AirPods) for live play: HFP call mode degrades mic quality and wireless latency exceeds the `<15 ms` target.

> **macOS Microphone Permission**: If input is silent, grant access to your terminal app in **System Settings → Privacy & Security → Microphone**.

## CLI Overview

```sh
./voice-transducer --list-devices [--json]
./voice-transducer --list-presets
./voice-transducer --list-midi
./voice-transducer --preset bass-sub --in-ch 1 --sr 96000 --meter --hotkeys
```

| Category | Key Flags |
|---|---|
| **Discovery** | `--list-devices`, `--json`, `--list-presets`, `--list-midi`, `--check-setup`, `--help` |
| **Routing & Clock** | `--in`, `--out`, `--aux-out`, `--in-ch <1..N>`, `--stems`, `--buffer <32..512>`, `--sr <44100\|48000\|88200\|96000\|176400\|192000\|auto>`, `--follow-clock`, `--require-headphones`, `--fail-fast`, `--no-reconnect` |
| **Presets & Modes** | `--preset <default\|bass\|bass-sub\|throat\|scat\|keys\|harmonic\|drone\|whisper\|tight\|industrial\|vocal-coach\|beatbox-only>`, `--tonal-only` (`--no-perc`), `--perc-only`, `--no-duck`, `--breath-bypass` |
| **Calibration & Pitch** | `--dry-mix <0..1>`, `--input-gain <dB>`, `--gate <dB>`, `--hpf <hz>`, `--thresh <dB>`, `--perc-thresh <scale>`, `--min-f0 <30..200>`, `--max-f0 <200..2000>` |
| **Sound Design** | `--formant-shift <st>`, `--resonator-q <scale>`, `--breath <0..2>`, `--sub-level <0..2>`, `--drone-hz <hz>`, `--drone-level <0..1>`, `--kick-hz`, `--kick-decay`, `--snare-hz`, `--snare-decay`, `--hat-decay` |
| **MIDI & Control** | `--midi-out <virtual\|substr>`, `--midi-in <all\|substr>`, `--midi-ch <1..16>`, `--midi-kick/snare/hat`, `--bypass-cc`, `--dry-cc`, `--perc-mute-cc`, `--sub-cc`, `--meter`, `--hotkeys`, `--ready-chime` |
| **Profiles & Offline** | `--profile <name>`, `--save-profile <name>`, `--offline-in <in.wav> --offline-out <out.wav> [--dump-features <csv>]`, `--record <out.wav>` |

Ambiguous device substrings (e.g., `--aux-out "Background"`) fail loudly listing every matching `[ID] Name`. All parse and resolution errors emit a single line to `stderr` for VoiceOver clarity. Live `--meter` telemetry is opt-in (off by default).

### Live Hotkeys (`--hotkeys`)
- `m` / `Space`: toggle bypass/mute (passes dry voice through `SafetyMixer`)
- `p` / `t`: mute/unmute percussion or tonal path
- `[` / `]`: adjust dry-mix `±0.1`
- `-` / `=`: adjust input gain `±3 dB`
- `q`: quit cleanly

## Studio Routing (Headphones + Ableton Live / OBS / QuickTime)

Install BlackHole 16ch if not present:

```sh
brew install blackhole-16ch
# or download from https://existential.audio/blackhole/
```

### Dual AUHAL Streams + Isolated Stems
```sh
./voice-transducer --in "Scarlett" --in-ch 1 --out "External Headphones" --aux-out "BlackHole 16ch" --stems --buffer 64 --sr auto --follow-clock
```

With `--stems`, `BlackHole 16ch` receives phase-locked stereo stems:
- **1–2**: Main mix · **3–4**: Kick · **5–6**: Snare · **7–8**: Hi-Hat · **9–10**: Tonal/Drone · **11–12**: Dry · **13–16**: Zeroed.

Without `--stems`, channels **1–2** carry the stereo mix and **3–16** are zeroed.

### Ableton Live Configuration
1. **Preferences → Audio**: Input Device `BlackHole 16ch`, Buffer `64` or `128`, matching sample rate (or pass `--follow-clock` to leave studio clocks untouched).
2. Create an Audio Track from `Ext. In → 1/2` (or `3/4`, `5/6`, `7/8`, `9/10` for stems). Disable track monitoring if listening directly via `--out` headphones.
3. For MIDI Drum Racks/synths, pass `--midi-out virtual` and select `voice-transducer` as MIDI input in Ableton.

### Quick Recording & Social Capture (TikTok / OBS / QuickTime)
- Direct WAV capture (lock-free, zero RT file I/O): `./voice-transducer --record take.wav --meter`
- OBS / QuickTime: select `BlackHole 16ch` as audio input source (ch `1–2`).

## Deterministic Offline Benchmarking (No CoreAudio)

```sh
./voice-transducer --offline-in dry_take.wav --offline-out synth_take.wav --dump-features features.csv
```

Supports PCM16, PCM24, and Float32 WAV files at arbitrary sample rates.

## Embedding `libdsp.a` (Linux / Windows / Rust / C++)

```sh
make CXX=g++ libdsp.a test-dsp
# or with CMake:
cmake -B build-cmake -DCMAKE_BUILD_TYPE=Release && cmake --build build-cmake -j && ctest --test-dir build-cmake --output-on-failure
```

See [src/dsp/vt_c_api.h](src/dsp/vt_c_api.h) and [examples/c_api_embed.c](examples/c_api_embed.c) for the stable `extern "C"` ABI.

## Latency Budget (`fs = 48000 Hz`)

| Stage | 64-Frame Block | 128-Frame Block |
|---|---:|---:|
| Input AUHAL capture buffer | 1.33 ms (64 smp) | 2.67 ms (128 smp) |
| Causal DSP algorithmic lookahead | 0.00 ms (0 smp) | 0.00 ms (0 smp) |
| Output SPSC ring prefill (`2 * block`) | 2.67 ms (128 smp) | 5.33 ms (256 smp) |
| Output AUHAL playback buffer | 1.33 ms (64 smp) | 2.67 ms (128 smp) |
| **Total Software + Buffer Round-Trip** | **5.33 ms (256 smp)** | **10.67 ms (512 smp)** |

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for isolated module boundaries and DSP/AUHAL internals.
