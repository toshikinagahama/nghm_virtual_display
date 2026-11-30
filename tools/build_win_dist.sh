#!/bin/sh
# Builds host-win/dist/NGHMVirtualDisplay-win.zip: the Windows host, the Quest APK and adb, so nothing has to be
# installed on the PC. adb comes from Google's Android SDK Platform-Tools for Windows (downloaded once and cached
# in host-win/build/; delete that zip to fetch the latest again).
set -e
cd "$(dirname "$0")/.."
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"

(cd quest-client && ./gradlew -q assembleDebug)
host-win/build_mingw.sh

PT_ZIP=host-win/build/platform-tools-windows.zip
if [ ! -f "$PT_ZIP" ]; then
    echo "downloading Android SDK Platform-Tools for Windows..."
    curl -sSfL -o "$PT_ZIP" https://dl.google.com/android/repository/platform-tools-latest-windows.zip
fi

DIST=host-win/dist
rm -rf "$DIST/platform-tools"
mkdir -p "$DIST/platform-tools"
# adb needs its two DLLs next to it; NOTICE.txt carries the licences.
unzip -q -j -o "$PT_ZIP" platform-tools/adb.exe platform-tools/AdbWinApi.dll platform-tools/AdbWinUsbApi.dll \
    platform-tools/NOTICE.txt platform-tools/source.properties -d "$DIST/platform-tools"
cp host-win/build/qvd-host.exe "$DIST/qvd-host.exe"
cp THIRD_PARTY_NOTICES.txt "$DIST/THIRD_PARTY_NOTICES.txt"
cp quest-client/app/build/outputs/apk/debug/app-debug.apk "$DIST/NGHMVirtualDisplay.apk"

rm -f "$DIST/NGHMVirtualDisplay-win.zip"
(cd "$DIST" && zip -q -r NGHMVirtualDisplay-win.zip qvd-host.exe run.bat README.txt THIRD_PARTY_NOTICES.txt NGHMVirtualDisplay.apk platform-tools)
echo "built: $DIST/NGHMVirtualDisplay-win.zip ($(grep Pkg.Revision "$DIST/platform-tools/source.properties"))"
