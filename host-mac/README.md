# Mac ホスト

```sh
swift build -c release
.build/release/qvd-host            # 設定は ~/Library/Application Support/QuestVirtualDisplay/config.json
adb reverse tcp:47800 tcp:47800    # Quest をUSB接続した状態で
open http://127.0.0.1:47801        # ダッシュボード（設定・負荷モニタ）
```

- 初回は「画面収録」の許可が要る（実行したターミナルアプリに付与）。
- `--displays 2 --res 3840x2160` でその回だけ上書き（保存しない）。
- `--dump DIR --duration 10` でQuestなしにエンコード結果を確認できる（`ffplay DIR/display0.h265`）。
