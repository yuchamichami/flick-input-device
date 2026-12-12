# ビルドとテスト

ブラウザ版は別リポジトリです。次のコマンドで、この版に対応したブラウザ版も一緒に取得します。

```sh
git clone --recurse-submodules https://github.com/yuchamichami/flick-input-device.git
cd flick-input-device
```

すでに取得した場合は `git submodule update --init --recursive` を実行してください。以下のコマンドはリポジトリのルートから実行します。

## Macで受信アプリを作る

Xcodeのコマンドラインツールを使います。ビルド時に自己テストが走ります。

```sh
sh host/macos/build.sh
open "host/macos/Flick Input.app"
```

起動後の操作やアクセシビリティの設定は[試作機の使い方](usage.md)を参照してください。署名の変更でmacOSが再許可を求めることがあります。開発用の署名を使う場合は `FLICK_SIGN_IDENTITY` に署名IDを指定します。

## ESP32-S3のファームウェアを作る

この試作機は16 MiBのフラッシュ、Octal PSRAM、720×720のRGB液晶を使っています。[ピン割り当て](../main/board_pins.h)と[フラッシュの区画表](../partitions.csv)は専用基板に合わせてあります。基板の製造データは含みません。

ESP-IDF 5.5.2の環境を有効にしたターミナルで実行します。液晶の初期化テーブルとキーボードの描画データは生成済みです。

```sh
idf.py build
```

これで作られるアプリ本体は `build/flick_kana_usb.bin` です。変換に使う辞書は別途生成します。

## 辞書を生成する

別のターミナルで実行します。Python 3.13で確認しました。Mozcの辞書と田中コーパスの例文をダウンロードするため、インターネット接続が必要です。

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install Pillow==13.0.0 fugashi==1.5.2 ipadic==1.0.0
mkdir -p build/phrase-sources
python tools/build_prediction_dictionary.py
python tools/build_device_dictionary.py
python tools/build_phrase_pack.py
curl -fL https://www.edrdg.org/pub/Nihongo/examples_pd.gz -o build/phrase-sources/examples_pd.gz
python tools/build_mobile_predictions.py
```

単語辞書の `device-dictionary.bin`、連文節辞書とフォントの `phrase-pack.bin`、予測索引の `mobile-predictions.bin` が `build/` にできます。

## 実機なしでテストする

辞書生成に使ったターミナルで実行します。MacのコマンドラインツールとNode.jsが必要です。

```sh
python tests/verify.py
node tests/web_test.mjs
node tests/web_session_test.mjs
```

入力・変換・削除、通信の再送、入力欄の移動などを模擬します。実機の表示や各アプリの応答時間は測定しません。

## 既存の試作機を更新する場合

[更新ツール](../tools/install_local_input.py)は同じ区画表が書き込まれた試作機用です。対象のUSBシリアル番号を12桁の16進数で環境変数 `FLICK_DEVICE_SERIAL` に設定し、ESP-IDFのPythonで実行します。シリアル番号、容量、区画表、既存の辞書データを照合します。更新で端末が再起動し、未送信の下書きは消えます。
