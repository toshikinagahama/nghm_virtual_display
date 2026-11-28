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
