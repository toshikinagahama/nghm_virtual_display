# Quest Virtual Display — 設計書

Meta Quest 3 に PC の「拡張ディスプレイ」を最大4枚、USB有線で表示する自分用アプリ。

## 要件

| # | 要件 | 方針 |
|---|------|------|
| R1 | USB有線前提（PCとQuestが別ネットワークでも動く） | `adb reverse tcp:PORT tcp:PORT`。Quest→`127.0.0.1:PORT`→PC |
| R2 | Windows / Mac 両対応 | ホストはOS別実装、プロトコルは共通 (`protocol/`) |
| R3 | 拡張ディスプレイ（ミラーではない） | OSに仮想ディスプレイを作らせる |
| R4 | 画面数 1〜4、負荷をモニタリング | ホスト内蔵Webダッシュボード（エンコード/デコード/帯域/CPU） |
| R5 | 60fps | 固定60fps目標、No B-frame、低遅延レート制御 |
| R6 | 自分用 | ストア配布しない。adbでサイドロード |
| R7 | 高解像度を選べる | 1080p / 1440p / 4K / ウルトラワイド等、画面ごとに選択 |
| R8 | 将来センサー（加速度・視線等） | Quest→PCへの汎用センサーチャネルを最初から用意 |
| R9 | 平面 / 湾曲を選べる | OpenXR quad layer / cylinder layer |
| R10 | 画面サイズを選べる | 幅[m]・距離[m]・湾曲半径を画面ごとに設定 |

## 全体構成

```
 ┌──────────── PC (Mac / Windows) ────────────┐          ┌──────────── Quest 3 ─────────────┐
 │ 仮想ディスプレイ x N (OSが拡張画面として認識) │          │  OpenXR ネイティブアプリ (C++)     │
 │        │ キャプチャ                          │          │                                   │
 │        ▼                                     │  USB     │  AMediaCodec (HEVC HWデコード)     │
 │ HWエンコーダ HEVC 60fps (画面ごと)           │  adb     │        │ 直接書き込み               │
 │        │                                     │ reverse  │        ▼                          │
 │        ▼                                     │  TCP     │  Android Surface Swapchain        │
 │ QVDプロトコル サーバ ◀──────────────────────────────────▶ │  → quad / cylinder 合成レイヤ     │
 │  (127.0.0.1:47800)                           │          │                                   │
 │        │                                     │          │  センサー収集 (頭/コントローラ/手/視線)│
 │ Webダッシュボード http://127.0.0.1:47801      │          │  統計 (デコード時間, fps, drop)    │
 │  ・画面数/解像度/形状/サイズ設定              │          └───────────────────────────────────┘
 │  ・負荷モニタ / センサー表示                  │
 └──────────────────────────────────────────────┘
```

### なぜこの構成か

- **Quest側はUnityではなくネイティブOpenXR (C++/NDK)**。
  デコーダ出力を `XR_KHR_android_surface_swapchain` で合成レイヤに直接流せるため、
  コピー0回・アプリ側の再サンプリング無しで、ランタイムのコンポジタが最終レンズ歪み補正と同時に描く。
  文字のくっきり感が一番良く、負荷も最小。湾曲は `XR_KHR_composition_layer_cylinder` で標準対応。
- **設定・モニタリングはPC側のWebダッシュボード**。Mac/Windowsで同じUIを使い回せる。
  VR内の操作UIは後回し（必要になったらQuest側に追加）。
- **1本のTCP接続に多重化**。USB上なので輻輳は小さく、adb reverse も1ポートで済む。

## Mac ホスト (`host-mac/`, Swift)

| 機能 | 実装 |
|------|------|
| 仮想ディスプレイ | `CGVirtualDisplay`（非公開API。DeskPad / BetterDisplay と同じ方式。macOS 14+） |
| キャプチャ | ScreenCaptureKit `SCStream`（画面収録権限が必要） |
| エンコード | VideoToolbox `VTCompressionSession` HEVC, RealTime, 低遅延RC, B-frame無し |
| 通信 | Network.framework `NWListener` |
| ダッシュボード | 自前の最小HTTP + Server-Sent Events |
| 負荷 | `host_processor_info`（CPU）, エンコード時間・ビットレート |

## Windows ホスト (`host-win/`, C++) — Phase 4

| 機能 | 実装 |
|------|------|
| 仮想ディスプレイ | IddCx ドライバ。自作は署名が面倒なので、署名済OSSの Virtual Display Driver (VirtualDrivers/Virtual-Display-Driver) を利用し、本アプリから設定 |
| キャプチャ | DXGI Desktop Duplication |
| エンコード | Media Foundation HEVC（NVENC/AMF/QSV のHW MFT） |
| 通信/ダッシュボード | Mac版と同じプロトコル・同じHTML |

## Quest クライアント (`quest-client/`, C++ / NDK / OpenXR)

- 画面ごとに `AMediaCodec` + Surface Swapchain（1枚ずつ独立デコーダ）
- レイヤ: `XrCompositionLayerQuad` か `XrCompositionLayerCylinderKHR`
- 背景: パススルー (`XR_FB_passthrough`) か暗い空間を選択
- センサー: `xrLocateSpace` + `XrSpaceVelocity`（頭の位置・速度・角速度）、コントローラ、
  ハンドトラッキング (`XR_EXT_hand_tracking`)、視線 (`XR_EXT_eye_gaze_interaction`)
- 統計: デコード時間、表示fps、ドロップ、受信ビットレートを1秒毎にホストへ

### センサーについての注意

- **Quest 3 本体にはアイトラッキング用カメラが無い**（Quest Pro にはある）。
  そのため視線は「対応端末なら送る」作りにし、Quest 3 では頭の向きを代用にできるようにする。
- 生の加速度センサー値はOpenXRでは取れない。`XrSpaceVelocity` の速度を微分して加速度を算出する。
- センサーは「種類ID + タイムスタンプ + float配列」の汎用形式で送るので、後から種類を足してもプロトコル変更不要。

## プロトコル (`protocol/PROTOCOL.md`)

詳細は別ファイル。リトルエンディアン、1メッセージ = 8バイトヘッダ + ペイロード。

## 実測（2026-11-28, Apple M5 + Quest 3, USB）

テストパターン（全画面が常に60fpsで動く最悪ケース）。`POST /api/testpattern {"on":true}` で再現できる。

| 構成 | fps | 遅延 平均/最大 | エンコード | Questデコード | Mac CPU |
|------|-----|---------------|-----------|--------------|---------|
| 1440p ×1（実画面） | 54–60 | 16 / 26 ms | 8 ms | 5 ms | 18% |
| 1440p ×2 | 60 | 17 / 30 ms | 11 ms | 5 ms | 23% |
| 1440p ×3 | 50 | 25 / 28 ms | 19 ms | 5 ms | 23% |
| 1440p ×4 | 37 | 32 / 34 ms | 25 ms | 5 ms | 19% |
| 1080p ×4 | 60 | 20 / 86 ms | 13 ms | 4 ms | 36% |
| 4K ×1 | 54 | 26 / 27 ms | 16 ms | 9 ms | 16% |

- 上限は Mac のHWエンコーダ（M5は1基、約550 Mpx/s）。Quest のデコーダ・USB帯域には余裕がある。
- 実際の作業画面は大半が静止していて変化した画面だけエンコードされるので、4×1440p でも普段は60fps出る。
- 動画を流す画面が複数あるときは 1080p にするか枚数を減らす。

## 電力（2026-11-28, Quest 3, Mac の USB-C から給電しながら）

- 1800p ×1 で使用中、Mac の USB 給電が消費をわずかに上回り、電池は充電され続ける（+100〜350 mA）。USB 接続中に電池切れの心配はない。
- 背景の差（電池への正味の電流を60秒ずつ交互に2回計測）: パススルー +313 mA / 暗い部屋 +349 mA。
  パススルーの追加消費は約 36 mA（約 0.14 W）で小さい（頭の位置追跡のためカメラは元々動いている）。
- 省電力モード（72Hz + CPU/GPU を POWER_SAVINGS）: 約 111 mA（約 0.43 W）減。2回とも減る方向（52 / 171 mA、ばらつき大）。
- センサー送信（毎秒約450件）: 差は測定誤差以下。
- USB を外した状態の電池持ちは未計測（USB 接続中は給電されるため測れない）。

## 負荷の目安（設計時の見積もり）

| 構成 | 帯域目安 | 備考 |
|------|----------|------|
| 1440p60 x1 | 15–30 Mbps | |
| 1440p60 x4 | 60–120 Mbps | USB2でも理論上OK、adbの転送上限を要計測 |
| 4K60 x4 | 120–200 Mbps | QuestのHEVCデコーダ同時実行数・性能が限界になる可能性 |

Quest 3 のパネルは片目 2064x2208（約25PPD）。視野角に対して画面が大きくないと4Kは見分けられないので、
ダッシュボードで「実効PPD」を表示して解像度選びの参考にする。

## 開発フェーズ

1. **Mac ホスト単体**: 仮想ディスプレイ作成 → キャプチャ → HEVCエンコード → 統計表示（Questなしで検証）
2. **Quest クライアント**: OpenXR + 1画面デコード表示、adb reverse で疎通
3. **4画面 + 形状/サイズ + ダッシュボード設定**
4. **Windows ホスト**
5. **センサーストリーム**（ダッシュボードでライブ表示、CSV保存）
