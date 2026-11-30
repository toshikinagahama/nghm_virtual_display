# Windows ホスト

Mac ホストと同じプロトコル・同じダッシュボード（`shared/dashboard.html`）。

| ファイル | 役割 |
|---|---|
| `src/vdd.cpp` | Parsec Virtual Display Driver で拡張ディスプレイを追加/削除（1秒以内ごとに生存通知） |
| `src/capture.cpp` | DXGI Desktop Duplication。マウスカーソルは別途取得して合成 |
| `src/encoder.cpp` | Media Foundation のハードウェアエンコーダ（HEVC、無ければ H.264）。D3D11 で BGRA→NV12 |
| `src/audio.cpp` | WASAPI ループバックで PC の音を取得し 48 kHz ステレオ s16 で送信、PC 出力をミュート |
| `src/blank.cpp` | ミラー中に PC の画面を黒くする（キャプチャ除外の黒いウィンドウ） |
| `src/server.cpp` | Quest 用 TCP（127.0.0.1 のみ）とダッシュボードの HTTP/SSE |
| `src/main.cpp` | 設定・CONTROL・統計（Mac の App.swift に相当） |

## ビルド

Mac / Linux からクロスビルド（Windows に開発環境は不要）:

```sh
brew install mingw-w64
host-win/build_mingw.sh          # -> host-win/build/qvd-host.exe（静的リンク、単体で動く）
```

配布用 zip（exe・Quest アプリ・adb 同梱。PC に何も入れなくていい）:

```sh
tools/build_win_dist.sh          # -> host-win/dist/QuestVirtualDisplay-win.zip
```

adb は Google の Android SDK Platform-Tools（Windows 版）から `adb.exe`・`AdbWinApi.dll`・`AdbWinUsbApi.dll`・`NOTICE.txt` だけを入れる。初回にダウンロードして `host-win/build/platform-tools-windows.zip` にキャッシュ（消せば最新を取り直す）。

## 未検証（実機で確認が必要）

この実装は Windows 実機でまだ動かしていない。特に以下は実機の挙動次第:

- Parsec VDD の解像度設定（非対応の解像度は近いものに自動変更してログに一覧を出す）
- GPU ごとのハードウェアエンコーダの低遅延設定
- 出力ミュート中も WASAPI ループバックで音が取れるか（ドライバによっては取れない）
- `WDA_EXCLUDEFROMCAPTURE` の黒いウィンドウがキャプチャに映らないこと
