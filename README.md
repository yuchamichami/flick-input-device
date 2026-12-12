# Flick Kana

ESP32-S3と720×720のタッチ液晶を使った、PC向けのフリック入力端末です。かなの編集と日本語変換は端末内で処理します。たとえば「がっこう」と打って「学校」を選び、続けて「です」と入力できます。

**試作機を持っている方**は、PC版Chromeで[USB体験ページ](https://yuchamichami.github.io/flick-kana/)を開き、「USBで接続」から「Flick Kana USB」を選んでください。ページ内で試すだけなら受信アプリは不要です。

[試作機の使い方](docs/usage.md) · [ビルドとテスト](docs/build.md) · [ブラウザ版のソース](https://github.com/yuchamichami/flick-kana)

![かなと変換候補、英字、数字、タッチパッドの画面例](docs/overview.png)

## PCとの接続

- **macOS**　受信アプリ「Flick Input」がUSBまたはBLEで入力中の文を受け取ります。ほかのアプリへの入力と、カーソル付近の本文を端末に表示する機能には、アクセシビリティの許可が必要です。
- **Windows・Linux**　[試験用の受信プログラム](host/receiver/README.md)は確定した文字列を扱います。両OSとも実機での入力は未検証です。

## 既知の問題

開発中の試作版です。Macへの反映が1文字目で止まる、入力が遅れる、PCのキーボードで編集した本文が端末に戻らないことがあります。端末では入力時に画面左上がちらつくことがあります。2本指スクロールも安定していません。

## コードの読み方

| 処理 | 主なファイル |
| --- | --- |
| タッチ検出とフリック判定 | [タッチ入力](main/touch_input.c)・[方向判定](main/flick.c) |
| かなの編集と変換 | [編集](main/composer.c)・[単語辞書](main/device_dict.c)・[連文節変換](main/phrase.c)・[予測](main/mobile_predictions.c) |
| 本文と候補の表示 | [画面描画](main/display.c)・[候補欄](main/candidate_strip.c) |
| 端末とPCの通信 | [USB](main/usb_hid.c)・[BLE](main/ble_hid.c)・[Mac側の受信](host/macos/candidate_hid.c) |
| Macの入力欄との同期 | [入力の反映](host/macos/live_input.m)・[カーソル周辺の取得](host/macos/editor_context.m) |

## 辞書とフォント

変換には[Mozcの辞書](host/macos/prediction-data/NOTICE.txt)、入力予測には[田中コーパスの公開例文](https://www.edrdg.org/wiki/Tanaka_Corpus.html)、画面表示には[Noto Sans JP](vendor/NotoSansJP-OFL.txt)を使っています。独自コードのライセンスは未設定です。
