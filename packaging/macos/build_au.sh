#!/usr/bin/env bash
# Compiles the Universal (arm64 + x86_64, macOS 13.0+) zero-dependency AudioUnit v2 plugin (VoiceTransducer.component).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
COMP_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.component}"
BUILD_DIR="$ROOT_DIR/build/au"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="1.1.0"; fi
SIGN_ID="${VT_CODESIGN_IDENTITY:--}"
IFS=. read -r VT_MAJ VT_MIN VT_PAT <<< "$VT_VERSION"
if [[ "${VT_MAJ:-0}" -eq 0 ]]; then
    # Pre-1.0 AudioComponent convention in this repo: 0.3.0 -> 0x030000, 0.4.0 -> 0x040000.
    VT_VER_INT=$(( (${VT_MIN:-0} << 16) | (${VT_PAT:-0} << 8) ))
else
    # Keep AudioComponent integer version strictly monotonic (1.0.0 -> 0x01000000, 1.1.0 -> 0x01010000 = 16842752).
    VT_VER_INT=$(( (${VT_MAJ:-1} << 24) | (${VT_MIN:-0} << 16) | (${VT_PAT:-0} << 8) ))
fi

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

rm -rf "$COMP_DIR" "$BUILD_DIR"
mkdir -p "$COMP_DIR/Contents/MacOS" "$BUILD_DIR/arm64" "$BUILD_DIR/x86_64"

echo "Building Universal (arm64 + x86_64, macOS 13.0+) VoiceTransducer.component v${VT_VERSION} (verInt=${VT_VER_INT})..."
for ARCH in arm64 x86_64; do
    OUT="$BUILD_DIR/$ARCH"
    OBJS=()
    for src in "${DSP_SRCS[@]}"; do
        base="$(basename "${src%.cpp}")"
        obj="$OUT/${base}.o"
        clang++ -std=c++20 -O2 -fPIC -arch "$ARCH" -mmacosx-version-min=13.0 \
            -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$src" -o "$obj"
        OBJS+=("$obj")
    done
    clang++ -std=c++20 -O2 -fPIC -arch "$ARCH" -mmacosx-version-min=13.0 \
        -Wall -Wextra -Werror -I"$ROOT_DIR/src" -c "$ROOT_DIR/src/au/vt_au_plugin.cpp" \
        -o "$OUT/vt_au_plugin.o"
    OBJS+=("$OUT/vt_au_plugin.o")
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -bundle \
        "${OBJS[@]}" \
        -framework AudioToolbox -framework AudioUnit -framework CoreFoundation \
        -o "$OUT/VoiceTransducerAU"
done

lipo -create \
    "$BUILD_DIR/arm64/VoiceTransducerAU" \
    "$BUILD_DIR/x86_64/VoiceTransducerAU" \
    -output "$COMP_DIR/Contents/MacOS/VoiceTransducerAU"

cat > "$COMP_DIR/Contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>VoiceTransducer</string>
    <key>CFBundleIdentifier</key>
    <string>com.clintburgos.voice-transducer.au</string>
    <key>CFBundleVersion</key>
    <string>${VT_VERSION}</string>
    <key>CFBundleShortVersionString</key>
    <string>${VT_VERSION}</string>
    <key>CFBundleExecutable</key>
    <string>VoiceTransducerAU</string>
    <key>CFBundlePackageType</key>
    <string>BNDL</string>
    <key>CFBundleSignature</key>
    <string>ClBu</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>AudioComponents</key>
    <array>
        <dict>
            <key>name</key>
            <string>Clinton Burgos: Voice Transducer</string>
            <key>description</key>
            <string>Causal Live Voice and Beatbox Musical Transducer</string>
            <key>factoryFunction</key>
            <string>VoiceTransducerAUFactory</string>
            <key>manufacturer</key>
            <string>ClBu</string>
            <key>subtype</key>
            <string>VTrd</string>
            <key>type</key>
            <string>aufx</string>
            <key>version</key>
            <integer>${VT_VER_INT}</integer>
            <key>sandboxSafe</key>
            <true/>
        </dict>
    </array>
</dict>
</plist>
EOF

if [[ "$SIGN_ID" == "-" ]]; then
    codesign --force --deep --sign - "$COMP_DIR"
else
    codesign --force --deep --options runtime --timestamp --sign "$SIGN_ID" "$COMP_DIR"
fi
echo "Built Universal AudioUnit v2 component: $COMP_DIR"
