# 確定した日本語をPCで受け取る

下記のプログラムは端末で確定した文字列を、PCで選んでいる入力欄に挿入します。WindowsとLinuxに変換辞書をインストールする作業はありません。USBとBLEは同じ形式を使います。端末のかな画面で入力し、白い上向き矢印で確定します。

## Windows

このフォルダーをPCにコピーし、Python 3のターミナルで次を実行します。

```powershell
py -m pip install hidapi comtypes
py windows_receiver.py
```

メモ帳などの編集欄にカーソルを置きます。端末で「きょう」を打って「今日」を選び、白い上向き矢印を押すと、受信側がWindowsにUnicode入力を渡します。試作版はUI Automationで識別できる編集欄と文書欄が対象です。アプリの権限レベルや独自の入力欄によって利用できる範囲が変わります。[フォーカスされた入力要素](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationclient/nf-uiautomationclient-iuiautomation-getfocusedelement) ／ [Windowsの入力イベント](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-input)

## UbuntuとIBus

ログイン中のデスクトップでIBusを使います。このフォルダーをコピーし、通常ユーザーとして受信側を起動します。

```sh
sudo apt install ibus gir1.2-ibus-1.0 python3-gi python3-hid
/usr/bin/python3 linux_ibus.py
```

別の端末で `ibus engine flick-kana` を実行すると、起動中の受信側を入力メソッドとして選択できます。IBusを利用するエディタの空欄にカーソルを置いてください。元に戻すときはデスクトップの入力切替で元の入力メソッドを選びます。USB・BLEのHIDデバイスはログインユーザーによる読み書きが必要です。受信プログラム自体は一般ユーザーで動かします。[IBusでの確定文字の挿入](https://ibus.github.io/docs/ibus-1.5/IBusEngine.html)

## 検証範囲

以前のMac版では、試作機で選んだ候補が入力欄に1回だけ入ることを、USBとBLEの両方で確認しました。USBでは「がっこう」から「学校」、BLEでは「きょう」から「今日」を選びました。Windows・Linux共通の通信部分では、複数パケットにまたがる日本語と絵文字、受領通知の欠落、受信途中のフォーカス移動を自動試験しています。WindowsとLinuxは、USB・BLEともに実機での文字入力が未検証です。PCで編集済みの本文を端末へ表示する機能は、現在はMac用です。
