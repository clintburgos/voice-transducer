# Contributing to voice-transducer

Thank you for contributing. This project values minimal, zero-dependency, real-time safe C++20 DSP.

## Design Rules

- **Strict causality & zero lookahead:** Every DSP block processes sample-by-sample or causally with zero heap allocations inside audio callbacks.
- **Compiler hygiene:** Keep all C/C++ builds warning-free under `-Wall -Wextra -Werror` (macOS/Linux) and `/W4` (MSVC).
- **Single-source version:** Update `VT_VERSION_STRING` in [src/dsp/vt_c_api.h](src/dsp/vt_c_api.h) and `project(... VERSION ...)` in [CMakeLists.txt](CMakeLists.txt) together. Packaging scripts read `VT_VERSION_STRING` automatically.
- **One-sentence module headers:** Each header/source file starts with a one-sentence responsibility comment.

## Local Verification

```sh
# macOS (full DSP + CoreAudio + CLI tests)
make clean && make all test && make asan

# Linux (portable DSP + vt-offline + ASan/UBSan)
make CXX=g++ libdsp.a vt-offline c-example test-dsp asan

# macOS native app, AudioUnit v2, VST3, validation, and installer
./packaging/macos/build_app.sh
./packaging/macos/build_au.sh
./packaging/macos/build_vst3.sh
./build/tests/test_vst3_host dist/VoiceTransducer.vst3/Contents/MacOS/VoiceTransducer
cp -R dist/VoiceTransducer.component ~/Library/Audio/Plug-Ins/Components/
auval -v aufx VTrd ClBu
./packaging/macos/build_pkg.sh
```

## Pull Requests

- Keep diffs focused on one issue or feature.
- Add or update tests in `tests/` for DSP, preset, CSV, or CLI behavior changes.
- Never weaken or remove existing tests to make a change pass.
