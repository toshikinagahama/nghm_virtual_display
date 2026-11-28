# Quest クライアント

ネイティブ OpenXR (C++ / NDK)。Unity不使用。

```sh
export JAVA_HOME="/Applications/Android Studio.app/Contents/jbr/Contents/Home"
./gradlew assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb reverse tcp:47800 tcp:47800
adb logcat -s QVD      # ログ
```

Quest 側は「提供元不明」に表示される。開発者モード（Meta Horizon アプリで有効化）が必要。

| ファイル | 役割 |
|---|---|
| `main.cpp` | OpenXR セッション、合成レイヤ（平面/湾曲）、パススルー、センサー収集 |
| `decoder.cpp` | AMediaCodec 非同期デコード → Android Surface Swapchain |
| `net.cpp` | ホストへの TCP 接続（自動再接続） |
| `json.h` | 制御メッセージ用の最小 JSON パーサ |
