#!/usr/bin/env bash
# Compiles the zero-dependency macOS AudioUnit v2 effect plugin (VoiceTransducer.component) and signs it ad-hoc.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
COMP_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.component}"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="0.4.0"; fi
IFS=. read -r VT_MAJ VT_MIN VT_PAT <<< "$VT_VERSION"
if [[ "${VT_MAJ:-0}" -eq 0 ]]; then
    # Pre-1.0 AudioComponent convention in this repo: 0.3.0 -> 0x030000 (196608), 0.4.0 -> 0x040000 (262144).
    VT_VER_INT=$(( (${VT_MIN:-0} << 16) | (${VT_PAT:-0} << 8) ))
else
    VT_VER_INT=$(( (${VT_MAJ:-0} << 16) | (${VT_MIN:-0} << 8) | ${VT_PAT:-0} ))
fi

make -C "$ROOT_DIR" libdsp.a

rm -rf "$COMP_DIR"
mkdir -p "$COMP_DIR/Contents/MacOS"

clang++ -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -bundle \
    -I"$ROOT_DIR/src" \
    "$ROOT_DIR/src/au/vt_au_plugin.cpp" \
    "$ROOT_DIR/build/libdsp.a" \
    -framework AudioToolbox -framework AudioUnit -framework CoreFoundation \
    -o "$COMP_DIR/Contents/MacOS/VoiceTransducerAU"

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

codesign --force --deep --sign - "$COMP_DIR"
echo "Built AudioUnit v2 component: $COMP_DIR"
