#!/usr/bin/env bash
# Builds Universal macOS .pkg installer (App + AU + VST3) and .dmg with First-Time Open quarantine helper.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
OUT_DIR="${1:-$ROOT_DIR/dist}"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="1.0.0"; fi

APP_SRC="$OUT_DIR/VoiceTransducer.app"
COMP_SRC="$OUT_DIR/VoiceTransducer.component"
VST3_SRC="$OUT_DIR/VoiceTransducer.vst3"
WORK_DIR="$ROOT_DIR/build/pkg"
STAGE_APP="$WORK_DIR/root_app"
STAGE_AU="$WORK_DIR/root_au"
STAGE_VST3="$WORK_DIR/root_vst3"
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
    "$STAGE_APP/Applications" \
    "$STAGE_AU/Library/Audio/Plug-Ins/Components" \
    "$STAGE_VST3/Library/Audio/Plug-Ins/VST3" \
    "$DMG_STAGE" \
    "$OUT_DIR"

cp -R "$APP_SRC" "$STAGE_APP/Applications/"
cp -R "$COMP_SRC" "$STAGE_AU/Library/Audio/Plug-Ins/Components/"
cp -R "$VST3_SRC" "$STAGE_VST3/Library/Audio/Plug-Ins/VST3/"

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

PKG_OUT="$OUT_DIR/VoiceTransducer-${VT_VERSION}-macos-universal.pkg"
productbuild \
    --package "$WORK_DIR/app.pkg" \
    --package "$WORK_DIR/au.pkg" \
    --package "$WORK_DIR/vst3.pkg" \
    "$PKG_OUT"

echo "Built Universal installer package: $PKG_OUT"

cp -R "$APP_SRC" "$DMG_STAGE/"
cp -R "$COMP_SRC" "$DMG_STAGE/"
cp -R "$VST3_SRC" "$DMG_STAGE/"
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
    "/Library/Audio/Plug-Ins/VST3/VoiceTransducer.vst3"; do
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
