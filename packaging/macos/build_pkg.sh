#!/usr/bin/env bash
# Builds macOS .pkg installer (for managed classroom MDM rollout) and .dmg bundling VoiceTransducer.app + VoiceTransducer.component.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
OUT_DIR="${1:-$ROOT_DIR/dist}"
VT_VERSION="$(sed -n 's/^#define VT_VERSION_STRING "\([^"]*\)"/\1/p' "$ROOT_DIR/src/dsp/vt_c_api.h")"
if [[ -z "$VT_VERSION" ]]; then VT_VERSION="0.4.0"; fi

APP_SRC="$OUT_DIR/VoiceTransducer.app"
COMP_SRC="$OUT_DIR/VoiceTransducer.component"
WORK_DIR="$ROOT_DIR/build/pkg"
STAGE_APP="$WORK_DIR/root_app"
STAGE_AU="$WORK_DIR/root_au"
DMG_STAGE="$WORK_DIR/dmg"

if [[ ! -d "$APP_SRC" ]]; then
    "$ROOT_DIR/packaging/macos/build_app.sh" "$APP_SRC"
fi
if [[ ! -d "$COMP_SRC" ]]; then
    "$ROOT_DIR/packaging/macos/build_au.sh" "$COMP_SRC"
fi

rm -rf "$WORK_DIR"
mkdir -p "$STAGE_APP/Applications" "$STAGE_AU/Library/Audio/Plug-Ins/Components" "$DMG_STAGE" "$OUT_DIR"

cp -R "$APP_SRC" "$STAGE_APP/Applications/"
cp -R "$COMP_SRC" "$STAGE_AU/Library/Audio/Plug-Ins/Components/"

echo "Building component packages (version ${VT_VERSION})..."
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

PKG_OUT="$OUT_DIR/VoiceTransducer-${VT_VERSION}-macos-arm64.pkg"
productbuild \
    --package "$WORK_DIR/app.pkg" \
    --package "$WORK_DIR/au.pkg" \
    "$PKG_OUT"

echo "Built MDM-ready installer package: $PKG_OUT"

cp -R "$APP_SRC" "$DMG_STAGE/"
cp -R "$COMP_SRC" "$DMG_STAGE/"
ln -s /Applications "$DMG_STAGE/Applications"
cp "$ROOT_DIR/README.md" "$ROOT_DIR/LICENSE" "$DMG_STAGE/"

DMG_OUT="$OUT_DIR/VoiceTransducer-${VT_VERSION}-macos-arm64.dmg"
rm -f "$DMG_OUT"
hdiutil create -volname "VoiceTransducer ${VT_VERSION}" \
    -srcfolder "$DMG_STAGE" \
    -ov -format UDZO \
    "$DMG_OUT"

echo "Built disk image: $DMG_OUT"
echo "Note: For Classroom Lock MDM deployment, set com.clintburgos.voice-transducer ClassroomLock = true (bool)."
