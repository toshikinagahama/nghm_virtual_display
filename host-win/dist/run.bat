@echo off
rem Quest Virtual Display - Windows
rem Run from the unzipped folder: qvd-host.exe and platform-tools\adb.exe (bundled) sit next to this file.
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
