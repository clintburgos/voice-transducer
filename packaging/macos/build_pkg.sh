#!/usr/bin/env bash
# Builds Universal macOS .pkg installer (App + AU + VST3 + CLI Tools) and .dmg with clean subfolders and quarantine helper.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
OUT_DIR="${1:-$ROOT_DIR/dist}"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="1.1.0"; fi
SIGN_ID="${VT_CODESIGN_IDENTITY:--}"

APP_SRC="$OUT_DIR/VoiceTransducer.app"
COMP_SRC="$OUT_DIR/VoiceTransducer.component"
VST3_SRC="$OUT_DIR/VoiceTransducer.vst3"
CLI_LIVE_SRC="$OUT_DIR/voice-transducer"
CLI_OFFLINE_SRC="$OUT_DIR/vt-offline"
WORK_DIR="$ROOT_DIR/build/pkg"
CLI_BUILD="$WORK_DIR/cli_universal"
STAGE_APP="$WORK_DIR/root_app"
STAGE_AU="$WORK_DIR/root_au"
STAGE_VST3="$WORK_DIR/root_vst3"
STAGE_CLI="$WORK_DIR/root_cli"
DMG_STAGE="$WORK_DIR/dmg"

if [[ ! -d "$APP_SRC" ]]; then
    "$ROOT_DIR/packaging/macos/build_app.sh" "$APP_SRC"
fi
if [[ ! -d "$COMP_SRC" ]]; then
    "$ROOT_DIR/packaging/macos/build_au.sh" "$COMP_SRC"
fi
if [[ ! -d "$VST3_SRC" ]]; then
    "$ROOT_DIR/packaging/macos/build_vst3.sh" "$VST3_SRC"
fi

rm -rf "$WORK_DIR"
mkdir -p \
    "$CLI_BUILD/arm64" "$CLI_BUILD/x86_64" \
    "$STAGE_APP/Applications" \
    "$STAGE_AU/Library/Audio/Plug-Ins/Components" \
    "$STAGE_VST3/Library/Audio/Plug-Ins/VST3" \
    "$STAGE_CLI/usr/local/bin" \
    "$DMG_STAGE/Audio Plugins (VST3 & AU)" \
    "$DMG_STAGE/CLI Tools" \
    "$OUT_DIR"

echo "Building Universal (arm64 + x86_64, macOS 13.0+) CLI binaries..."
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
for ARCH in arm64 x86_64; do
    OUT="$CLI_BUILD/$ARCH"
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
        -c "$ROOT_DIR/src/main.cpp" -o "$OUT/main.o"
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 -Wall -Wextra -Werror -I"$ROOT_DIR/src" \
        -c "$ROOT_DIR/src/offline_main.cpp" -o "$OUT/offline_main.o"
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 \
        "$OUT/main.o" "$OUT/device_registry.o" "$OUT/midi_io.o" "$OUT/auhal_engine.o" "$OUT/libvoice_transducer_dsp.a" \
        -framework CoreAudio -framework AudioUnit -framework AudioToolbox -framework CoreFoundation -framework CoreMIDI \
        -o "$OUT/voice-transducer"
    clang++ -std=c++20 -O2 -arch "$ARCH" -mmacosx-version-min=13.0 \
        "$OUT/offline_main.o" "$OUT/libvoice_transducer_dsp.a" \
        -o "$OUT/vt-offline"
done

lipo -create "$CLI_BUILD/arm64/voice-transducer" "$CLI_BUILD/x86_64/voice-transducer" -output "$CLI_LIVE_SRC"
lipo -create "$CLI_BUILD/arm64/vt-offline" "$CLI_BUILD/x86_64/vt-offline" -output "$CLI_OFFLINE_SRC"
chmod 755 "$CLI_LIVE_SRC" "$CLI_OFFLINE_SRC"
if [[ "$SIGN_ID" == "-" ]]; then
    codesign --force --sign - "$CLI_LIVE_SRC"
    codesign --force --sign - "$CLI_OFFLINE_SRC"
else
    codesign --force --options runtime --timestamp --sign "$SIGN_ID" "$CLI_LIVE_SRC"
    codesign --force --options runtime --timestamp --sign "$SIGN_ID" "$CLI_OFFLINE_SRC"
fi

cp -R "$APP_SRC" "$STAGE_APP/Applications/"
cp -R "$COMP_SRC" "$STAGE_AU/Library/Audio/Plug-Ins/Components/"
cp -R "$VST3_SRC" "$STAGE_VST3/Library/Audio/Plug-Ins/VST3/"
cp "$CLI_LIVE_SRC" "$CLI_OFFLINE_SRC" "$STAGE_CLI/usr/local/bin/"

echo "Building Universal component packages (version ${VT_VERSION})..."
pkgbuild --analyze --root "$STAGE_APP" "$WORK_DIR/app_components.plist"
/usr/libexec/PlistBuddy -c "Set :0:BundleIsRelocatable false" "$WORK_DIR/app_components.plist" 2>/dev/null || true
pkgbuild --root "$STAGE_APP" \
    --component-plist "$WORK_DIR/app_components.plist" \
    --ownership recommended \
    --identifier "com.clintburgos.voice-transducer.app" \
    --version "$VT_VERSION" \
    --install-location "/" \
    "$WORK_DIR/app.pkg"

pkgbuild --analyze --root "$STAGE_AU" "$WORK_DIR/au_components.plist"
/usr/libexec/PlistBuddy -c "Set :0:BundleIsRelocatable false" "$WORK_DIR/au_components.plist" 2>/dev/null || true
pkgbuild --root "$STAGE_AU" \
    --component-plist "$WORK_DIR/au_components.plist" \
    --ownership recommended \
    --identifier "com.clintburgos.voice-transducer.au" \
    --version "$VT_VERSION" \
    --install-location "/" \
    "$WORK_DIR/au.pkg"

pkgbuild --analyze --root "$STAGE_VST3" "$WORK_DIR/vst3_components.plist"
/usr/libexec/PlistBuddy -c "Set :0:BundleIsRelocatable false" "$WORK_DIR/vst3_components.plist" 2>/dev/null || true
pkgbuild --root "$STAGE_VST3" \
    --component-plist "$WORK_DIR/vst3_components.plist" \
    --ownership recommended \
    --identifier "com.clintburgos.voice-transducer.vst3" \
    --version "$VT_VERSION" \
    --install-location "/" \
    "$WORK_DIR/vst3.pkg"

pkgbuild --root "$STAGE_CLI" \
    --ownership recommended \
    --identifier "com.clintburgos.voice-transducer.cli" \
    --version "$VT_VERSION" \
    --install-location "/" \
    "$WORK_DIR/cli.pkg"

PKG_OUT="$OUT_DIR/VoiceTransducer-${VT_VERSION}-macos-universal.pkg"
productbuild \
    --package "$WORK_DIR/app.pkg" \
    --package "$WORK_DIR/au.pkg" \
    --package "$WORK_DIR/vst3.pkg" \
    --package "$WORK_DIR/cli.pkg" \
    "$PKG_OUT"

echo "Built Universal installer package: $PKG_OUT"

cp -R "$APP_SRC" "$DMG_STAGE/"
cp -R "$VST3_SRC" "$DMG_STAGE/Audio Plugins (VST3 & AU)/"
cp -R "$COMP_SRC" "$DMG_STAGE/Audio Plugins (VST3 & AU)/"
cp "$CLI_LIVE_SRC" "$CLI_OFFLINE_SRC" "$DMG_STAGE/CLI Tools/"
ln -s /Applications "$DMG_STAGE/Applications"
cp "$ROOT_DIR/README.md" "$ROOT_DIR/LICENSE" "$DMG_STAGE/"

cat > "$DMG_STAGE/First-Time Open (Clear Quarantine).command" << 'EOF'
#!/usr/bin/env bash
set -euo pipefail
echo "Clearing macOS quarantine flags on VoiceTransducer bundles..."
for p in \
    "/Applications/VoiceTransducer.app" \
    "$HOME/Library/Audio/Plug-Ins/Components/VoiceTransducer.component" \
    "/Library/Audio/Plug-Ins/Components/VoiceTransducer.component" \
    "$HOME/Library/Audio/Plug-Ins/VST3/VoiceTransducer.vst3" \
    "/Library/Audio/Plug-Ins/VST3/VoiceTransducer.vst3" \
    "/usr/local/bin/voice-transducer" \
    "/usr/local/bin/vt-offline"; do
    if [[ -e "$p" ]]; then
        xattr -dr com.apple.quarantine "$p" 2>/dev/null || true
        echo "  Cleared: $p"
    fi
done
echo "Done. You can now launch VoiceTransducer.app or rescan plugins in your DAW."
EOF
chmod +x "$DMG_STAGE/First-Time Open (Clear Quarantine).command"

DMG_OUT="$OUT_DIR/VoiceTransducer-${VT_VERSION}-macos-universal.dmg"
rm -f "$DMG_OUT"
hdiutil create -volname "VoiceTransducer ${VT_VERSION}" \
    -srcfolder "$DMG_STAGE" \
    -ov -format UDZO \
    "$DMG_OUT"

echo "Built Universal disk image: $DMG_OUT"
echo "Note: For Classroom Lock MDM deployment, set com.clintburgos.voice-transducer ClassroomLock = true (bool)."
