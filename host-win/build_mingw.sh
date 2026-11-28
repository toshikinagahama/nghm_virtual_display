#!/bin/sh
# Cross-builds host-win/build/qvd-host.exe on macOS/Linux with MinGW-w64 (brew install mingw-w64).
# The exe is static: copy it to any Windows 10 (2004+) / 11 PC and run it, no installs needed.
set -e
cd "$(dirname "$0")"
mkdir -p build/gen
python3 ../tools/embed_html.py ../shared/dashboard.html build/gen/dashboard_html.h
x86_64-w64-mingw32-windres res/app.rc -O coff -o build/gen/app_res.o
x86_64-w64-mingw32-g++ -std=c++20 -O2 -Wall -Wno-unknown-pragmas -Wno-missing-field-initializers \
    -D_USE_MATH_DEFINES -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    -I../protocol -I../shared -Ibuild/gen \
    src/*.cpp build/gen/app_res.o -o build/qvd-host.exe \
    -mwindows -static -static-libgcc -static-libstdc++ \
    -ld3d11 -ldxgi -lmfplat -lmfuuid -lmf -lstrmiids -lole32 -loleaut32 -luuid -lksuser \
    -lws2_32 -lsetupapi -luser32 -lgdi32 -lshell32 -lwinmm
ls -la build/qvd-host.exe
