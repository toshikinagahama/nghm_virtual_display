# Quest Virtual Display

PC (Mac / Windows) の拡張ディスプレイを最大4枚、USB有線で Meta Quest 3 に表示する自分用アプリ。

- 設計: [docs/DESIGN.md](docs/DESIGN.md)
- プロトコル: [protocol/PROTOCOL.md](protocol/PROTOCOL.md)

| ディレクトリ | 内容 |
|---|---|
| `host-mac/` | Mac ホスト (Swift) |
| `host-win/` | Windows ホスト (C++) |
| `quest-client/` | Quest 3 アプリ (C++ / OpenXR / NDK) |
| `protocol/` | 共通プロトコル定義 |

## 使い方 (Mac)

Quest を USB でつないで:

```sh
tools/run_mac.sh
```

ビルド → Quest にインストール → `adb reverse` → アプリ起動 → ホスト起動 まで全部やる。
設定と負荷は http://127.0.0.1:47801 で見る。

Quest なしでホストだけ試す: `host-mac/.build/debug/qvd-host` を起動して `python3 tools/fake_client.py`。

## VR内の操作（Touch コントローラー）

| 操作 | 内容 |
|---|---|
| 画面の端（外周5cm）を指してトリガー長押し | 画面を掴んで移動。掴んだままスティック上下で前後 |
| 画面のどこでもグリップ長押し | 同上 |
| 画面下の「設定」ボタン / 左の ≡ ボタン | 設定パネル（解像度・平面/湾曲・追加/削除・音声・背景） |
| スティック押し込み | 画面を正面に戻す |

### 手（ハンドトラッキング）

コントローラーを置くと自動で手の操作に切り替わる。

| 操作 | 内容 |
|---|---|
| 手から出る光線で画面の端を指し、親指と人差し指でつまむ | 画面を掴んで移動。つまんだまま手を前後に動かすと画面も前後 |
| 「設定」ボタンや設定パネルのボタンを指してつまむ | 押す |
| 左手の手のひらを上に向けてつまむ | 設定パネルを開閉 |

音声の出力先を「Quest」にすると、Mac の音はミュートされ Quest から出る（Mac に戻すとミュート解除）。
