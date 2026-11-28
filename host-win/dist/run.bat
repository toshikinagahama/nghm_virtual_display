@echo off
rem Quest Virtual Display - Windows
rem Put this file, qvd-host.exe and the "platform-tools" folder (Android SDK Platform-Tools zip, no install
rem needed: https://developer.android.com/tools/releases/platform-tools) in the same folder.
cd /d "%~dp0"
set ADB=platform-tools\adb.exe
if not exist "%ADB%" set ADB=adb
"%ADB%" wait-for-device
rem Keep the Quest app in step with this host (fast when nothing changed).
if exist QuestVirtualDisplay.apk "%ADB%" install -r QuestVirtualDisplay.apk
"%ADB%" reverse tcp:47800 tcp:47800
"%ADB%" shell am start -n dev.hama.qvd/android.app.NativeActivity
start "" http://127.0.0.1:47801
qvd-host.exe %*
