# bridge — `kobako.bridge` のデモ

`docs/api/common-api.md` §13 の PC link を、ケーブル1本だけで一往復させるためのアプリ。
実装は `main/kobako_bridge.c` / `main/kobako_bridge.h`、PC側は `tools/kobako_bridge.py`。

## 動かす

```powershell
python tools\kobako_bridge.py selftest                # 実機不要。コーデックとアダプターの検査
python tools\kobako_bridge.py demo --port COM3        # Playgroundへ流し込んで実行し、そのまま応答する
python tools\kobako_bridge.py demo --port COM3 --no-type   # 2回目以降。保存済みのソースを実行するだけ
python tools\kobako_bridge.py serve --port COM3       # すでに動いているアプリに応答するだけ
```

`demo` はホーム → APPS → PLAYGROUND と辿り、C-n で空にし、ソースを打ち込み、C-r で実行してから
`serve` に入る。**打鍵は約50 bytes/秒に絞ってある。** `main/main.c` の入力タスクは5msに1バイトしか
読まず（200 B/s）、UIタスクは1フレーム＝16msに1打鍵しか取り出さない（62/s）。速い方に合わせると
文字が黙って落ちる。2.7 KBのソースで約55秒かかり、C-r が srcstore に保存するので次からは `--no-type`
で済む。

## PCで編集したJSを保存せずに試す（開発ビルド）

上の `demo` はPlaygroundを空にして**保存**する。既存作品を残したい場合は使わない。
以下は別の `tools/kobako_run.py` を使う手順。通常ファームでは無効。初回のみ開発用ファームが必要。

1. ESP-IDF環境で開発用 `sdkconfig` を分け、`CONFIG_KOBAKO_USB_JS_TRIAL=y` を有効にしてビルドする。
   例（PowerShell、repoルート）:

   ```powershell
   'CONFIG_KOBAKO_USB_JS_TRIAL=y' | Set-Content -Encoding ascii sdkconfig.usb-trial.local
   idf.py -B build_usb_trial -D "SDKCONFIG=build_usb_trial/sdkconfig" -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.usb-trial.local" build
   ```

2. 開発用ファームを使っているADVのHOMEで、本体の **Ctrl+G** を押す。90秒間だけUSBの試行を受け付ける。
   他アプリ、オーバーレイ、ダイアログの稼働中や、サスペンド中のアプリがあると開かない。
3. PCでUTF-8の `test.js` を用意し、ESP-IDFのPythonから実行する。COM番号は接続先に合わせる。

   ```powershell
   python tools\kobako_run.py --port COM3 .\test.js --watch 1
   ```

   LCDで確認する例（2回目は `TRIAL A` を `TRIAL B` に変える）:

   ```js
   const view = kobako.kasane.mount('hello');
   view.set({counter: 'TRIAL A'});
   globalThis.frame = function () {};
   console.log('TRIAL A');
   ```

時間内なら同じコマンドで先の試行だけを置き換える。再フラッシュや再ビルドは不要。
ファイルは最大8 KiB、単独のスクリプト形式（`import` を前提にしない）。受信中のデータはRAMのみ。
完全なデータとCRCが揃ってから実行し、Playgroundの本文・下書きは開かない。
Escapeで試行を終えて受け付けも閉じる。USBシリアルは他のモニタやBrokerジョブと同時に使わない。
ACK消失時は勝手に再実行しない。タイムアウト時はLCDやログを先に確認する。
この機能は信頼できるローカルUSB接続と、自分が実行を意図したJSにだけ使う。

## 期待する出力

`demo` の後半（`[bridge]` はPC側、それ以外は端末のログ）:

```
[bridge] session 1234567890 open
BRIDGE_CAP supported=true available=true maxFrameBytes=496 maxPayloadBytes=480
BRIDGE_READY
BRIDGE_LINK 1234567890
[bridge] host.info -> RESPONSE
BRIDGE_INFO <PCのホスト名> Windows
```

画面には `LINKED <sessionId>` と `HOST <名前>` が出る。ENTER を押すと:

```
[bridge] agent.submit -> RESPONSE
BRIDGE_JOB job-1 accepted
BRIDGE_EVENT 1 running
BRIDGE_EVENT 2 done
```

PC側を起動せずに実行した場合は、10秒後に:

```
BRIDGE_ERROR CONNECT TIMEOUT outcome=unknown
```

`TIMEOUT` で `outcome=unknown` なのが正しい。フレームは送れているので、PCが受け取って何かした
可能性を否定できない（§4）。

## このアプリが確かめていること

| 触っている面 | どこで |
| --- | --- |
| `capabilities.get('bridge.pc')` と `limits` | 冒頭の `BRIDGE_CAP` |
| `connect()` の Promise と `timeoutMs` | `kobako.bridge.connect` |
| `request()` の往復とJSON | `host.info` / `agent.submit` |
| `onEvent()` の購読と `sequence` | `agent.job` |
| `KobakoError` の `code` / `outcome` | `fail()` |

ノードは root を入れて8個。`CLAUDE.md` の段差（16以下 → 2,048 B）の内側に収まっている。

## PCアダプターがやらないこと

`tools/kobako_bridge.py` は `host.*` と `agent.*` を**自分で**答える。モデルもシェルも起動しない。
§13 が「APIキーやPCのシェル実行権限をデバイスに複製しない」と言っているのはこの向きの話で、
端末から名前を送ればPC側で何かが実行される、という経路をそもそも作らない。`agent.submit` は
jobId を返してイベントを2本流すだけで、`result` には「このアダプターはモデルを動かさない」と書いてある。

実際のCodex/Claude連携を足すなら、それはPC側のアダプターの仕事で、ディスパッチ表に**明示的に**
1行足す形になる。デバイス側のプロトコルは変わらない。
