# voice-transducer

Ultra-low-latency causal Live Voice & Beatbox Musical Transducer in zero-dependency C++20.

## Quickstart (No Terminal Needed)

Download from [GitHub Releases](https://github.com/clintburgos/voice-transducer/releases):
- **macOS App (`VoiceTransducer-macos-arm64.app.zip`)** — native SwiftUI window with device/channel pickers (ID + rate), clickable presets with plain-English descriptions, AirPods HFP mic guard, `Drone Hz` note/slider/`Sa-Pa` vs `Sa-Ma`, peak-held `GR`, cents tuner bar, `VowelMapView` trajectory trail + whisper cursor, Play Last Recording, Spacebar bypass, collapsible Stage & Extended controls (Gate, HPF, Min/Max F0, Voicing D', Breath Gain, drum thresholds, CoreMIDI, 1-click Calibrate Room 2s, Save/Load Profiles), and built-in Setup & Ableton Guide. *(Owns macOS Microphone permission directly; no Terminal popup.)*
- **macOS AudioUnit v2 Plugin (`VoiceTransducer-AU-macos-arm64.component.zip`)** — drop into `~/Library/Audio/Plug-Ins/Components/` for Logic Pro, MainStage, GarageBand, and Ableton Live (`aufx` / `VTrd`, 30 automatable parameters).
- **macOS CLI (`voice-transducer-macos-arm64.tar.gz`)** — full studio routing (`44.1`–`192 kHz`, follow-clock, dual-stream BlackHole stems in `stereo12`/`mono6`/`compact4`, `--midi-only`, CoreMIDI out/in + Program Change, speakable hotkeys, profiles, offline WAV/CSV, plus `libdsp.a`, headers, `voice-transducer.pc`, and CMake config).
- **Linux (`voice-transducer-linux-x86_64.tar.gz`)** — portable `vt-offline` CLI + `libdsp.a` + headers + `voice-transducer.pc` + CMake config.
- **Windows (`voice-transducer-windows-x64.zip`)** — zero-dependency WASAPI live host (`voice-transducer.exe`) + `vt-offline.exe`.

> **Gatekeeper (Ad-hoc Signed Builds):** Release binaries are ad-hoc signed without an Apple Developer ID certificate. Remove the quarantine attribute after downloading:
> ```sh
> # Native macOS app
> xattr -dr com.apple.quarantine VoiceTransducer.app
>
> # AudioUnit v2 plugin (install into ~/Library/Audio/Plug-Ins/Components/)
> cp -R VoiceTransducer.component ~/Library/Audio/Plug-Ins/Components/
> xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/VoiceTransducer.component
>
> # CLI tarball binaries
> xattr -dr com.apple.quarantine voice-transducer vt-offline
> ```
> Prebuilt macOS releases target Apple Silicon (`arm64`). On Intel Macs, build from source.

> **Classroom Lock (MDM / Managed Macs):** Set `ClassroomLock = true` in the `com.clintburgos.voice-transducer` domain to lock `Require Headphones` ON and hide advanced studio/stems/extended controls:
> ```sh
> defaults write com.clintburgos.voice-transducer ClassroomLock -bool true
> ```

> **Audio Safety:** Use **wired headphones** to avoid acoustic feedback (`--require-headphones` / `Require Headphones` toggle blocks built-in speakers). Avoid Bluetooth headphones (AirPods) for live monitoring: HFP call mode degrades mic quality and wireless latency is typically 100–250 ms (vs `<15 ms` target).

## Build from Source

```sh
# macOS CLI + portable vt-offline + C ABI example + all tests
make all test

# Linux portable libdsp.a + vt-offline + C ABI example + tests (use CXX=g++)
make CXX=g++ libdsp.a vt-offline c-example test-dsp

# Optional Linux JACK / PipeWire host (requires libjack-dev)
make CXX=g++ jack-host

# Pure-DSP tests + ASan/UBSan (macOS or Linux)
make test-dsp asan        # add CXX=g++ on Linux

# Native SwiftUI macOS App, AudioUnit v2, validation, and MDM .pkg/.dmg installer
./packaging/macos/build_app.sh
./packaging/macos/build_au.sh
cp -R dist/VoiceTransducer.component ~/Library/Audio/Plug-Ins/Components/
auval -v aufx VTrd ClBu
./packaging/macos/build_pkg.sh

# Install CLI + vt-offline + libdsp.a + headers + pkg-config (PREFIX=/usr/local)
sudo make install         # macOS (or `sudo make install-dsp` on Linux)
```

## Platform Feature Matrix (macOS vs Windows vs Linux)

| Capability | macOS (`voice-transducer`) | Windows (`voice-transducer.exe`) | Linux (`vt-offline` / `jack_host`) |
|---|---|---|---|
| Live Audio Backend | CoreAudio AUHAL | WASAPI shared-mode | JACK / PipeWire (`examples/jack_host.c`) |
| Device/Channel Routing (`--in`, `--out`, `--in-ch`) | Full | Supported | JACK patchbay |
| Dual-Stream `--aux-out` & `--stems` (`stereo12`/`mono6`/`compact4`) | Full | Not supported | Not yet (offline stems supported) |
| `--midi-out` / `--midi-only` | CoreMIDI virtual or port | `winmm` output port | Not yet |
| `--midi-in` CC & Program Change | Full (`--midi-in-ch`, per-band CCs) | Not supported | Not yet |
| `--hotkeys`, `--meter`, `--calibrate`, `--profile`, `--watchdog-ms` | Full | Basic live host | N/A (`vt-offline` is batch) |
| Offline WAV/Stems/CSV (`vt-offline`) | Full | Full | Full |
| Native App / AudioUnit v2 | `VoiceTransducer.app` + `.component` | Use VST3 roadmap / `vt-offline` | Use `libdsp.a` / `jack_host` |

## CLI Highlights

```sh
./voice-transducer --version
./voice-transducer --check-setup
./voice-transducer --list-devices [--json]
./voice-transducer --list-presets            # includes descriptions
./voice-transducer --calibrate 3             # --input-gain aware room calibration + Step 2 whisper hint
./voice-transducer --preset bass-sub --in "Scarlett" --in-ch 1 --exact --sr auto --follow-clock --hotkeys
```

| Area | Key Flags |
|---|---|
| **Discovery & General** | `--list-devices`, `--json`, `--list-presets`, `--list-midi`, `--check-setup`, `--calibrate <sec>`, `--version` (`-V`), `--help` (`-h`) |
| **Routing & Reliability** | `--in`, `--out`, `--aux-out`, `--no-primary-out` (`--aux-only`), `--midi-only`, `--exact`, `--in-ch <1..N>`, `--out-ch <1..N>`, `--stems`, `--stem-layout <stereo12\|mono6\|compact4>`, `--stem-start-ch <1..N>`, `--buffer <32..512>`, `--sr <44100..192000\|auto>`, `--follow-clock`, `--safe-bt-mic`, `--require-headphones`, `--wait-for-device`, `--watchdog-ms <ms>`, `--fail-fast`, `--no-reconnect` |
| **Presets & Modes** | `--preset <name>` (always applied before explicit DSP flags), `--voice <saw\|sub\|keys\|harmonic\|drone>`, `--tonal-only`, `--perc-only`, `--no-duck`, `--breath-bypass`, `--start-bypassed`, `--bypass-mode <dry\|mute>` |
| **Calibration & Tracking** | `--input-gain <dB>`, `--output-trim <dB>`, `--dry-mix <0..1>`, `--perc-level`, `--tonal-level`, `--gate <dB>`, `--hpf <hz>`, `--thresh <dB>`, `--perc-thresh`, `--kick-thresh`, `--snare-thresh`, `--hat-thresh`, `--perc-cooldown <ms>`, `--voicing-d-prime <0.2..0.65>`, `--min-f0`, `--max-f0` |
| **Sound Design** | `--formant-shift <st>`, `--resonator-q <scale>`, `--breath <0..2>`, `--sub-level <0..2>`, `--drone-hz <hz>`, `--drone-level <0..1>`, `--kick-hz/decay`, `--snare-hz/decay`, `--hat-decay` |
| **MIDI** | `--midi-out <virtual\|substr>`, `--midi-in <all\|substr>`, `--midi-in-ch <all\|1..16>`, `--midi-ch`, `--midi-drum-ch`, `--midi-tonal-ch`, `--midi-retrigger-st` (defaults to `1.0` for `scat`), `--midi-kick/snare/hat`, `--bypass-cc`, `--bypass-cc-mode <toggle\|hold>`, `--dry-cc`, `--perc-mute-cc`, `--tonal-mute-cc`, `--sub-cc`, `--drone-hz-cc`, `--kick/snare/hat-*-cc`, `--perc-thresh-cc`, `--kick-thresh-cc`, `--snare-thresh-cc`, `--hat-thresh-cc`, `--formant-shift-cc`, `--resonator-q-cc`, `--voice-cc`, Program Change preset switching |
| **Accessibility & Telemetry** | `--meter` (opt-in 10 Hz status line), `--hotkeys` (speakable single-delta feedback per keypress; `h` cheat sheet, `?` full status), `--ready-chime` |
| **Profiles & Offline** | `--profile <name>`, `--save-profile <name>`, `--offline-in`, `--offline-out`, `--offline-stems <prefix>`, `--dump-features <csv>`, `--dump-events`, `--record <out.wav>` |

## Live `--hotkeys` Reference

| Key | Action |
|---|---|
| `m` / `Space` | Toggle bypass |
| `p` / `t` / `b` | Toggle percussion mute / tonal mute / breath bypass |
| `v` | Cycle synth voice (`saw` → `sub` → `keys` → `harmonic` → `drone`) |
| `,` / `.` | Previous / next preset |
| `[` / `]` | Dry mix `-0.1` / `+0.1` |
| `-` / `=` (`+`) | Input gain `-3 dB` / `+3 dB` |
| `s` / `S` | Sub-octave level `-0.1` / `+0.1` |
| `k` / `K` | Percussion bus level `-0.1` / `+0.1` |
| `l` / `L` | Tonal bus level `-0.1` / `+0.1` |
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

   # Compact 4-ch mono stems onto BlackHole 3-6 (Kick, Snare, Hat, Tonal)
   ./voice-transducer --in "Scarlett" --in-ch 1 --aux-out "BlackHole 16ch" --no-primary-out --stems --stem-layout compact4 --stem-start-ch 3 --sr auto --follow-clock
   ```
   Supported `--stem-layout` values: `stereo12` (12 ch), `mono6` (6 ch: Mix/Kick/Snare/Hat/Tonal/Dry), `compact4` (4 ch: Kick/Snare/Hat/Tonal).
3. For MIDI-only routing (no speaker or aux bus):
   ```sh
   ./voice-transducer --in "Scarlett" --in-ch 1 --midi-out virtual --midi-only --preset scat
   ```

## Portable Offline Analysis (`vt-offline`)

Works identically on macOS, Linux, and Windows:

```sh
./vt-offline --offline-in take.wav --in-ch 1 --offline-out mix.wav --offline-stems stems/take --dump-features features.csv --hop-ms 5 --preset vocal-coach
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
