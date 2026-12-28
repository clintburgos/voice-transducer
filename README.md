# voice-transducer

Ultra-low-latency causal Live Voice & Beatbox Musical Transducer in zero-dependency C++20.

## Quickstart (No Terminal Needed)

Download from [GitHub Releases](https://github.com/clintburgos/voice-transducer/releases):
- **macOS App (`VoiceTransducer-macos-arm64.app.zip`)** — native SwiftUI window with device/channel pickers, clickable presets, AirPods HFP mic guard, live pitch-cents + F1/F2 vowel map, and 1-click WAV recording. *(Owns macOS Microphone permission directly; no Terminal popup.)*
- **macOS AudioUnit v2 Plugin (`VoiceTransducer-AU-macos-arm64.component.zip`)** — drop into `~/Library/Audio/Plug-Ins/Components/` for Logic Pro, MainStage, GarageBand, and Ableton Live (`aufx` / `VTrd`).
- **macOS CLI (`voice-transducer-macos-arm64.tar.gz`)** — full studio routing (`44.1`–`192 kHz`, follow-clock, dual-stream BlackHole stems, CoreMIDI out/in + Program Change, hotkeys, profiles, offline WAV/CSV).
- **Linux (`voice-transducer-linux-x86_64.tar.gz`)** — portable `vt-offline` CLI + `libdsp.a`.
- **Windows (`voice-transducer-windows-x64.zip`)** — zero-dependency WASAPI live host (`voice-transducer.exe`) + `vt-offline.exe`.

> **Gatekeeper (Ad-hoc Signed Builds):** Release binaries are ad-hoc signed without an Apple Developer ID certificate. On first launch, right-click → **Open**, or run:
> ```sh
> xattr -dr com.apple.quarantine VoiceTransducer.app
> ```
> Prebuilt macOS releases target Apple Silicon (`arm64`). On Intel Macs, build from source (or pass `-arch x86_64` / combine via `lipo` for universal binaries).

> **Audio Safety:** Use **wired headphones** to avoid acoustic feedback (`--require-headphones` / Safe HP toggle blocks built-in speakers). Avoid Bluetooth headphones (AirPods) for live monitoring: HFP call mode degrades mic quality and wireless latency is typically 100–250 ms (vs `<15 ms` target).

## Build from Source

```sh
# macOS CLI + portable vt-offline + C ABI example + all tests
make all test

# Pure-DSP tests + ASan/UBSan (macOS or Linux)
make test-dsp asan

# Native SwiftUI macOS App (no Terminal wrapper)
./packaging/macos/build_app.sh

# AudioUnit v2 Effect (.component) + validation
./packaging/macos/build_au.sh
cp -R dist/VoiceTransducer.component ~/Library/Audio/Plug-Ins/Components/
auval -v aufx VTrd ClBu

# Install CLI + vt-offline + libdsp.a + headers + pkg-config (PREFIX=/usr/local)
sudo make install      # macOS (or `sudo make install-dsp` on Linux)
```

## CLI Highlights

```sh
./voice-transducer --check-setup
./voice-transducer --list-devices [--json]
./voice-transducer --list-presets            # includes descriptions
./voice-transducer --calibrate 3             # measures room noise -> suggests --gate/--hpf/--thresh
./voice-transducer --preset bass-sub --in "Scarlett" --in-ch 1 --exact --sr auto --follow-clock --hotkeys
```

| Area | Key Flags |
|---|---|
| **Routing** | `--in`, `--out`, `--aux-out`, `--no-primary-out` (`--aux-only`), `--exact`, `--in-ch <1..N>`, `--out-ch <1..N>`, `--stems`, `--stem-start-ch <1..N>`, `--buffer <32..512>`, `--sr <44100..192000\|auto>`, `--follow-clock`, `--safe-bt-mic`, `--require-headphones`, `--wait-for-device`, `--fail-fast`, `--no-reconnect` |
| **Presets & Modes** | `--preset <name>` (always applied before explicit DSP flags), `--voice <saw\|sub\|keys\|harmonic\|drone>`, `--tonal-only`, `--perc-only`, `--no-duck`, `--breath-bypass`, `--start-bypassed`, `--bypass-mode <dry\|mute>` |
| **Calibration & Tracking** | `--input-gain <dB>`, `--output-trim <dB>`, `--dry-mix <0..1>`, `--perc-level`, `--tonal-level`, `--gate <dB>`, `--hpf <hz>`, `--thresh <dB>`, `--perc-thresh`, `--kick-thresh`, `--snare-thresh`, `--hat-thresh`, `--perc-cooldown <ms>`, `--voicing-d-prime <0.2..0.65>`, `--min-f0`, `--max-f0` |
| **Sound Design** | `--formant-shift <st>`, `--resonator-q <scale>`, `--breath <0..2>`, `--sub-level <0..2>`, `--drone-hz <hz>`, `--drone-level <0..1>`, `--kick-hz/decay`, `--snare-hz/decay`, `--hat-decay` |
| **MIDI** | `--midi-out <virtual\|substr>`, `--midi-in <all\|substr>`, `--midi-ch`, `--midi-drum-ch`, `--midi-tonal-ch`, `--midi-retrigger-st` (`1.0` chromatic), `--midi-kick/snare/hat`, `--bypass-cc`, `--bypass-cc-mode <toggle\|hold>`, `--dry-cc`, `--perc-mute-cc`, `--tonal-mute-cc`, `--sub-cc`, `--drone-hz-cc`, `--kick/snare/hat-*-cc`, `--perc-thresh-cc`, `--formant-shift-cc`, `--resonator-q-cc`, `--voice-cc`, Program Change preset switching |
| **Accessibility & Telemetry** | `--meter` (opt-in 10 Hz post-gain IN/PK/GAIN/G/GR/OUT/DRY/SUB/F0/F1/F2), `--hotkeys` (single status line per keypress for VoiceOver; `?` prints status), `--ready-chime` |
| **Profiles & Offline** | `--profile <name>`, `--save-profile <name>`, `--offline-in`, `--offline-out`, `--offline-stems <prefix>`, `--dump-features <csv>`, `--record <out.wav>` |

## Studio Routing (Ableton Live / OBS / Loopback)

1. Install BlackHole 16ch (`brew install blackhole-16ch`).
2. Run stems only to Ableton (avoiding monitoring comb-filtering):
   ```sh
   ./voice-transducer --in "Scarlett" --in-ch 1 --aux-out "BlackHole 16ch" --no-primary-out --stems --sr auto --follow-clock
   ```
   Stem pairs starting at `--stem-start-ch` (default `1`): `1-2` Mix, `3-4` Kick, `5-6` Snare, `7-8` Hi-Hat, `9-10` Tonal/Drone, `11-12` Dry.
3. For OBS/Loopback, route `--aux-out "BlackHole 16ch"` (or capture `1-2`) and match sample rates to avoid clock-mismatch resampling.

## Portable Offline Analysis (`vt-offline`)

Works identically on macOS, Linux, and Windows:

```sh
./vt-offline --offline-in take.wav --in-ch 1 --offline-out mix.wav --offline-stems stems/take --dump-features features.csv --hop-ms 5 --preset vocal-coach
```

CSV columns: `sample,time_s,drum,perc_vel,suppress_tonal,voiced,new_onset,f0_hz,env,accent,noisiness,f1_hz,f2_hz`.

## Embedding `libdsp.a` / C ABI v2 / JACK / CMake

Link flags when linking the static library from C:
- **macOS:** `-lc++ -lm`
- **Linux:** `-lstdc++ -lm`

```sh
# CMake (exports voice-transducer::dsp + pkg-config .pc)
cmake -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake -j
ctest --test-dir build-cmake --output-on-failure
```

Examples:
- [examples/c_api_embed.c](examples/c_api_embed.c) — minimal C ABI v2 host (built by Make, CMake, and CI).
- [examples/jack_host.c](examples/jack_host.c) — runnable Linux PipeWire (`pw-jack`) / JACK2 host.
- [src/dsp/vt_c_api.h](src/dsp/vt_c_api.h) — versioned C ABI (`VT_API`, `VT_API_VERSION`, `struct_size`, runtime setters, stems, preset metadata).

## License

[MIT](LICENSE)
