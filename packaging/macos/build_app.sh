#!/usr/bin/env bash
# Compiles the real native SwiftUI VoiceTransducer.app bundle (no osascript/Terminal wrapper) and signs it ad-hoc.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
APP_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.app}"
BUILD_DIR="$ROOT_DIR/build/app"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="0.4.0"; fi

mkdir -p "$BUILD_DIR" "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Resources"

echo "Building libdsp.a..."
make -C "$ROOT_DIR" libdsp.a

echo "Compiling AUHAL host shim..."
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$ROOT_DIR/src/audio/device_registry.cpp" -o "$BUILD_DIR/device_registry.o"
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$ROOT_DIR/src/audio/midi_io.cpp" -o "$BUILD_DIR/midi_io.o"
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$ROOT_DIR/src/audio/auhal_engine.cpp" -o "$BUILD_DIR/auhal_engine.o"
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$ROOT_DIR/src/app/vt_host_shim.cpp" -o "$BUILD_DIR/vt_host_shim.o"

echo "Compiling native SwiftUI app..."
swiftc -O -parse-as-library \
    -import-objc-header "$ROOT_DIR/src/app/vt_host_shim.h" \
    "$ROOT_DIR/src/app/VoiceTransducerApp.swift" \
    "$BUILD_DIR/vt_host_shim.o" \
    "$BUILD_DIR/auhal_engine.o" \
    "$BUILD_DIR/midi_io.o" \
    "$BUILD_DIR/device_registry.o" \
    "$ROOT_DIR/build/libdsp.a" \
    -lc++ \
    -framework SwiftUI -framework AppKit -framework AVFoundation \
    -framework CoreAudio -framework AudioUnit -framework AudioToolbox \
    -framework CoreFoundation -framework CoreMIDI \
    -o "$APP_DIR/Contents/MacOS/VoiceTransducer"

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
    <string>14.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSMicrophoneUsageDescription</key>
    <string>Voice Transducer captures live microphone audio for real-time vocal and beatbox synthesis.</string>
</dict>
</plist>
EOF

echo "Ad-hoc signing $APP_DIR..."
codesign --force --deep --sign - "$APP_DIR"
echo "Built native SwiftUI app: $APP_DIR"
