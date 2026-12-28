# voice-transducer

Ultra-low-latency causal Live Voice & Beatbox Musical Transducer in zero-dependency C++20.

## Quickstart (One Primary Download per OS)

Download from [GitHub Releases](https://github.com/clintburgos/voice-transducer/releases):

| OS | Primary Download | What's Included |
|---|---|---|
| **macOS 13.0+ (Apple Silicon & Intel Universal)** | **`VoiceTransducer-1.1.0-macos-universal.dmg`** | `VoiceTransducer.app` at root (`Simple \| Vocal Coach \| Studio Pro` modes), `Audio Plugins (VST3 & AU)/` (`VoiceTransducer.vst3` multi-out + MIDI Event bus, `VoiceTransducer.component`), `CLI Tools/` (`voice-transducer`, `vt-offline`), and **`First-Time Open (Clear Quarantine).command`** |
| **Windows 11 x64** | **`voice-transducer-windows-x64.zip`** | `VoiceTransducer.vst3` (multi-out VST3 + MIDI Event bus for Ableton Live 12 / Reaper / Bitwig), `voice-transducer.exe` (WASAPI live host), and `vt-offline.exe` |
| **Linux x86_64** | **`voice-transducer-linux-x86_64.tar.gz`** | `VoiceTransducer.vst3` (multi-out VST3 + MIDI Event bus), `bin/voice-transducer` (ALSA live host), `bin/vt-offline`, `lib/libvoice_transducer_dsp.a` (+ `libdsp.a` alias), headers, and `voice-transducer.pc` |

*Also published for macOS automation/DAW-only installs:* `VoiceTransducer-1.1.0-macos-universal.pkg` (MDM-ready installer installing App, AU, VST3, and `/usr/local/bin/` CLI tools), `VoiceTransducer-macos-universal.app.zip`, `VoiceTransducer-VST3-macos-universal.vst3.zip`, `VoiceTransducer-AU-macos-universal.component.zip`, and `voice-transducer-macos-universal.tar.gz` (Universal CLI + library).

### First-Time Open on macOS (Honest Gatekeeper Steps)
Unless built with Apple Developer ID credentials, macOS builds are **ad-hoc signed** and not notarized by Apple:
1. Drag `VoiceTransducer.app` to `/Applications` (and optionally `VoiceTransducer.vst3` to `~/Library/Audio/Plug-Ins/VST3/` or `VoiceTransducer.component` to `~/Library/Audio/Plug-Ins/Components/`).
2. Double-click **`First-Time Open (Clear Quarantine).command`** inside the `.dmg` (or run `xattr -dr com.apple.quarantine /Applications/VoiceTransducer.app`).
3. If macOS still warns, open **System Settings → Privacy & Security**, scroll down, and click **Open Anyway** next to *VoiceTransducer*.
4. When installing via Homebrew Cask, pass `--no-quarantine` (`brew install --cask --no-quarantine voice-transducer`).

> **Classroom Lock (MDM / Managed Macs):** Set `ClassroomLock = true` in the `com.clintburgos.voice-transducer` domain to lock `Require Headphones` ON and hide advanced studio/stems/extended controls:
> ```sh
> defaults write com.clintburgos.voice-transducer ClassroomLock -bool true
> ```

> **Audio Safety:** Use **wired headphones** to avoid acoustic feedback (`--require-headphones` / `Require Headphones` toggle blocks built-in speakers). Avoid Bluetooth headphones (AirPods) for live monitoring: HFP call mode degrades mic quality and wireless latency is typically 100–250 ms (vs `<15 ms` target).

## Build from Source

```sh
# macOS CLI + portable vt-offline + VST3 + C ABI example + all tests
make all test

# Linux ALSA live host + vt-offline + VST3 + libvoice_transducer_dsp.a + tests
sudo apt-get install -y libasound2-dev   # optional; enables bin/voice-transducer
make all test

# Optional Linux JACK / PipeWire host (requires libjack-dev)
make jack-host

# Pure-DSP tests + ASan/UBSan (macOS or Linux)
make test-dsp asan

# Universal macOS 13+ SwiftUI App, AudioUnit v2, VST3, .pkg/.dmg installer (all-in-one)
make bundles

# Or run individual scripts and validate:
./packaging/macos/build_vst3.sh
./build/tests/test_vst3_host dist/VoiceTransducer.vst3/Contents/MacOS/VoiceTransducer
cp -R dist/VoiceTransducer.component ~/Library/Audio/Plug-Ins/Components/
auval -v aufx VTrd ClBu

# Install binaries + libvoice_transducer_dsp.a (+ libdsp.a alias) + headers + pkg-config
sudo make install
```

## Windows 11 Setup (Ableton Live 12 ASIO Multi-Out & WASAPI)

1. Extract `voice-transducer-windows-x64.zip` and copy `VoiceTransducer.vst3` to:
   ```text
   C:\Program Files\Common Files\VST3\VoiceTransducer.vst3
   ```
2. In **Ableton Live 12** (with your audio interface ASIO driver selected for `<10 ms` latency), enable VST3 system folder scanning in **Settings → Plug-Ins**, load **Voice Transducer**, and route its 6 stereo audio output buses (`Main Mix`, `Kick`, `Snare`, `Hi-Hat`, `Tonal/Drone`, `Dry`) plus its **MIDI Out** event bus to separate audio/MIDI tracks.
3. For standalone testing without a DAW, run `voice-transducer.exe` (WASAPI shared-mode host with `winmm` MIDI out) or `vt-offline.exe` (batch WAV/stem/CSV processor):
   ```powershell
   .\voice-transducer.exe --list-devices
   .\voice-transducer.exe --preset bass-sub --in "Scarlett" --in-ch 1 --midi-out "loopMIDI"
   .\vt-offline.exe --offline-dir .\takes --offline-out-dir .\rendered --json
   ```

## Linux Setup (VST3, ALSA & PipeWire CLI Parity)

1. Extract `voice-transducer-linux-x86_64.tar.gz` and install the VST3 bundle to:
   ```sh
   mkdir -p ~/.vst3 && cp -R VoiceTransducer.vst3 ~/.vst3/
   ```
2. **ALSA / PipeWire / JACK CLI Parity:**

| Backend | Binary / Target | Notes |
|---|---|---|
| **VST3 Plugin (Reaper / Bitwig / Ardour)** | `~/.vst3/VoiceTransducer.vst3` | 1 stereo in, 6 stereo stem outs, 1 sample-accurate MIDI Event output bus |
| **ALSA Live Host** | `bin/voice-transducer` | Built automatically when `libasound2-dev` is installed |
| **PipeWire / JACK2 Host** | `make CXX=g++ jack-host` | Runnable via `pw-jack ./build/jack_host` (`examples/jack_host.c`) |
| **Offline / Batch Processor** | `bin/vt-offline` | Full parity (`--offline-dir`, `--offline-out-dir`, `--json`, `--dump-features`) |

## Platform Feature Matrix (macOS vs Windows vs Linux)

| Capability | macOS | Windows 11 | Linux |
|---|---|---|---|
| **Multi-Out VST3 + MIDI Event Bus** | Universal `arm64+x86_64` (1 in, 6 stereo outs, 1 MIDI out) | `x86_64-win` (1 in, 6 stereo outs, 1 MIDI out) | `x86_64-linux` (1 in, 6 stereo outs, 1 MIDI out) |
| **Live Audio Backend** | CoreAudio AUHAL + native SwiftUI app (`Simple \| Vocal Coach \| Studio Pro`) | WASAPI shared-mode (`voice-transducer.exe`) | ALSA (`voice-transducer`) / JACK (`examples/jack_host.c`) |
| **Smart Input Channel Default** | Ch 1 on `>=2` ch (`--in-ch 0`/`all` to downmix) | Ch 1 on `>=2` ch (`--in-ch 0`/`all` to downmix) | Ch 1 on `>=2` ch (`--in-ch 0`/`all` to downmix) |
| **AudioUnit v2 Plugin** | Universal `VoiceTransducer.component` | N/A (use VST3) | N/A (use VST3) |
| **Dual-Stream `--aux-out` & `--stems`** | `stereo12`/`stereo8`/`stereo6_3to8`/`mono6`/`compact4` | Use VST3 multi-out buses | Use VST3 multi-out buses |
| **`--midi-out` / `--midi-in` + Note-On Toggle** | Full CoreMIDI (`--midi-in-ch`, `--bypass-note`, CCs, PC, 2 ms drain thread) | `winmm` MIDI out | Offline/VST3 |
| **Offline WAV/Stems/Batch/CSV (`vt-offline`)** | Full (`--offline-dir`, `--json`, `--hop-ms`, `--dump-events`) | Full | Full |
| **C/C++ Embedding Library** | `libvoice_transducer_dsp.a` (+ `libdsp.a` alias) | Static/shared CMake target | `libvoice_transducer_dsp.a` (+ `libdsp.a` alias) |

## CLI Highlights

```sh
./voice-transducer --version
./voice-transducer --check-setup
./voice-transducer --list-devices [--json]
./voice-transducer --list-presets            # 15 presets (includes whisper-tonal)
./voice-transducer --calibrate 3             # --input-gain aware calibration + impulse ratio perc-thresh
./voice-transducer --preset bass-sub --in "Scarlett" --in-ch 1 --sr auto --follow-clock --hotkeys
```

| Area | Key Flags |
|---|---|
| **Discovery & General** | `--list-devices`, `--json`, `--list-presets`, `--list-midi`, `--check-setup`, `--calibrate <sec>`, `--version` (`-V`), `--help` (`-h`) |
| **Routing & Reliability** | `--in`, `--out`, `--aux-out`, `--no-primary-out` (`--aux-only`), `--midi-only`, `--exact`, `--in-ch <1..N\|0\|all>`, `--out-ch <1..N>`, `--stems`, `--stem-layout <stereo12\|stereo8\|stereo6_3to8\|mono6\|compact4>`, `--stem-start-ch <1..N>`, `--buffer <32..512>`, `--sr <44100..192000\|auto>`, `--follow-clock`, `--safe-bt-mic`, `--require-headphones`, `--wait-for-device`, `--watchdog-ms <ms>` (defaults to `2000` with wait/fail-fast), `--fail-fast`, `--no-reconnect` |
| **Presets & Modes** | `--preset <name>` (always applied before explicit DSP flags), `--lock-timbre`, `--voice <saw\|sub\|keys\|harmonic\|drone>`, `--tonal-only`, `--perc-only`, `--no-duck`, `--breath-bypass`, `--start-bypassed`, `--bypass-mode <dry\|mute>` |
| **Calibration & Tracking** | `--input-gain <dB>`, `--output-trim <dB>`, `--dry-mix <0..1>`, `--perc-level`, `--tonal-level`, `--gate <dB>`, `--hpf <hz>`, `--thresh <dB>`, `--perc-thresh`, `--kick-thresh`, `--snare-thresh`, `--hat-thresh`, `--perc-cooldown <ms>`, `--voicing-d-prime <0.2..0.65>`, `--min-f0`, `--max-f0` |
| **Sound Design** | `--formant-shift <st>`, `--resonator-q <scale>`, `--breath <0..2>`, `--sub-level <0..2>`, `--drone-hz <hz>`, `--drone-level <0..1>`, `--kick-hz/decay`, `--snare-hz/decay`, `--hat-decay` |
| **MIDI** | `--midi-out <virtual\|substr>`, `--midi-in <all\|substr>`, `--midi-in-ch <all\|1..16>`, `--midi-ch`, `--midi-drum-ch`, `--midi-tonal-ch`, `--midi-retrigger-st` (defaults to `1.0` for `scat`), `--midi-kick/snare/hat`, `--bypass-cc`, `--bypass-cc-mode <toggle\|hold>`, `--bypass-note <0..127>`, `--dry-cc`, `--perc-mute-cc`, `--tonal-mute-cc`, `--sub-cc`, `--drone-hz-cc`, `--kick/snare/hat-*-cc`, `--perc-thresh-cc`, `--kick-thresh-cc`, `--snare-thresh-cc`, `--hat-thresh-cc`, `--formant-shift-cc`, `--resonator-q-cc`, `--voice-cc`, Program Change preset switching |
| **Accessibility & Telemetry** | `--meter` (opt-in 10 Hz status line with raw ADC peak + 1.5 s peak-hold on IN/OUT/GR), `--hotkeys` (clean own-line deltas even with `--meter`; `h` cheat sheet, `?` full status), `--ready-chime` |
| **Profiles & Offline** | `--profile <name>`, `--save-profile <name>`, `--save-only`, `--offline-in`, `--offline-out`, `--offline-dir <in_dir>`, `--offline-out-dir <out_dir>`, `--json`, `--offline-stems <prefix>`, `--dump-features <csv>`, `--dump-events`, `--hop-ms <ms>`, `--record <out.wav>` |

## Live `--hotkeys` Reference

| Key | Action |
|---|---|
| `m` / `Space` | Toggle bypass |
| `p` / `t` / `b` | Toggle percussion mute / tonal mute / breath bypass |
| `v` | Cycle synth voice (`saw` → `sub` → `keys` → `harmonic` → `drone`) |
| `,` / `.` | Previous / next preset |
| `l` / `L` | Toggle lock-timbre (preserve voice/formants/levels across preset switches) |
| `[` / `]` | Dry mix `-0.1` / `+0.1` |
| `-` / `=` (`+`) | Input gain `-3 dB` / `+3 dB` |
| `s` / `S` | Sub-octave level `-0.1` / `+0.1` |
| `k` / `K` | Percussion bus level `-0.1` / `+0.1` |
| `u` / `U` | Tonal bus level `-0.1` / `+0.1` |
| `f` / `F` | Formant shift `-1 st` / `+1 st` |
| `r` / `R` | Resonator Q `-0.2` / `+0.2` |
| `d` / `D` | Drone level `-0.05` / `+0.05` |
| `{` / `}` | Percussion threshold scale `-0.1` / `+0.1` |
| `?` | Print full readable status (preset, voice, levels, Q, formant shift, drone, drum Hz/ms) |
| `h` | Print hotkey cheat sheet |
| `q` | Quit cleanly |

## Studio Routing (Ableton Live / OBS / Loopback)

1. Install BlackHole 16ch via **Existential Audio's GUI `.pkg` installer** ([https://existential.audio/blackhole/](https://existential.audio/blackhole/)) or Homebrew (`brew install blackhole-16ch`).
2. Run stems only to Ableton (avoiding monitoring comb-filtering):
   ```sh
   # Full 12-ch stereo stems (1-2 Mix, 3-4 Kick, 5-6 Snare, 7-8 Hat, 9-10 Tonal, 11-12 Dry)
   ./voice-transducer --in "Scarlett" --in-ch 1 --aux-out "BlackHole 16ch" --no-primary-out --stems --sr auto --follow-clock

   # Stereo 6-ch stems onto BlackHole 3-8 (3-4 Kick, 5-6 Snare+Hat, 7-8 Tonal; auto-starts ch 3)
   ./voice-transducer --in "Scarlett" --in-ch 1 --aux-out "BlackHole 16ch" --no-primary-out --stems --stem-layout stereo6_3to8 --sr auto --follow-clock

   # Compact 4-ch mono stems onto BlackHole 3-6 (Kick, Snare, Hat, Tonal)
   ./voice-transducer --in "Scarlett" --in-ch 1 --aux-out "BlackHole 16ch" --no-primary-out --stems --stem-layout compact4 --stem-start-ch 3 --sr auto --follow-clock
   ```
   Supported `--stem-layout` values: `stereo12` (12 ch), `stereo8` (8 ch: Kick/Snare/Hat/Tonal), `stereo6_3to8` (6 ch: Kick, Snare+Hat, Tonal; defaults to ch 3–8), `mono6` (6 ch: Mix/Kick/Snare/Hat/Tonal/Dry), `compact4` (4 ch: Kick/Snare/Hat/Tonal).
3. For MIDI-only routing (no speaker or aux bus):
   ```sh
   ./voice-transducer --in "Scarlett" --in-ch 1 --midi-out virtual --midi-only --preset scat
   ```

## Portable Offline Analysis (`vt-offline`)

Works identically on macOS, Linux, and Windows:

```sh
./vt-offline --offline-in take.wav --in-ch 1 --offline-out mix.wav --offline-stems stems/take --dump-features features.csv --hop-ms 5 --preset vocal-coach
./vt-offline --offline-dir ./takes --offline-out-dir ./rendered --json --preset bass-sub
```

CSV export is strictly uniform-hop by default (pass `--dump-events` to append extra rows at exact trigger/onset samples). Columns:
`sample,time_s,is_event,drum,perc_vel,suppress_tonal,voiced,new_onset,f0_hz,d_prime_min,gate_gain,env,accent,noisiness,f1_hz,f2_hz`
(`drum` uses string labels: `none`, `kick`, `snare`, `hat`).

## Embedding `libdsp.a` / Shared Library / C ABI v2 / JACK / CMake

Link flags when linking the static library from C:
- **macOS:** `-lc++ -lm`
- **Linux:** `-lstdc++ -lm`

```sh
# CMake (exports voice-transducer::dsp + optional shared library for Python ctypes)
cmake -B build-cmake -DCMAKE_BUILD_TYPE=Release -DVT_BUILD_SHARED=ON
cmake --build build-cmake -j
ctest --test-dir build-cmake --output-on-failure
```

Examples:
- [examples/c_api_embed.c](examples/c_api_embed.c) — minimal C ABI v2 host (built by Make, CMake, and CI).
- [examples/jack_host.c](examples/jack_host.c) — runnable Linux PipeWire (`pw-jack`) / JACK2 host (`make CXX=g++ jack-host`).
- [src/dsp/vt_c_api.h](src/dsp/vt_c_api.h) — versioned C ABI (`VT_API`, `VT_API_VERSION`, `VT_VERSION_STRING`, `struct_size`, runtime setters, stems, preset metadata).

## Contributing & Changelog

See [CONTRIBUTING.md](CONTRIBUTING.md) and [CHANGELOG.md](CHANGELOG.md).

## License

[MIT](LICENSE)
