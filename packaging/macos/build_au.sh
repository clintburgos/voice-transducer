#!/usr/bin/env bash
# Compiles the zero-dependency macOS AudioUnit v2 effect plugin (VoiceTransducer.component) and signs it ad-hoc.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
COMP_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.component}"

make -C "$ROOT_DIR" libdsp.a

rm -rf "$COMP_DIR"
mkdir -p "$COMP_DIR/Contents/MacOS"

clang++ -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -bundle \
    -I"$ROOT_DIR/src" \
    "$ROOT_DIR/src/au/vt_au_plugin.cpp" \
    "$ROOT_DIR/build/libdsp.a" \
    -framework AudioToolbox -framework AudioUnit -framework CoreFoundation \
    -o "$COMP_DIR/Contents/MacOS/VoiceTransducerAU"

cat > "$COMP_DIR/Contents/Info.plist" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>VoiceTransducer</string>
    <key>CFBundleIdentifier</key>
    <string>com.clintburgos.voice-transducer.au</string>
    <key>CFBundleVersion</key>
    <string>0.3.0</string>
    <key>CFBundleShortVersionString</key>
    <string>0.3.0</string>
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
            <integer>196608</integer>
            <key>sandboxSafe</key>
            <true/>
        </dict>
    </array>
</dict>
</plist>
EOF

codesign --force --deep --sign - "$COMP_DIR"
echo "Built AudioUnit v2 component: $COMP_DIR"
