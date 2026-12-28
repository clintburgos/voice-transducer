# voice-transducer

Ultra-low-latency causal Live Voice & Beatbox Musical Transducer in zero-dependency C++20 for macOS CoreAudio (AUHAL).

## Build & Test

```sh
make all
make test
```

- `make all` builds `voice-transducer` and `build/libdsp.a`.
- `make test` builds and executes all pure-DSP causality/latency/tracking/safety suites and CoreAudio/CLI smoke checks.

## CLI Options

```sh
./voice-transducer --list-devices
./voice-transducer --in <id|substr> --out <id|substr> [--aux-out <id|substr>] [--buffer 64] [--sr 48000] [--dry-mix 0.0]
```

| Flag | Default | Description |
|---|---|---|
| `--list-devices` | — | Print CoreAudio devices as `[ID] Name \| in:N out:M \| sr:Hz \| default-in/out` and exit `0`. |
| `--in <id\|substr>` | System default input | Input microphone device ID or substring match. |
| `--out <id\|substr>` | System default output | Primary monitoring output (wired headphones). |
| `--aux-out <id\|substr>` | None | Optional secondary output (e.g., `"BlackHole 16ch"`). |
| `--buffer <frames>` | `64` | Requested AUHAL buffer size (`32..512`). |
| `--sr <hz>` | `48000` | Nominal sample rate (`44100` or `48000`). |
| `--dry-mix <0..1>` | `0.0` | Optional dry voice blend into synthesized stereo output. |
| `--help`, `-h` | — | Print usage and exit `0`. |

## Studio Routing (Headphones + Ableton Live)

### Option A: Dual AUHAL Streams (Recommended)
Run separate primary monitoring and virtual-bus streams with independent SPSC rings and filtered-PI drift resampling:

```sh
./voice-transducer --in "MacBook Air Microphone" --out "External Headphones" --aux-out "BlackHole 16ch" --buffer 64 --sr 48000
```

`voice-transducer` sends stereo synthesized audio to channels `1–2` of `BlackHole 16ch` (zeroing channels `3–16`) while simultaneously feeding your local headphones (`--out`).

### Option B: macOS Multi-Output Device
When both headphones and `BlackHole 16ch` share identical sample rates in **Audio MIDI Setup**, route a single stream to the aggregate:

```sh
./voice-transducer --out "Multi-Output Device" --buffer 64 --sr 48000
```

### Ableton Live Configuration
1. **Preferences -> Audio**: Set **Audio Input Device** to `BlackHole 16ch`, **Sample Rate** to `48000 Hz`, and **Buffer Size** to `64` or `128` samples.
2. Create an **Audio Track**, set **Audio From** to `Ext. In -> 1/2` (BlackHole channels 1–2), and arm/record or monitor (`In`). Disable software monitoring on the Ableton track if listening directly via `--out` headphones to prevent double monitoring.

## Latency Budget (`fs = 48000 Hz`)

| Stage | 64-Frame Block | 128-Frame Block |
|---|---:|---:|
| Input AUHAL capture buffer | 1.33 ms (64 smp) | 2.67 ms (128 smp) |
| Causal DSP algorithmic lookahead | 0.00 ms (0 smp) | 0.00 ms (0 smp) |
| Output SPSC ring prefill (`2 * block`) | 2.67 ms (128 smp) | 5.33 ms (256 smp) |
| Output AUHAL playback buffer | 1.33 ms (64 smp) | 2.67 ms (128 smp) |
| **Total Software + Buffer Round-Trip** | **5.33 ms (256 smp)** | **10.67 ms (512 smp)** |

## Real-Ear Live Microphone Test Procedure

1. Plug in wired headphones (`--out`) and position a dry vocal mic (`--in`) ~10–15 cm off-axis to prevent speaker feedback.
2. Launch:
   ```sh
   ./voice-transducer --buffer 64 --sr 48000
   ```
3. **Percussion Separation & Latency Check**: Perform crisp beatbox plosives and fricatives (`"B"` kick, `"Pf"`/`"K"` snare, `"Ts"` hi-hat) at ~120 BPM. Confirm instantaneous kick/snare/hat triggers with zero tonal bleed on kick tails.
4. **Pitch & Glide Tracking Check**: Hum or sing a steady note (~110 Hz A2 or ~220 Hz A3), then glide smoothly up an octave (`A2 -> A3 -> E4`). Confirm immediate pitch lock without octave jumping or spurious drum triggers.
5. **Vowel Formant Sweep**: Sustain a steady pitch while sweeping `"oo" -> "ah" -> "ee"`. Confirm resonant `F1`/`F2` timbre shifts smoothly without pitch drop-outs.
6. **Exit Telemetry Check**: Press `Ctrl+C` and verify `0` underruns/overruns, `0` non-finite samples, peak `<= 1.0`, and `max_callback_ms << 1.33 ms`.

See `docs/ARCHITECTURE.md` for isolated module boundaries and DSP/AUHAL internals.
