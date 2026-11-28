#!/bin/sh
# Build everything, install the Quest app over USB and start the Mac host.
set -e
cd "$(dirname "$0")/.."
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
ADB="${ADB:-$HOME/Library/Android/sdk/platform-tools/adb}"

(cd host-mac && swift build -c release)
(cd quest-client && ./gradlew -q assembleDebug)

"$ADB" wait-for-device
"$ADB" install -r quest-client/app/build/outputs/apk/debug/app-debug.apk
"$ADB" reverse tcp:47800 tcp:47800
"$ADB" shell am start -n dev.hama.qvd/android.app.NativeActivity
echo "dashboard: http://127.0.0.1:47801"
exec host-mac/.build/release/qvd-host
