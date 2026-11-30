NGHM Virtual Display - Windows ホスト

中身（zip を展開したフォルダのまま使う。インストール不要）
  qvd-host.exe      本体
  run.bat           起動用（旧方式。毎回 Quest アプリも入れ直す）
  NGHMVirtualDisplay.apk  Quest アプリ
  platform-tools\   adb（Google の Android SDK Platform-Tools から adb.exe と DLL だけ同梱。
                    ライセンスは platform-tools\NOTICE.txt）。別途 adb を入れる必要はありません
  THIRD_PARTY_NOTICES.txt  同梱している第三者ソフトのライセンス

使い方
  1. qvd-host.exe をダブルクリック -> タスクトレイに常駐（ウィンドウは出ません）
  2. Quest を USB で接続（初回は Quest 側で「USB デバッグを許可」）
     -> 自動で adb reverse、Quest アプリのインストール/更新、起動まで行います
  3. トレイアイコンを右クリック: 状態、ダッシュボード、正面に戻す、表示/音声の切替、
     Windows の起動時に起動、ログ、終了（終了時にミュート・画面消灯・仮想ディスプレイを元に戻します）
  （run.bat は旧方式。ログをコンソールで見たいときは qvd-host.exe --console）

表示モード
  ミラーリング     ドライバ不要。メインモニターを Quest に表示し、Quest に映ったのを確認してから PC の画面を黒くする
                   （黒い窓をかぶせているだけで、画面キャプチャからは除外。アプリを閉じれば消える）
                   Parsec Virtual Display Driver があれば、設定パネルの「＋」で拡張ディスプレイも足せる
                   （初期状態: ミラー画面を手元の低い位置、拡張ディスプレイ1枚をその上）
  拡張ディスプレイ 次のどちらかで使える
                   - HDMI / USB-C のダミーディスプレイプラグ（ヘッドレス・ディスプレイエミュレーター）を挿す
                     ドライバ不要・管理者権限不要。メイン以外のモニター1台 = Quest の画面1枚（最大4、左から順）
                     解像度は設定パネルで変更可（プラグが対応する範囲）。抜き差しは5秒以内に自動で反映
                     ※ 本物の外部モニターをつないでいる場合は、それも Quest の画面になる
                   - Parsec Virtual Display Driver（インストールに管理者権限が必要）
                   どちらもなければ自動でミラーリングになる

うまく動かないとき
  このフォルダの qvd-host.log をそのまま送ってください（どこで失敗したかが全部書いてあります）。

注意
  - 署名なしの exe なので、初回は SmartScreen の警告が出ることがあります（「詳細情報」→「実行」）。
  - adb が Quest を認識しない場合、Windows に Quest の ADB ドライバが必要なことがあります。
  - 会社の PC で使う場合は、社内のルール（ソフトの持ち込み、画面を外部機器に映すこと）を確認してください。
