Quest Virtual Display - Windows ホスト

必要なもの（すべてこのフォルダに置く）
  qvd-host.exe      本体（インストール不要）
  run.bat           起動用（毎回 Quest アプリも入れ直す）
  QuestVirtualDisplay.apk  Quest アプリ
  platform-tools\   Android SDK Platform-Tools（zip を展開するだけ。インストール不要）
                    https://developer.android.com/tools/releases/platform-tools

使い方
  1. Quest を USB で接続（Quest 側で「USB デバッグを許可」）
  2. run.bat をダブルクリック
     -> adb reverse、Quest アプリ起動、ダッシュボード (http://127.0.0.1:47801) を開き、ホストを起動
  3. 終了は このウィンドウで Ctrl+C（ミュート・画面消灯・仮想ディスプレイを元に戻してから終了）

表示モード
  ミラーリング     ドライバ不要。メインモニターを Quest に表示し、Quest に映ったのを確認してから PC の画面を黒くする
                   （黒い窓をかぶせているだけで、画面キャプチャからは除外。アプリを閉じれば消える）
  拡張ディスプレイ Parsec Virtual Display Driver が必要（インストールに管理者権限が必要）
                   入っていなければ自動でミラーリングになる

うまく動かないとき
  このフォルダの qvd-host.log をそのまま送ってください（どこで失敗したかが全部書いてあります）。

注意
  - 署名なしの exe なので、初回は SmartScreen の警告が出ることがあります（「詳細情報」→「実行」）。
  - adb が Quest を認識しない場合、Windows に Quest の ADB ドライバが必要なことがあります。
  - 会社の PC で使う場合は、社内のルール（ソフトの持ち込み、画面を外部機器に映すこと）を確認してください。
