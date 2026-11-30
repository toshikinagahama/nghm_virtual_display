# NGHM Virtual Display

PC（Mac / Windows）の画面を、USB 有線で Meta Quest 3 の中に大きく並べて表示するアプリ。

- **ミラーリング**: PC のメイン画面をそのまま Quest に映し、PC 側の画面は消灯する。
- **拡張ディスプレイ**: PC に仮想ディスプレイを作り、最大 4 枚を Quest の中に並べる。ミラーリングと組み合わせることもできる（Quest に映した PC の画面の上に拡張ディスプレイを足す、など）。
- 画面ごとに解像度（1080p〜4K・ウルトラワイド・縦）、平面 / 湾曲、大きさ、曲がり具合を変えられる。
- PC の音を Quest から鳴らせる。
- コントローラーでも手（ハンドトラッキング）でも操作できる。

個人で作っているアプリです。動作確認は Mac（Apple Silicon）+ Quest 3 で行っています。Windows 版は実機での確認がまだ十分ではありません。

- 設計: [docs/DESIGN.md](docs/DESIGN.md)
- プロトコル: [protocol/PROTOCOL.md](protocol/PROTOCOL.md)

## ダウンロード

[Releases](../../releases) から使う OS のファイルを取ってくる。

| ファイル | 中身 |
|---|---|
| `NGHMVirtualDisplay-mac.zip` | Mac のメニューバーアプリ（adb と Quest アプリを同梱） |
| `NGHMVirtualDisplay-win.zip` | Windows のタスクトレイアプリ（adb と Quest アプリを同梱） |

どちらも、PC に adb や Android の開発ツールを別に入れる必要はありません。

## 準備（Quest）

Quest アプリはストア経由ではなく USB で入れる（PC 側のアプリが自動で入れる）ので、最初に一度だけ次の準備が要る。

1. Quest を開発者モードにする（スマホの Meta Horizon アプリ → デバイス → 開発者モード）。
2. Quest を USB で PC につなぎ、Quest の中に出る「USB デバッグを許可しますか？」で許可する（「このコンピューターから常に許可」にチェック）。

## 使い方（Mac）

動作環境: macOS 14 以降。

1. `NGHMVirtualDisplay-mac.zip` を展開して、中の `NGHM Virtual Display.app` をアプリケーションフォルダに移す。
2. 開く。開発元が未確認のアプリなので、初回は右クリック →「開く」で開く（それでも開けないときは、システム設定 → プライバシーとセキュリティ の下の「このまま開く」）。
3. メニューバーにアイコンが出る。初回は「画面収録」の許可を求められるので、システム設定で許可してからメニューの「画面収録を許可してから再起動」を押す。
4. Quest を USB でつなぐ。Quest アプリのインストール（更新）・起動・接続まで自動で行う。

メニューバーからは、表示モード（拡張 / ミラーリング）、音声の出力先（Mac / Quest）、ログイン時に起動、を切り替えられる。設定と負荷（フレームレート・遅延・帯域など）は http://127.0.0.1:47801 のダッシュボードで見られる。

設定は `~/Library/Application Support/NGHMVirtualDisplay/config.json` に保存される。

## 使い方（Windows）

動作環境: Windows 10（2004 以降）/ 11。

1. `NGHMVirtualDisplay-win.zip` を展開する（フォルダの中身はそのままにしておく）。
2. `qvd-host.exe` をダブルクリック。署名のない exe なので、SmartScreen の警告が出たら「詳細情報」→「実行」。
3. タスクトレイにアイコンが出る。Quest を USB でつなぐと、Quest アプリのインストール（更新）・起動・接続まで自動で行う。

拡張ディスプレイを使うには、次のどちらかが必要（どちらもなければミラーリングだけ使える）。

- [Parsec Virtual Display Driver](https://github.com/nomi-san/parsec-vdd)（インストールに管理者権限が必要）。ミラーリング中に「＋」で拡張ディスプレイを足す場合もこれが必要。
- HDMI / USB-C のダミーディスプレイプラグ。つないだモニター 1 台が Quest の画面 1 枚になる。

PC が Quest を認識しない場合は、Windows に Quest の ADB ドライバが要ることがある。うまく動かないときは、exe と同じフォルダにできる `qvd-host.log` を見ると、どこで失敗したかが分かる。詳しくは [host-win/README.md](host-win/README.md)。

## 表示モード

| モード | 内容 |
|---|---|
| ミラーリング（標準） | PC のメイン画面をそのまま Quest に表示する。Quest に接続している間は PC の画面を消灯する（Mac は全画面を黒にして内蔵画面のバックライトも 0、Windows はキャプチャに映らない黒い窓をかぶせる）。Quest を外すかアプリを終了すると元に戻る。設定パネルの「＋」で拡張ディスプレイも足せる |
| 拡張ディスプレイ | 仮想ディスプレイを 1〜4 枚作って Quest に表示する |

初期状態は「ミラーリング + 拡張ディスプレイ 1 枚」。Quest に映した PC の画面を手元の低い位置に、拡張ディスプレイをその上に置く。

切り替えは VR の設定パネルの「表示」、メニューバー / タスクトレイ、ダッシュボードのどれからでもできる。

## VR の中での操作

画面の上に、左から「光線」「設定」「電池」「姿勢」のボタンが並ぶ（いちばん上の画面の上に出る）。

### コントローラー

| 操作 | 内容 |
|---|---|
| 画面の左上・右上の角（10cm 四方）を指してトリガーかグリップを長押し | 画面を掴んで移動。掴んだままスティックの上下で前後に動かす。下や左右の辺は反応しない |
| 「設定」ボタン / 左コントローラーの ≡ ボタン | 設定パネルを開閉 |
| スティック押し込み | 画面を正面に戻す |

### 手（ハンドトラッキング）

設定パネルの「手で操作」がオンのとき（標準でオン）、コントローラーを置くと自動で手の操作に切り替わる。

| 操作 | 内容 |
|---|---|
| 手から出る光線で画面の左上・右上の角を指し、親指と人差し指でつまむ | 画面を掴んで移動。つまんだまま手を前後に動かすと画面も前後 |
| ボタンや設定パネルを光線で指してつまむ | 押す |
| 設定パネルのボタンを人差し指で直接押す | 押す。手で開いた設定パネルは手の届く距離に出る。指先を 1cm ほど押し込むと反応し、2.5cm 引くと離した扱い |
| 左手の手のひらを上に向けてつまむ | 設定パネルを開閉 |
| キーボードを打つ姿勢（手の甲が上で、手が目より 40cm 以上下） | その手の光線とつまむ操作を止める（タイピング中に誤操作しないため） |

### 光線の表示

「光線」ボタンで切り替える。

- **OFF（標準）**: 光線を出すのは、いちばん上の画面の上半分を指したとき、ボタンや設定パネルを指したとき、画面を掴んでいる間、設定パネルを開いている間だけ。作業中の画面の上に光線がかぶらない。
- **ON**: 常に光線を出す（キーボードを打つ姿勢のときを除く）。

### 設定パネル

| 項目 | 内容 |
|---|---|
| 表示 | 拡張ディスプレイ / ミラーリング |
| 画面ごと | 名前を押して選ぶ。解像度、平面 / 湾曲、削除 |
| 大きさ・曲がり | 選んだ画面の幅（0.4〜4.0m）と曲がり具合（強い〜ほぼ平ら の 6 段階） |
| ＋ 画面を追加 | 最大 4 枚 |
| 音声 | PC のスピーカー / Quest |
| 手で操作 | オン / オフ（オフにすると手の追跡を止めて電池を節約） |
| 省電力 | Quest を 72Hz + 省電力の CPU/GPU 設定にする |
| センサー | 頭・コントローラー・手のデータを PC へ送る |
| 背景 | パススルー / 暗い部屋 |
| 画面を正面に戻す / 姿勢の基準をリセット | |

## 音声

設定パネルの「音声」を「Quest」にすると、PC の音が Quest から出て、PC 側の出力はミュートされる。PC に戻すとミュートも解除される。

## 姿勢表示

画面の上の「姿勢」に、頭の姿勢を表示する。

- **下向き角度**: ヘッドセットの傾き（約 1 秒で平滑化）。15° 未満 緑 / 15〜30° 黄 / 30° 以上 赤
- **首への負担（目安）**: Hansraj (2014) の頚椎荷重モデル（0°≈5kg, 15°≈12kg, 30°≈18kg, 45°≈22kg, 60°≈27kg）を補間
- **基準姿勢**: 起動後、頭が 1.5 秒ほぼ静止して正面（±20°）を向いたときの姿勢。設定パネルの「姿勢の基準をリセット」で取り直す（良い姿勢で座ってから押す）
- **頭が前に出た量 / 首の前傾**: 基準から頭が 3cm 以上前に出るか首が 5° 以上倒れると、アイコンに基準姿勢（灰色）と今の姿勢を重ねて「首 前傾 +○°」を表示する（10° / 20° で黄 / 赤）。首の付け根はヘッドセットの約 22cm 下・12cm 後ろと仮定

ヘッドセットだけでは「体ごと前傾」か「首だけ曲げている」かは区別できないので、目安として使う。ダッシュボードにも同じ値を表示する。

## ソースからビルド

必要なもの: Xcode（Swift 5.9 以降）、Android Studio（Android SDK・NDK・CMake）、Windows 版を作るなら `brew install mingw-w64`。

| コマンド | 内容 |
|---|---|
| `tools/run_mac.sh` | 開発用。ビルド → Quest にインストール → `adb reverse` → Quest アプリ起動 → Mac ホスト起動 まで全部やる |
| `tools/build_mac_app.sh` | `host-mac/dist/NGHM Virtual Display.app` と配布用の `NGHMVirtualDisplay-mac.zip` を作る（adb と Quest アプリを同梱、ad-hoc 署名） |
| `tools/build_win_dist.sh` | `host-win/dist/NGHMVirtualDisplay-win.zip` を作る（Mac からクロスビルド。Google の Android SDK Platform-Tools から adb を同梱） |

Quest なしでホストだけ試す: `host-mac/.build/debug/qvd-host` を起動して `python3 tools/fake_client.py`。

| ディレクトリ | 内容 |
|---|---|
| `host-mac/` | Mac ホスト（Swift。ScreenCaptureKit・VideoToolbox・CGVirtualDisplay） |
| `host-win/` | Windows ホスト（C++。DXGI Desktop Duplication・Media Foundation・WASAPI） |
| `quest-client/` | Quest 3 アプリ（C++ / OpenXR / NDK。AMediaCodec でハードウェアデコード） |
| `protocol/` | 共通プロトコル定義 |
| `shared/` | ダッシュボード（Mac / Windows 共通） |
| `tools/` | ビルド・テスト用スクリプト |

## 注意

- 署名なしの個人用アプリです。Mac は ad-hoc 署名、Quest アプリは Android のデバッグ鍵で署名しています。
- Meta、Meta Quest は Meta Platforms, Inc. の商標です。このアプリは Meta とは関係のない個人のプロジェクトです。
- 会社の PC で使う場合は、社内のルール（ソフトの持ち込み、画面を外部機器に映すこと）を確認してください。
- 同梱の adb は Google の [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools) です（ライセンスは各 zip 内の NOTICE）。

## ライセンス

[0BSD](LICENSE)（BSD Zero Clause License）。自由に使ってよく、著作権表示も不要です。

同梱・利用している第三者のもの:

- `quest-client/app/src/main/cpp/third_party/stb_truetype.h`: パブリックドメイン（または MIT）
- OpenXR Loader（Quest アプリに同梱）: Apache License 2.0
- adb（配布 zip に同梱）: Google の Android SDK Platform-Tools（ライセンスは zip 内の NOTICE）
- LLVM libc++（Quest アプリに同梱）: Apache License 2.0 with LLVM Exceptions

配布 zip には、これらのライセンスをまとめた [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) を入れている。
