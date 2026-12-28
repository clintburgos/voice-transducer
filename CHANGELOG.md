# Changelog

All notable changes to `voice-transducer` are documented in this file.

## [0.4.0] - 2026-12-28

### Added
- Single-source version `0.4.0` (`--version` / `-V` on `voice-transducer` and `vt-offline`; AU bundle version `0x040000` / `262144`).
- `CONTRIBUTING.md`, `CHANGELOG.md`, optional `make jack-host` target for Linux JACK/PipeWire, and CMake `VT_BUILD_SHARED` option for Python ctypes / FFI labs.
- `packaging/macos/build_pkg.sh` generating MDM-ready `.pkg` installer and `.dmg` bundling `VoiceTransducer.app` and `VoiceTransducer.component`.
- Release tarballs on macOS and Linux now bundle `build/libdsp.a`, `src/dsp/vt_c_api.h`, `src/dsp/*.hpp`, `voice-transducer.pc`, and CMake config templates.
- `--stem-layout <stereo12|mono6|compact4>` on `voice-transducer` (`compact4` maps mono kick/snare/hat/tonal onto 4 channels).
- `--midi-only` headless MIDI mode (runs trackers + `--midi-out` with no audio output bus), `--midi-in-ch <all|1..16>`, `--kick-thresh-cc`, `--snare-thresh-cc`, `--hat-thresh-cc`, and `--watchdog-ms` input-callback stall detection with timestamped lifecycle logs.
- `--dump-events` opt-in flag for extra trigger/onset rows in feature CSV exports.
- Native SwiftUI app parity: `Drone Hz` note picker/slider/`Sa-Pa` vs `Sa-Ma` toggle, `Output Trim`, `Out Ch`, `Stem Start Ch`, `Stem Layout`, `176.4/192 kHz` rates, peak-held `GR`, `in_peak_db` / `out_peak_db`, `VowelMapView` whisper cursor + fading trajectory trail, cents tuner bar, Play Last Recording button, Spacebar bypass shortcut + `LIVE`/`BYPASSED` badge, Auto-Reconnect, Save/Load Profiles (`~/.config/voice-transducer/*.cfg`), collapsible Stage & Extended controls (Gate, HPF, Min/Max F0, Voicing D', Breath Gain, per-band thresholds, cooldown, Start Bypassed, CoreMIDI Out/In + bypass CC, 1-click Calibrate Room 2s), Setup & Ableton Guide sheet, and `ClassroomLock` MDM preference key.
- AudioUnit v2 expanded to 30 parameters (adds `Output Trim`, `Noise Gate`, `Rumble HPF`, `Drone Hz`, `Drone Level`, `Kick/Snare/Hat` tuning, `Min/Max F0`, `Voicing D'`, and `Breath Gain`).

### Changed
- `SynthVoice::Harmonic` now blends an in-phase PolyBLEP saw bed so `throat`/`harmonic` presets at 45–75 Hz excite F1/F2 resonators.
- `-1 octave` sub-sine smoothly fades out below ~28 Hz so 35 Hz lip rolls do not dump 17.5 Hz sub-audible energy.
- `scat` preset enables `breath_bypass = true` by default and defaults `--midi-retrigger-st` to `1.0` when not explicitly overridden.
- `--dump-features` is strictly uniform-hop by default with `is_event`, `d_prime_min`, `gate_gain`, and string drum labels (`none`/`kick`/`snare`/`hat`).
- `--hotkeys` emits concise, VoiceOver-speakable single-delta feedback per keypress and adds `h` for the cheat sheet; `?` prints full readable status.
- Reconnect always matches by exact CoreAudio device name (never ephemeral numeric ID); loud warnings fire when mono-summing `>2` input channels without `--in-ch`.
- SwiftUI Bluetooth banner `Use <Built-in Mic>` auto-restarts a running engine and auto-engages built-in mic on startup; `Safe HP` renamed to `Require Headphones`.
- `vt-offline` aligned with `--perc-level`, `--tonal-level`, `--start-bypassed`, `--bypass-mode`, `--dump-events`, `--version`, and sectioned `--help`.
- `README.md` documents macOS vs Windows flag differences, Linux `CXX=g++`, Existential Audio BlackHole `.pkg` link, Gatekeeper quarantine removal for `.app`/`.component`/CLI, and all implemented `--hotkeys`.

## [0.3.1] - 2026-12-27
- MSVC C++20 portability, WASAPI device/channel/MIDI flags, console NoteOff cleanup.

## [0.3.0] - 2026-12-27
- Native SwiftUI app, AUv2 plugin, portable `vt-offline`, Windows WASAPI host, C ABI v2, 14 presets, MIDI split & 4-job CI.

## [0.2.0] - 2026-12-26
- Presets, MIDI, stems, 44.1–192 kHz support, offline WAV, C ABI, MIT license, CI, packaging.
