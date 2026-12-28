#!/usr/bin/env bash
# Bundles the compiled voice-transducer binary into a minimal clickable macOS .app launcher with microphone permission metadata.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
APP_DIR="${1:-$ROOT_DIR/dist/VoiceTransducer.app}"
BIN_SRC="$ROOT_DIR/voice-transducer"

if [[ ! -x "$BIN_SRC" ]]; then
    echo "Building voice-transducer..."
    make -C "$ROOT_DIR" all
fi

rm -rf "$APP_DIR"
mkdir -p "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Resources"
cp "$BIN_SRC" "$APP_DIR/Contents/MacOS/voice-transducer-bin"

cat > "$APP_DIR/Contents/MacOS/launcher" << 'EOF'
#!/usr/bin/env bash
DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$DIR/voice-transducer-bin"
osascript -e "tell application \"Terminal\"
    activate
    do script \"clear; '$BIN' --check-setup; echo ''; echo 'Starting voice-transducer with live meter & hotkeys (m=mute, p=drums, t=tonal, [/]=dry, -/+=gain, q=quit)...'; '$BIN' --require-headphones --meter --hotkeys || echo 'Safety stop: plug in wired headphones and reopen VoiceTransducer.app to avoid speaker feedback.'\"
end tell"
EOF
chmod +x "$APP_DIR/Contents/MacOS/launcher"

cat > "$APP_DIR/Contents/Info.plist" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>VoiceTransducer</string>
    <key>CFBundleIdentifier</key>
    <string>com.clintburgos.voice-transducer</string>
    <key>CFBundleVersion</key>
    <string>0.2.0</string>
    <key>CFBundleShortVersionString</key>
    <string>0.2.0</string>
    <key>CFBundleExecutable</key>
    <string>launcher</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>LSMinimumSystemVersion</key>
    <string>12.0</string>
    <key>NSMicrophoneUsageDescription</key>
    <string>voice-transducer captures live microphone audio for real-time vocal and beatbox synthesis.</string>
</dict>
</plist>
EOF

echo "Built $APP_DIR"
