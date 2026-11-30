#!/bin/sh
# Builds host-mac/dist/Quest Virtual Display.app (menu bar app with adb and the Quest APK inside).
set -e
cd "$(dirname "$0")/.."
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"

(cd quest-client && ./gradlew -q assembleDebug)
(cd host-mac && swift build -c release)

APP="host-mac/dist/Quest Virtual Display.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp host-mac/packaging/Info.plist "$APP/Contents/"
cp host-mac/.build/release/qvd-host "$APP/Contents/MacOS/QuestVirtualDisplay"
# Drop debug symbols: they carry absolute paths of the build machine.
strip -S -x "$APP/Contents/MacOS/QuestVirtualDisplay"
cp "$SDK/platform-tools/adb" "$APP/Contents/Resources/adb"
cp quest-client/app/build/outputs/apk/debug/app-debug.apk "$APP/Contents/Resources/QuestVirtualDisplay.apk"

# Icon
TMP=$(mktemp -d)
swiftc -O host-mac/packaging/make_icon.swift -o "$TMP/make_icon" 2>/dev/null
"$TMP/make_icon" "$TMP/icon.png"
mkdir "$TMP/AppIcon.iconset"
for s in 16 32 128 256 512; do
    sips -z $s $s "$TMP/icon.png" --out "$TMP/AppIcon.iconset/icon_${s}x${s}.png" >/dev/null
    sips -z $((s*2)) $((s*2)) "$TMP/icon.png" --out "$TMP/AppIcon.iconset/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$TMP/AppIcon.iconset" -o "$APP/Contents/Resources/AppIcon.icns"
rm -rf "$TMP"

# Ad-hoc signature (personal use). Screen Recording permission is tied to it: after a rebuild macOS
# may ask again.
codesign --force --deep --sign - "$APP"
echo "built: $APP"

# Release zip (no AppleDouble ._ files).
rm -f host-mac/dist/QuestVirtualDisplay-mac.zip
ditto -c -k --norsrc --noextattr --keepParent "$APP" host-mac/dist/QuestVirtualDisplay-mac.zip
echo "built: host-mac/dist/QuestVirtualDisplay-mac.zip"
