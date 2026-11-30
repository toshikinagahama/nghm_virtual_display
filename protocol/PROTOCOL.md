# QVD プロトコル v1

- トランスポート: TCP 1本。ホスト(PC)が `127.0.0.1:47800` で待受、Quest が `adb reverse tcp:47800 tcp:47800` 経由で接続。
- バイト順: リトルエンディアン。
- 制御系メッセージのペイロードは UTF-8 JSON（拡張しやすさ優先）。映像とセンサーはバイナリ。

## ヘッダ (8 bytes)

| offset | size | 名前 | 説明 |
|--------|------|------|------|
| 0 | 2 | magic | `0x5651` ("QV") |
| 2 | 1 | type | メッセージ種別 |
| 3 | 1 | channel | 画面ID (0–3)。画面に紐づかない場合 0 |
| 4 | 4 | length | ペイロード長 (bytes) |

## メッセージ種別

| type | 名前 | 方向 | ペイロード |
|------|------|------|-----------|
| 0x01 | HELLO | Q→H | JSON `Hello` |
| 0x02 | CONFIG | H→Q | JSON `Config`（全画面の構成。変更時に再送） |
| 0x03 | STATS | Q→H | JSON `ClientStats`（1秒毎） |
| 0x04 | PING | 双方向 | u64 送信側時刻[µs] |
| 0x05 | PONG | 双方向 | PINGのu64をそのまま返す |
| 0x06 | KEYFRAME_REQ | Q→H | なし（channelで画面指定） |
| 0x07 | LOG | Q→H | UTF-8 テキスト |
| 0x08 | RECENTER | H→Q | なし。画面を今の正面に置き直す（Quest側でもスティック押し込み・装着時に自動） |
| 0x09 | CONTROL | Q→H | JSON `{"op": ...}`。VR内の設定パネル・画面移動からの変更要求（下記） |
| 0x10 | VIDEO_CODEC | H→Q | Annex-B の VPS/SPS/PPS |
| 0x11 | VIDEO_FRAME | H→Q | `u64 captureTimeUs, u32 flags, Annex-B NAL...`（flags bit0 = keyframe） |
| 0x12 | FRAME_ACK | Q→H | `u64 captureTimeUs, u32 decodeUs`（表示した画面のフレーム毎。ホスト時計だけで遅延を計測できる） |
| 0x13 | AUDIO | H→Q | `u64 captureTimeUs` + 48 kHz ステレオ s16le インターリーブ PCM（音声出力先が Quest のときだけ） |
| 0x14 | CURSOR | H→Q | `i32 x, i32 y, u8 visible`（ホットスポット位置、ストリーム画素）。Quest が `cursorOverlay:true` を HELLO で名乗ったときだけ。ホストはポインタ抜きでキャプチャする |
| 0x15 | CURSOR_SHAPE | H→Q | `u16 w, h, hotX, hotY` + `w×h` の乗算済み RGBA（バイト順 R,G,B,A）。形かディスプレイが変わったとき |
| 0x20 | SENSOR | Q→H | `u16 count` + `count × Sample` |

### JSON: Hello

```json
{ "proto": 1, "device": "Quest 3", "maxDecoders": 4, "codecs": ["hevc","h264"],
  "refreshHz": 90, "eyeTracking": false, "handTracking": true }
```

### JSON: Config

```json
{ "background": "passthrough",
  "displays": [
    { "id": 0, "width": 2560, "height": 1440, "fps": 60, "codec": "hevc", "bitrateMbps": 30,
      "shape": "curved", "widthM": 1.2, "distanceM": 1.0, "radiusM": 1.0,
      "yawDeg": 0, "pitchDeg": 0, "heightM": 0 }
  ] }
```

- `shape`: `"flat"`（quadレイヤ）/ `"curved"`（cylinderレイヤ, `radiusM` が湾曲半径）
- 湾曲画面は中心が `distanceM` 先にあり、円筒の軸はユーザーの `distanceM - radiusM` 前（負なら後ろ）。`radiusM` は `distanceM × 0.55` 以上（ユーザーが円筒の内側にいるため）
- `widthM`: 画面の横幅[m]。高さはアスペクト比から自動
- `distanceM` / `yawDeg` / `pitchDeg` / `heightM`: ユーザー起点の配置。`yawDeg` は正で左、`pitchDeg` は正で上（OpenXRの右手系、+Y上、-Z前）
- `hiDPI`: Macのみ。UIを2倍で描画（文字は大きく、作業領域は半分）

### JSON: ClientStats

```json
{ "fps": 90.0, "displays": [ { "id": 0, "recvFps": 60.0, "decodeMs": 4.1, "latencyMs": 28.0,
  "dropped": 0, "recvMbps": 22.5, "queue": 1 } ], "cpuLevel": 2, "gpuLevel": 3, "batteryPct": 81 }
```

### SENSOR Sample

| size | 名前 |
|------|------|
| 2 | kind |
| 2 | n (float数) |
| 8 | timestampNs（Quest の XrTime） |
| 4×n | values (float32) |

| kind | 名前 | values |
|------|------|--------|
| 1 | HEAD_POSE | px py pz qx qy qz qw |
| 2 | HEAD_VELOCITY | vx vy vz wx wy wz（m/s, rad/s） |
| 3 | HEAD_ACCEL | ax ay az（速度の差分から算出, m/s²） |
| 4 | CONTROLLER_L_POSE | px py pz qx qy qz qw |
| 5 | CONTROLLER_R_POSE | 同上 |
| 6 | EYE_GAZE | px py pz qx qy qz qw（対応端末のみ。Quest 3は非対応） |
| 7 | HAND_L_JOINTS | 26関節 × (px py pz qx qy qz qw) |
| 8 | HAND_R_JOINTS | 同上 |

未知の kind は受信側で読み飛ばす（n で長さが分かる）。種類を追加してもバージョンアップ不要。

## CONTROL ops (Q→H)

ホストが設定を更新・保存し、CONFIG を全体に送り直す。

| op | フィールド | 内容 |
|----|-----------|------|
| `layout` | `id`, 他は任意: `yawDeg, pitchDeg, distanceM, radiusM, heightM, widthM` | 画面の配置・大きさ・湾曲（掴んで移動 / 設定パネル） |
| `resolution` | `id, width, height` | 解像度変更（その画面だけ作り直し） |
| `shape` | `id, shape` | `flat` / `curved` |
| `add` | — | 最後の画面の右隣に1枚追加（最大4）。ミラー中も可（2枚目以降は拡張ディスプレイ。Windows は Parsec VDD が必要） |
| `remove` | `id` | 削除（後ろの画面は作り直さず番号だけ詰める） |
| `audio` | `output` | `mac` / `quest` |
| `background` | `value` | `passthrough` / `dark` |
| `mode` | `value` | `extended`（仮想の拡張ディスプレイ）/ `mirror`（Macのメイン画面を映し、Macの画面は消灯） |
| `hands` | `value` (bool) | 手で操作（ハンドトラッキング） |
| `powersave` | `value` (bool) | 省電力（72Hz、CPU/GPU省電力レベル） |
| `sensors` | `value` (bool) | センサーをPCへ送信 |
