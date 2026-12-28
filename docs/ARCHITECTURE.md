# Architecture — voice-transducer

## Design Invariants

- **Strict Causality**: Every DSP stage computes `y[n] = F(x[n], x[n-1], ..., x[n-K])` with zero future sample access (`0` algorithmic lookahead).
- **Real-Time Determinism**: Audio callbacks enable ARM64 hardware FTZ/DAZ (`fesetenv(FE_DFL_DISABLE_DENORMS_ENV)`), pre-allocate all scratch buffers prior to `AudioOutputUnitStart`, and execute with zero heap allocations, zero locks, and zero I/O.
- **Portable Pure-DSP Core**: `src/dsp/*` compiles with `-fPIC` to `libdsp.a` with zero macOS framework dependencies and exposes a stable C ABI (`vt_c_api.h`).

## Isolated Modules

Every module owns a single responsibility and strictly disjoint public boundary:

| Module | Files | One-Sentence Responsibility |
|---|---|---|
| Build & Packaging | `Makefile`, `CMakeLists.txt`, `.github/workflows/ci.yml`, `packaging/*` | Builds `libdsp.a`, `voice-transducer`, tests, macOS `.app` bundle, Homebrew formula, and cross-platform CI/release artifacts. |
| DSP Types & Guards | `src/dsp/types.hpp` | Defines causal feature/stem/config structs, fixed capacity bounds, and real-time finite/denormal/clamp safety primitives. |
| Presets | `src/dsp/presets.hpp` | Maps named musical and sound-design presets onto `EngineConfig` parameters without modifying routing or sample rate. |
| Wait-Free Ring | `src/dsp/spsc_ring.hpp` | Transfers audio/MIDI/recording frames lock-free between single producer and single consumer threads using acquire/release atomics. |
| Percussion Tracker | `src/dsp/percussion_tracker.hpp`, `src/dsp/percussion_tracker.cpp` | Detects causal plosive/fricative transient onsets with configurable threshold and HPF, classifying kick/snare/hi-hat triggers within `<15 ms`. |
| Tonal & Formant Tracker | `src/dsp/tonal_tracker.hpp`, `src/dsp/tonal_tracker.cpp` | Estimates causal fundamental frequency (`30–2000 Hz` configurable), RMS envelope, breathiness, and F1/F2 vowel formants via octave-safe CMNDF and subband centroids. |
| Percussion Synth | `src/dsp/percussion_synth.hpp`, `src/dsp/percussion_synth.cpp` | Generates deterministic clickless kick, snare, and PolyBLEP hi-hat voices with configurable pitch/decay tuning and isolated per-voice stems. |
| Tonal Synth | `src/dsp/tonal_synth.hpp`, `src/dsp/tonal_synth.cpp` | Generates phase-continuous multi-voice tonal, breath-bypass, and optional Sa/Pa drone audio shaped by ZDF/TPT SVF F1/F2 vowel resonators. |
| Safety Mixer | `src/dsp/safety_mixer.hpp`, `src/dsp/safety_mixer.cpp` | Sanitizes non-finite inputs, removes DC offset, applies a C1-continuous soft limiter into `[-1.0, 1.0]`, and tracks peak/knee/NaN diagnostics. |
| Transducer Engine | `src/dsp/transducer_engine.hpp`, `src/dsp/transducer_engine.cpp` | Coordinates the zero-allocation causal dual-path DSP graph per sample/block with input gain, noise gate, mode toggles, bypass, and stem outputs. |
| WAV I/O | `src/dsp/wav_io.hpp`, `src/dsp/wav_io.cpp` | Reads PCM16/PCM24/Float32 WAV files and streams Float32 stereo WAV output off the real-time audio thread. |
| C ABI | `src/dsp/vt_c_api.h`, `src/dsp/vt_c_api.cpp` | Exposes an opaque `extern "C"` wrapper over `TransducerEngine` and presets for C, Rust, Python, PipeWire/JACK, and plugin hosts. |
| CoreAudio Registry | `src/audio/device_registry.hpp`, `src/audio/device_registry.cpp` | Enumerates CoreAudio devices with strict ambiguity checking, JSON formatting, sample rates, Bluetooth flags, and built-in speaker safety flags. |
| CoreMIDI I/O | `src/audio/midi_io.hpp`, `src/audio/midi_io.cpp` | Sends drum/tonal MIDI notes, pitch bend, and CC events and receives CC control messages off the audio thread. |
| AUHAL Stream Engine | `src/audio/auhal_engine.hpp`, `src/audio/auhal_engine.cpp` | Drives CoreAudio input (`--in-ch`) and dual output AudioUnits with drift-locked resampling, stem routing, hot-plug listeners, and lock-free telemetry/MIDI/recording rings. |
| Standalone CLI | `src/main.cpp` | Parses routing/DSP/MIDI/offline flags, manages profiles, setup diagnostics, calibration, hot-plug recovery, live opt-in meter/hotkeys, and exit telemetry. |
| Portable Offline CLI | `src/offline_main.cpp` | Zero-OS-dependency WAV/stem renderer and uniform-hop feature CSV exporter (`vt-offline`) for Linux, Windows, and macOS. |
| Native macOS App | `src/app/vt_host_shim.{h,cpp}`, `src/app/VoiceTransducerApp.swift`, `packaging/macos/build_app.sh` | Native SwiftUI macOS app owning microphone TCC directly with device/channel pickers, presets, AirPods guard, vowel map, and WAV recording. |
| AudioUnit v2 Plugin | `src/au/vt_au_plugin.cpp`, `packaging/macos/build_au.sh` | Zero-dependency macOS `aufx/VTrd/ClBu` AudioUnit v2 effect plugin wrapping `libdsp` for Logic Pro, MainStage, GarageBand, and Ableton Live. |
| Windows WASAPI Host | `src/platform/windows_wasapi_main.cpp` | Minimal zero-dependency Windows shared-mode WASAPI live host built in CI on `windows-latest`. |
| Embedding Examples | `examples/c_api_embed.c`, `examples/jack_host.c` | Runnable C ABI v2 and Linux PipeWire/JACK2 host examples wrapping `libdsp.a`. |
| Verification Suite | `tests/*` | Verifies causal prefix invariance, `<15 ms` latency, dual-path tracking, safety bounds, extended pitch/modes/stems/WAV/C-ABI, resampling, and CLI contracts. |

## Signal Flow

```
Mic AUHAL (Bus 1, --in-ch or mono avg)
   │ non-interleaved Float32
   ▼
TransducerEngine::process_sample_stems (@ engine_sr)
   ├──► Input Gain + Optional Gate
   ├──► PercussionTracker ──► PercussionSynth (Kick / Snare / HiHat stems)
   │        │ (suppress_tonal unless --tonal-only or --no-duck)
   │        ▼
   └──► TonalTracker ──────► TonalSynth (+ Breath Bypass + Sa/Pa Drone)
                                      │
                                      ▼
                            SafetyMixer (+ dry_mix / bypass)
                                      │
            ┌─────────────────────────┼─────────────────────────┐
            ▼                         ▼                         ▼
   Primary SpscRing (16384)   Aux SpscRing (Stereo/Stems)   MIDI & WAV Rings
            │                         │                         │ (main thread)
            ▼                         ▼                         ▼
   FilteredPiResampler        FilteredPiResampler       CoreMIDI / WavStreamWriter
            │                         │
            ▼                         ▼
   Headphones (--out)         BlackHole ch 1-2 (or 1-12 stems)
```
