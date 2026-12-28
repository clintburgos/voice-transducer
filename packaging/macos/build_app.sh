#!/usr/bin/env bash
# Compiles the Universal (arm64 + x86_64, macOS 13.0+) native SwiftUI VoiceTransducer.app bundle.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
APP_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.app}"
BUILD_DIR="$ROOT_DIR/build/app"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="1.1.0"; fi
SIGN_ID="${VT_CODESIGN_IDENTITY:--}"

DSP_SRCS=(
    "$ROOT_DIR/src/dsp/percussion_tracker.cpp"
    "$ROOT_DIR/src/dsp/tonal_tracker.cpp"
    "$ROOT_DIR/src/dsp/percussion_synth.cpp"
    "$ROOT_DIR/src/dsp/tonal_synth.cpp"
    "$ROOT_DIR/src/dsp/safety_mixer.cpp"
    "$ROOT_DIR/src/dsp/transducer_engine.cpp"
    "$ROOT_DIR/src/dsp/wav_io.cpp"
    "$ROOT_DIR/src/dsp/vt_c_api.cpp"
)

rm -rf "$BUILD_DIR" "$APP_DIR"
mkdir -p "$BUILD_DIR/arm64" "$BUILD_DIR/x86_64" "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Resources"

echo "Building Universal (arm64 + x86_64, macOS 13.0+) VoiceTransducer.app v${VT_VERSION}..."
for ARCH in arm64 x86_64; do
    OUT="$BUILD_DIR/$ARCH"
    DSP_OBJS=()
    for src in "${DSP_SRCS[@]}"; do
        base="$(basename "${src%.cpp}")"
        obj="$OUT/${base}.o"
        clang++ -std=c++20 -O2 -fPIC -arch "$ARCH" -mmacosx-version-min=13.0 \
            -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$src" -o "$obj"
        DSP_OBJS+=("$obj")
    done
    ar rcs "$OUT/libvoice_transducer_dsp.a" "${DSP_OBJS[@]}"

    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -Wall -Wextra -Werror -I"$ROOT_DIR/src" \
        -c "$ROOT_DIR/src/audio/device_registry.cpp" -o "$OUT/device_registry.o"
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -Wall -Wextra -Werror -I"$ROOT_DIR/src" \
        -c "$ROOT_DIR/src/audio/midi_io.cpp" -o "$OUT/midi_io.o"
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -Wall -Wextra -Werror -I"$ROOT_DIR/src" \
        -c "$ROOT_DIR/src/audio/auhal_engine.cpp" -o "$OUT/auhal_engine.o"
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -Wall -Wextra -Werror -I"$ROOT_DIR/src" \
        -c "$ROOT_DIR/src/app/vt_host_shim.cpp" -o "$OUT/vt_host_shim.o"

    swiftc -O -parse-as-library -target "${ARCH}-apple-macos13.0" \
        -import-objc-header "$ROOT_DIR/src/app/vt_host_shim.h" \
        "$ROOT_DIR/src/app/VoiceTransducerApp.swift" \
        "$OUT/vt_host_shim.o" \
        "$OUT/auhal_engine.o" \
        "$OUT/midi_io.o" \
        "$OUT/device_registry.o" \
        "$OUT/libvoice_transducer_dsp.a" \
        -lc++ \
        -framework SwiftUI -framework AppKit -framework AVFoundation \
        -framework CoreAudio -framework AudioUnit -framework AudioToolbox \
        -framework CoreFoundation -framework CoreMIDI \
        -o "$OUT/VoiceTransducer"
done

lipo -create \
    "$BUILD_DIR/arm64/VoiceTransducer" \
    "$BUILD_DIR/x86_64/VoiceTransducer" \
    -output "$APP_DIR/Contents/MacOS/VoiceTransducer"

cat > "$APP_DIR/Contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>VoiceTransducer</string>
    <key>CFBundleDisplayName</key>
    <string>Voice Transducer</string>
    <key>CFBundleIdentifier</key>
    <string>com.clintburgos.voice-transducer</string>
    <key>CFBundleVersion</key>
    <string>${VT_VERSION}</string>
    <key>CFBundleShortVersionString</key>
    <string>${VT_VERSION}</string>
    <key>CFBundleExecutable</key>
    <string>VoiceTransducer</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSMicrophoneUsageDescription</key>
    <string>Voice Transducer captures live microphone audio for real-time vocal and beatbox synthesis.</string>
</dict>
</plist>
EOF

echo "Signing $APP_DIR (identity: ${SIGN_ID})..."
if [[ "$SIGN_ID" == "-" ]]; then
    codesign --force --deep --sign - "$APP_DIR"
else
    codesign --force --deep --options runtime --timestamp --sign "$SIGN_ID" "$APP_DIR"
fi
echo "Built Universal SwiftUI app: $APP_DIR"
