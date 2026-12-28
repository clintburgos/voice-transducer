# Architecture — voice-transducer

## Design Invariants

- **Strict Causality**: Every DSP stage computes `y[n] = F(x[n], x[n-1], ..., x[n-K])` with zero future sample access (`0` algorithmic lookahead).
- **Real-Time Determinism**: Audio callbacks enable ARM64 hardware FTZ/DAZ (`fesetenv(FE_DFL_DISABLE_DENORMS_ENV)`), pre-allocate all scratch buffers prior to `AudioOutputUnitStart`, and execute with zero heap allocations, zero locks, and zero I/O.
- **Portable Pure-DSP Core**: `src/dsp/*` compiles to `libdsp.a` with zero macOS framework dependencies.

## Isolated Modules

Every module owns a single responsibility and strictly disjoint public boundary:

| Module | Files | One-Sentence Responsibility |
|---|---|---|
| Build Runner | `Makefile` | Compiles the pure C++20 DSP static library, standalone `voice-transducer` binary, and deterministic/CoreAudio test executables. |
| DSP Types & Guards | `src/dsp/types.hpp` | Defines causal feature/control structs, fixed capacity bounds, and real-time finite/denormal/clamp safety primitives. |
| Wait-Free Ring | `src/dsp/spsc_ring.hpp` | Transfers audio sample frames lock-free between single producer and single consumer threads using acquire/release atomics. |
| Percussion Tracker | `src/dsp/percussion_tracker.hpp`, `src/dsp/percussion_tracker.cpp` | Detects causal plosive/fricative transient onsets, classifies kick/snare/hi-hat triggers within <15 ms, and emits dynamic tonal-suppression state. |
| Tonal & Formant Tracker | `src/dsp/tonal_tracker.hpp`, `src/dsp/tonal_tracker.cpp` | Estimates causal fundamental frequency (>=80 Hz), RMS envelope, breathiness, and F1/F2 vowel formants within <20 ms via octave-safe CMNDF and subband centroids. |
| Percussion Synth | `src/dsp/percussion_synth.hpp`, `src/dsp/percussion_synth.cpp` | Generates deterministic clickless membranophone kick, body-plus-noise snare, and PolyBLEP metallic hi-hat voices driven by tracked velocity and noisiness. |
| Tonal Synth | `src/dsp/tonal_synth.hpp`, `src/dsp/tonal_synth.cpp` | Generates an expressive phase-continuous harmonic + breath-noise tonal voice shaped by 0-dB-peak ZDF/TPT SVF F1/F2 vowel resonators and amplitude/accent controls. |
| Safety Mixer | `src/dsp/safety_mixer.hpp`, `src/dsp/safety_mixer.cpp` | Sanitizes non-finite inputs, removes DC offset, applies a C1-continuous soft limiter into `[-1.0, 1.0]`, and tracks peak/NaN diagnostics. |
| Transducer Engine | `src/dsp/transducer_engine.hpp`, `src/dsp/transducer_engine.cpp` | Coordinates the zero-allocation causal dual-path DSP graph per sample/block, passing percussion suppression into the tonal tracker. |
| CoreAudio Registry | `src/audio/device_registry.hpp`, `src/audio/device_registry.cpp` | Enumerates macOS CoreAudio devices by ID or substring name along with channel counts and supported sample rates. |
| AUHAL Stream Engine | `src/audio/auhal_engine.hpp`, `src/audio/auhal_engine.cpp` | Drives low-latency CoreAudio input and dual output AudioUnits over SPSC rings with filtered-PI drift resampling and xrun/callback timing telemetry. |
| Standalone CLI | `src/main.cpp` | Parses device/buffer/routing flags, runs the live audio engine, and reports real-time latency and xrun statistics on the main thread. |
| Documentation | `README.md`, `docs/ARCHITECTURE.md` | Documents module boundaries, Ableton Live / BlackHole + headphone routing, and a repeatable real-ear microphone test procedure. |
| Verification Suite | `tests/*` | Verifies causal prefix invariance, <15 ms callback budget, dual-path percussive/tonal accuracy, bounded output safety, dual-clock SPSC streaming, and CLI/CoreAudio smoke checks. |

## Signal Flow

```
Mic AUHAL (Bus 1)
   │ non-interleaved Float32 -> mono downmix
   ▼
TransducerEngine::process_block (@ engine_sr = actual_in_sr)
   ├──► PercussionTracker ──► PercussionSynth ──┐
   │        │ (suppress_tonal)                  │
   │        ▼                                   ▼
   └──► TonalTracker ──────► TonalSynth ──► SafetyMixer (+ dry_mix)
                                                │
                         ┌──────────────────────┴──────────────────────┐
                         ▼                                             ▼
              Primary SpscRing (16384)                      Aux SpscRing (16384)
                         │                                             │
                         ▼                                             ▼
           FilteredPiResampler (Hermite4)                FilteredPiResampler (Hermite4)
                         │                                             │
                         ▼                                             ▼
             Primary Output AUHAL (Bus 0)                 Aux Output AUHAL (Bus 0)
             (Headphones: 1/2/N ch)                       (BlackHole: ch 1-2, 3..N=0)
```

## Multi-Clock SPSC Resampling (`FilteredPiResampler`)

- **Startup Prefill**: Output callbacks emit clean silence (`kAudioUnitRenderAction_OutputIsSilence`) until `ring.available_read() >= target_prefill`, where `target_prefill = max(2 * block_frames, ceil(actual_out_frames * (engine_sr / actual_out_sr)) + block_frames)`.
- **4-Sample Causal Shift Window**: Cubic Hermite interpolation (`Catmull-Rom`) reads a 4-sample shift register (`win_[0..3]`), maintaining `>= 2` lookahead samples (`win_[2..3]`) in the interpolation window.
- **Filtered-PI Drift Loop**: Midpoint ring occupancy error (`avail_mid - target_prefill`) passes through a causal 1-pole low-pass filter (`tau = 350 ms`) to reject block-rate sawtooth jitter, then drives a bounded PI correction `pi_corr in [-0.002, +0.002]` with anti-windup so `step = (engine_sr / out_sr) * (1.0 + pi_corr)`.
