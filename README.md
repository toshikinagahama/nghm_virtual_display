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
