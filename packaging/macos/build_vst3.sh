#!/usr/bin/env bash
# Compiles the Universal (arm64 + x86_64, macOS 13.0+) zero-dependency VoiceTransducer.vst3 bundle and signs it ad-hoc.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
VST3_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.vst3}"
BUILD_DIR="$ROOT_DIR/build/vst3"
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

rm -rf "$VST3_DIR" "$BUILD_DIR"
mkdir -p "$VST3_DIR/Contents/MacOS" "$BUILD_DIR/arm64" "$BUILD_DIR/x86_64"

echo "Building Universal (arm64 + x86_64, macOS 13.0+) VoiceTransducer.vst3..."
for ARCH in arm64 x86_64; do
    OBJS=()
    for src in "${DSP_SRCS[@]}"; do
        base="$(basename "${src%.cpp}")"
        obj="$BUILD_DIR/$ARCH/${base}.o"
        clang++ -std=c++20 -O2 -fPIC -arch "$ARCH" -mmacosx-version-min=13.0 \
            -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$src" -o "$obj"
        OBJS+=("$obj")
    done
    clang++ -std=c++20 -O2 -fPIC -arch "$ARCH" -mmacosx-version-min=13.0 \
        -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$ROOT_DIR/src/vst3/vt_vst3_plugin.cpp" \
        -o "$BUILD_DIR/$ARCH/vt_vst3_plugin.o"
    OBJS+=("$BUILD_DIR/$ARCH/vt_vst3_plugin.o")
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -bundle \
        "${OBJS[@]}" -o "$BUILD_DIR/$ARCH/VoiceTransducer"
done

lipo -create \
    "$BUILD_DIR/arm64/VoiceTransducer" \
    "$BUILD_DIR/x86_64/VoiceTransducer" \
    -output "$VST3_DIR/Contents/MacOS/VoiceTransducer"

cat > "$VST3_DIR/Contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>VoiceTransducer</string>
    <key>CFBundleDisplayName</key>
    <string>Voice Transducer</string>
    <key>CFBundleIdentifier</key>
    <string>com.clintburgos.voice-transducer.vst3</string>
    <key>CFBundleVersion</key>
    <string>${VT_VERSION}</string>
    <key>CFBundleShortVersionString</key>
    <string>${VT_VERSION}</string>
    <key>CFBundleExecutable</key>
    <string>VoiceTransducer</string>
    <key>CFBundlePackageType</key>
    <string>BNDL</string>
    <key>CFBundleSignature</key>
    <string>ClBu</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
</dict>
</plist>
EOF

echo -n "BNDLClBu" > "$VST3_DIR/Contents/PkgInfo"
if [[ "$SIGN_ID" == "-" ]]; then
    codesign --force --deep --sign - "$VST3_DIR"
else
    codesign --force --deep --options runtime --timestamp --sign "$SIGN_ID" "$VST3_DIR"
fi
echo "Built Universal VST3 bundle: $VST3_DIR"
