# Pet Companion

ペットを端末内だけの育成キャラから、作業環境のコンパニオンへ広げる機能です。

## できること

`PET COMPANION` はホームのAPPSから起動すると、最初の画面で3Dキャラクターを動かします。狐、フクロウ、ロボット、雲、人間の姿勢トラックをAyatsuriで再生します。CODEXとCLAUDEページは上下キーで表情を変え、左右キーでページを切り替えます。

CODEXまたはCLAUDEで `Enter` を押すとキャラクター設定が開きます。上下キーでキャラクターを選び、左キーで全身、右キーでバストアップを表示します。背景で再生中の姿勢と表情を保ったまま画角が変わります。もう一度 `Enter` を押すと使用量表示へ戻ります。選択したキャラクターと画角は同じアプリセッションのページ移動や常駐復帰でも使われます。

- **CODEX / CLAUDE**: 最新スナップショットの使用率、次回リセットまで、累計トークンを表示します。スナックの集計対象はPOCKET PETで選ばれたペットです。
- **TOKEN SNACK**: Codexの `account/usage/read` の累計トークンとClaude Codeの応答使用量を、前回との差分だけスナックとして現在のペットへ与えます。初回取得は基準値になり、過去の大量使用分を一度に与えません。
- **リセット通知**: Codexの primary/secondary、Claude Codeの5時間/7日ウィンドウがリセット時刻を過ぎると、全画面の上部にペットと通知を出し、音を鳴らします。Enterで閉じ、右キーで5分後に再通知します。
- **目覚まし**: `ALARM`ページで上下5分、Enterで設定／解除します。毎日ローカル時刻のその時刻に鳴ります。PC同期がない場合は時計が未同期と表示されます。
- **タイマー**: `TIMER`ページで1〜120分を設定し、Enterで開始／停止します。通知は同じペット表示を使います。

端末のSound設定がOFFなら、通知状態は表示されますが音は鳴りません。通知は8件までキューに入り、タイマーは4件までです。期限切れの通知やタイマーは再起動後には復元しません。育成状態・目覚まし時刻・使用量の基準値はNVSに保存します。

## 外部LCD

`-DMSP2807_HOME_DISPLAY=ON` でビルドすると、外部LCDにもPet Companionの画面をミラー表示します。外部LCDの描画計測では、操作案内と現在の状態を内蔵LCDに残し、MSP2807の中央の320×180にキャラクターと漫符を8行ずつ直接描画します。収録した背景は240×135から拡大します。Backでホームに戻ると、外部LCDもホーム表示に戻ります。

3体入りの `sdkconfig.variant.ay_characters` と併用すると、背景7種を同梱した構成は3 MiBのアプリ領域を超えます。`-DAYATSURI_BACKGROUND_DIR=<空のディレクトリの絶対パス>` を指定すると、3体を残して背景パックを省けます。

## PC側アダプター

`tools/pet_companion.py` はアカウント認証を端末へ渡さないPC側の読み取りアダプターです。USBには検証済みの小さなバイナリスナップショットだけを送り、プロンプト、応答本文、APIキー、メールアドレスは保存も送信もしません。

CodexはApp ServerのJSON-RPCで `account/rateLimits/read` と `account/usage/read` を読みます。`account/read` が利用できない環境でも匿名のローカルストリームとして続行し、アカウント識別子を端末へ送らない設計です。レート制限のパーセントとリセット時刻はサーバー値を使い、トークン数が返らない場合は不明のまま表示します。

```powershell
python tools/pet_companion.py codex --once
python tools/pet_companion.py claude-statusline < statusline.json
python tools/pet_companion.py send --port COM3
```

Codexの収集は最低30秒間隔で実行できます。継続実行は`codex`の`--once`を外します。Claude Codeはstatus line commandに次を設定し、標準入力JSONをそのまま渡します。

```json
{
  "statusLine": {
    "type": "command",
    "command": "python C:/devs/m5stack/cardputer-adv-pocketjs/tools/pet_companion.py claude-statusline"
  }
}
```

Claude Codeのstatus lineに来る`context_window.total_input_tokens`と`total_output_tokens`は現在のコンテキスト／直近応答の値で、長期累計ではありません。そのためアダプターは各応答の`message.id`と`usage`をtranscriptで重複排除し、`rate_limits.*.resets_at`はstatus lineから使います。Claude側のレート制限は利用可能なPro/Maxまたはgateway環境でだけ現れ、欠けている窓は不明として扱います。

時計だけを同期する場合は次のコマンドです。

```powershell
python tools/pet_companion.py send --port COM3 --clock-only
```

USB形式は`RS`（0x1e）で始まり、`P`、48バイトの16進データ、改行です。バージョン、プロバイダ、シーケンス、時刻、CRCを検証し、同じストリームの古いシーケンスや時計の3分を超えるずれは無視します。送信側は`PET_ACK`を確認して最大3回再送します。

## API

ほかの同梱JSアプリは`kobako.pet`を使えます。

```js
kobako.pet.select(0);                 // 0..11、戻り値は現在の選択
kobako.pet.rewards(0);                // PCから与えられた累計スナック
kobako.pet.usage(0);                  // 0=Codex, 1=Claude
kobako.pet.notify('BUILD COMPLETE');  // 24 ASCII文字まで、8件まで
kobako.pet.alarm('build', 300, 'BUILD'); // 秒後、0で解除
kobako.pet.timer('build');            // 残り秒、なければnull
kobako.pet.wake(7, 30);               // 毎日07:30、wake(-1)で解除
kobako.pet.clock();                   // UTC、ローカル分、目覚まし設定
```

認証・アカウント接続・リセットクレジットの消費はこの機能から行いません。Codexのリセットクレジット消費は別の明示的な操作であり、通知はリセット時刻を知らせるだけです。Claude Codeの使用量を取得できない環境でも、目覚ましとローカルタイマーは動作します。

## 実装メモ

`kobako.pet`は`docs/api/common-api.md` §2の作法に沿う。`limits`は`main/pet/pet_hub.c`の`pet_limits[]`で公開し（`maxPets`, `maxNotifications`, `maxTimers`, `maxLabelChars`, `maxTimerIdChars`, `maxAlarmSeconds`, `maxSpeechChars`）、`capability.available`はNVSオープンの成否を返す`probe`の観測値です（決め打ちのtrueではありません）。範囲外の引数・上限超過はすべて`KobakoError`（`INVALID_ARGUMENT` / `LIMIT_EXCEEDED` / `NOT_AVAILABLE`）として届き、生のQuickJS例外は`main/pet/pet_hub.c`と`pet_assets.c`からは出ません。

`pet.js`は`kobako.ui`ではなくレガシーの`ui.createNode`を直接使うため、`main/kobako/kobako_ui.c`のノード数ガード（`UI_SAFE_NODES 15`）を通ります。2026-09-07にノード数がこの上限を1つ超え（18 taffyノード）、レイアウトが要求する単一連続ブロックの段差を跨いで確保に失敗し、Rust側がエラーを返さず再起動する形で表面化しました（`CLAUDE.md`のtaffyノード段差を参照）。装飾用のバー3本を落として15ノードに戻し、実機で299フレームの描画とキー操作を確認しています。ノード数を増やす変更をするときは`tools/uibudget/`で先に確認すること。

`pet_hub_pump()`は`app_tick()`の外（`main.c`）で走るため、通知・アラーム発火からJSへ届く処理は`app_tick()`の中に置く必要があります（QuickJSの割り込み期限は`app_tick()`先頭で更新されるため）。データ変化のpush通知（`kobako_api_capability_changed()`相当）は建てていません。`rewards()`はfloatを返し確保ゼロで、`frame()`はアニメーションのため毎フレーム走る必要があるので、購読にしてもポーリングと大差が無いためです。

PC↔デバイスの双方向通信は`kobako.pet`ではなく`kobako.bridge`（`main/kobako/kobako_bridge.c`、[docs/api/common-api.md](../api/common-api.md) §13、`apps/bridge`）が担います。`pet_hub_usb()`の48バイト固定フレームは今も一方向（PC→デバイス）で、デバイス側からのレスポンス経路は`kobako.bridge`の役割です。

## キャラクターと動き

Ayatsuriは共有頂点の座標とRGB565色を補間し、三角形を帯ごとに索引化して描画します。バストアップは同じ頂点をキャラクターごとの位置と倍率で再投影します。Kasaneは提示済みと次の画像を画素単位で比較し、変化した帯だけを更新します。差分の基準を進めるのはLCDへの提示が成功した後です。キャラクター切り替え、CADビューへの移動、中断・終了時に作業領域を解放します。

Blenderの編集用ファイルと端末用モデルは別のリポジトリで管理します。ビルドは固定リビジョンから必要なモデルを取得し、SHA-256を照合して組み込みます。オフラインでビルドする場合は、同じリビジョンの `companion-models` ディレクトリを `-DCOMPANION_ASSET_DIR=<絶対パス>` で指定し、`-DCOMPANION_ASSET_FETCH=OFF` を追加します。 [モデルと書き出し手順](https://github.com/dj-oyu/cardputer-development-archive/tree/4050a631d30fa030731a854fa9a6ecff7d799eff/companion-models)

雲は元の待機モーション、人間は着座した首振りを再生します。AYTRはキーポーズごとの可逆圧縮を使い、補間する前後2キーを必要に応じて展開します。

## CADビュー


`PET COMPANION` にある `AYATSURI 3D` ページで、M5Stack公式CADをもとにした Cardputer ADV と StackChan を表示します。Cardputer ADV では画面と56個のキー、StackChan では曲面の筐体と台座、首まわりの部品の重なりを確認できます。PC同期、Wi-Fi、SDカード、診断ビルドの設定なしで起動できます。

### 画面と操作

ページ順は `CODEX → CLAUDE → ALARM → TIMER → AYATSURI 3D → CODEX` です。`AYATSURI 3D` ページでは `↑` と `↓` でモデルを選び、`Enter` で開きます。別のモデルを見るときは `Enter` で選択画面に戻ります。3D表示中は次の入力をサンプルが処理します。

| キー | 操作 |
| --- | --- |
| `←` `→` | カメラをモデルの周囲で15°ずつ回す。1周で同じ角度に戻る。 |
| `↑` `↓` | 視点の仰角を15°ずつ変える。範囲は −75°〜75°。 |
| `L` | 左上と右上からの光を切り替える。 |
| `Space` | 自動回転の開始・停止を切り替える。 |
| `J` | 自動回転を止め、正面・側面寄り・背面の順に視点を切り替える。 |
| `R` | 視点と光を初期状態に戻し、自動回転を止める。 |
| `Enter` | 3D表示を閉じて `AYATSURI 3D` ページに戻る。 |
| `Esc` | ホストの通常のBack操作でホームに戻る。 |

開くたびに、正投影カメラの回転角15°（Cardputer ADV）または30°（StackChan）、仰角15°、左上からの光、自動回転停止で始まります。画面には `STILL` または `SPIN` と操作キーを表示します。キーは押下時に処理します。通知が入力を占有する間はホストに任せます。モデルの選択は同じアプリセッション内で保持します。

### モデルと描画

- Cardputer ADVは組み立て済みの公式STLからキーの天面、筐体、表示面を取り出した262三角形のモデルです。 [Cardputer-Adv.stl](https://github.com/m5stack/M5_Hardware/blob/98f478a296bf1cd28f1adf86e13a711c9ebe02fa/Products/K132-Adv_Cardputer-Adv/Structures/Cardputer-Adv.stl)
- StackChanは公式STLの本体、台座、サーボ筐体とCoreS3の表示部を位置合わせした400三角形のモデルです。微細な形状を省略し、部品に表示用の色を割り当てています。MITライセンスの原文はモデルリポジトリの `companion-models/LICENSE-M5Stack` に同梱しています。 [StackChan CAD](https://github.com/m5stack/M5_Hardware/tree/98f478a296bf1cd28f1adf86e13a711c9ebe02fa/Products/K151_StackChan/Structures) · [CoreS3.stl](https://github.com/m5stack/M5_Hardware/blob/98f478a296bf1cd28f1adf86e13a711c9ebe02fa/Products/K128_CoreS3/Structures/CoreS3.stl) · [上流ライセンス](https://github.com/m5stack/M5_Hardware/blob/98f478a296bf1cd28f1adf86e13a711c9ebe02fa/LICENSE)
- 生成したAYNM v1は `assets:/cardputer-adv.aynm` と `assets:/stackchan.aynm` に同梱します。`kobako.ayatsuri.modelOpen()` は選んだモデルをフラッシュから開き、JavaScriptのヒープにそのモデルの可変Instanceを確保します。
- 表示を変えたターンにだけ `beginMeshFrame()` → `evaluate(camera, light)` → `submit()` → `commit()` を呼びます。自動回転中は各フレームの `deltaMs` を使い、通常は毎秒36°進みます。90 msを超えたフレームでは1回の回転を3.24°に抑えます。フレーム候補の上限は5,120 B、workは800,000、深度作業領域は8行（7,680 B）です。回転角3°・仰角15°刻み、2種類の照明で確認したとき、フレーム候補の最大はCardputer ADVで4,880 B、StackChanで4,804 Bでした。
- `kasane.mount('companion')` は既存どおりセッションに1回です。同じスキーマにShikiの画像を表示するノードを追加し、3D表示中だけ有効にします。Shikiの画像リソースは最初に必要になったときに作り、同じセッション内で使い回します。
- 3D画像は `shiki.resource({maxSegments:1, spare:0, bufferMesh:true, fastMesh:true})` で作ります。新しい視点を転送する前に、モデルの外接矩形を一時RGB565バッファへ描き切ります。LCDに送る帯は完成した画素を読み、提示結果を受けてバッファを解放します。Shikiは、提出済みの頂点数と三角形数が索引の容量内であれば、8行ごとに参照できる索引を一時的に作ります。広い三角形は行ごとに描画候補を絞り、3頂点が同色で補間後のRGB565値も同じになる画素は直接塗ります。索引の領域が取れない場合も、外接矩形の先行描画を使います。外接矩形の領域も取れないときは帯ごとの描画に切り替わります。

Node.js 22以降で、上記の改訂のSTLを取得し、出力先のモデルリポジトリの `companion-models` を環境変数 `COMPANION_ASSET_DIR` に設定して次のコマンドを実行します。生成スクリプトは入力のSHA-256を照合し、既存のAYNMパッカーを呼びます。

```sh
npm install --prefix apps/companion --no-save --package-lock=false meshoptimizer@1.1.1
node apps/companion/generate_ayatsuri_model.cjs Cardputer-Adv.stl
node apps/companion/generate_ayatsuri_model.cjs Cardputer-Adv.stl --check
node apps/companion/generate_stackchan_model.cjs ./stl
node apps/companion/generate_stackchan_model.cjs ./stl --check
```

StackChanの入力フォルダには `StackChan-MainBody.stl`、`StackChan-Base.stl`、`StackChan-ServoBody.stl`、`CoreS3.stl` を置きます。

### 失敗と終了

- 公開APIが利用できない場合は3Dページに `3D UNAVAILABLE` を表示します。モデルの読み込みや検証に失敗した場合は `3D MODEL ERROR` を表示し、他のページへ移動できる状態を保ちます。入力に応じた評価・提出がメモリ不足、上限超過、その他のエラーで失敗した場合は `3D DRAW ERROR` を表示し、`Enter` でページに戻れるようにします。詳細はログに残します。
- `BUSY` の間は待機ループを作らず、次のフレームで最新の入力から組み立て直します。途中で失敗した組み立ては `commit()` せず、再開時は新しい `beginMeshFrame()` から作ります。`commit()` は提示候補を渡し、ホストがLCDへの提示完了を確認してフレームを確定します。提示のI/O失敗時は既存のKasane/Shiki経路で再試行します。
- 3D表示を閉じるときは画像ノードを隠し、InstanceとModelを順に解放します。提出済みフレームと転送に使うバッファはホストに任せます。Backで常駐中断した場合も3Dの評価を止めてモデルを解放し、再開時は `AYATSURI 3D` ページを表示します。通常ページでの常駐復帰は従来どおりです。終了時は入力とフレームの購読も閉じます。

### 受け入れ条件

| 確認 | 合格条件 |
| --- | --- |
| 通常ビルドと生成 | 診断設定や非公開ファイルを含めずにビルドできる。モデルを再生成したバイト列が同梱データと一致する。 |
| 実機での操作 | ホームから3D表示を開き、両モデルを選べる。回転の開始・停止、視点、照明、プリセットが表どおりに反映される。停止中にカメラを回し、それぞれの側面と裏面を確認できる。 |
| 戻る・開き直す | `Enter`、`Esc`、常駐からの復帰、別アプリを起動してからの再入場を確認する。3D表示の開閉を繰り返しても資源が増え続けず、既存4ページ、通知、目覚まし、タイマーが従来どおり使える。 |
| 失敗からの復帰 | 不正なモデルとフレーム上限超過をホスト試験で再現し、既存ページへ戻れることを確認する。`BUSY` と一時的な提示I/O失敗では組み立て途中のフレームが表示されず、次の表示が復帰する。 |
| 実機の資源使用量 | 初回3D表示までの時間、自動回転中のフレーム時間、最低空き内部ヒープと最大連続空き領域、3Dを閉じた後のヒープを同一ビルドで記録する。試験中にOOM、意図しない再起動、ホストの常駐復帰の退行がない。 |

次段階では、同じModelを2つのInstanceで共有し、片方だけを動かして前後の遮蔽を示します。ボーン変形を扱う例は、ジョイント行列とウェイトを渡す小型の `evaluateSkin()` サンプルとして追加できます。

参照実装と契約は次の文書にあります。[MESH BENCH](https://github.com/dj-oyu/cardputer-adv-pocketjs/blob/80188e44/apps/meshbench/README.md) · [Ayatsuriのアプリ組み込み](https://github.com/dj-oyu/cardputer-adv-pocketjs/blob/80188e44/docs/ayatsuri/scene-motion.md) · [評価と提示の責務](https://github.com/dj-oyu/cardputer-adv-pocketjs/blob/80188e44/docs/ayatsuri/character-lifecycle.md)

## 検証

`python -B tools/test_pet_companion.py` はスナップショット、未知の窓、Claude累計の扱い、重複・部分transcript、CRCを確認します。`node tools/test_pet.cjs` は育成・命名・保存復元を確認します。`idf.py -B build_pet_companion build` はフラッシュ制限内で成功しています。

### ネイティブ描画の改善ループ

まず実機で遅いフレームを特定し、計測区間に対応する実装を読みます。使われていない機能や重複処理を削れるかを最初に調べます。残る処理には、誤差を評価した近似や代数的に等価な式、ESP32-S3のPIE命令、別コアへの委譲を検討します。コアをまたぐ場合は、データ移動、同期、通信との競合も測ります。

broker MCPで同じモデルと通信条件を使い、HTTPSのストリーミングとWi-Fi再接続を実機で比較します。平均FPSに加え、LCDのDMA転送完了間隔の最大値、50 ms超の回数、最低空き内部RAMを記録します。描画を変更した場合は、基準フレームとの画素差を確認します。

### Blenderモデルとモーションの書き出し

2k bilateralモデルの書き出しには [`export_companion_track.py`](../../tools/ayatsuri/asset/export_companion_track.py) を使います。Blenderの評価済みメッシュから、ボーン・シェイプキー・表情・漫画記号を含む姿勢をサンプリングします。目の周囲の補助光と補色寄りの影を焼き、フレーム間で共有する頂点と面をまとめます。

```text
blender -b fox-2k-bilateral.blend --disable-autoexec --python-exit-code 1 --python tools/ayatsuri/asset/export_companion_track.py -- OUTPUT_DIRECTORY
```

brokerのモデル入りソースには、生成した `hone_track_asset.h` と `companion_motion_config.h` を `main/ayatsuri/private/assets/live/` に置き、CMakeの `AYATSURI_TRACK_MODEL` を有効にします。実機ではキーの間を補間し、各フレームで三角形の深度を使って各帯を描画します。生成された `asset-report.json` の元モデルとトラックのハッシュを、ELFと起動ログで照合します。

以前のLCD計測では起動するとモーションを再生します。←／→でモーション内の8つの姿勢を、↑／↓で6つの表情プリセットを順に選びます。選んだ姿勢や表情は画面に保持され、Spaceで再生に戻ります。Enterを押すと描画ベンチマークを開始します。通信計測を組み込んだビルドでは、続いてWi-Fi再接続とHTTPSの負荷をかけます。

### キャラクターの切り替え（HCA）

`AYATSURI_CHARACTERS` を有効にした計測ビルド（`sdkconfig.variant.ay_characters`）は、別リポジトリの `companion-models` から取得した3体のHCZを埋め込み、実行中に切り替える。`AYATSURI_CHARACTER_DIR` で計測用の入力先を上書きできる。狐の書き出し（`AYATSURI_TRACK_MODEL`）も併用でき、その場合は先頭のキャラクターになる。

| キー | 動作 |
| --- | --- |
| ←／→ | モーション内の8つの姿勢 |
| ↑／↓ | 表情（キャラクターごとの一覧） |
| E | 漫符（なし → 各記号 → なし）。表情・モーションと同時に重ねられる |
| B | 背景（なし → 7種 → なし） |
| C | 次のキャラクター |
| M | 次のモーション（クリップ） |
| Space／Enter | 再生に戻る／ベンチマーク |

内蔵LCDにキャラクターとクリップ、表情、漫符、状態を出す。内蔵LCDだけで使う場合は、キャラクターと同じ画面の左上4行に表示する。ベンチマーク中は漫符を外し、終わると表情と漫符を元に戻す。

`.hca` は [`export_character_track.py`](../../tools/ayatsuri/asset/export_character_track.py) が Blender の評価済みメッシュから作る。`pip install bpy`（Blender 5.1 でも 4.3 製の `.blend` が開ける）か `blender -b` で動く。

```text
python tools/ayatsuri/asset/export_character_track.py cloud.blend cloud OUTPUT_DIRECTORY
python tools/ayatsuri/asset/export_character_track.py fox-2k-bilateral.blend fox OUTPUT_DIRECTORY
python tools/ayatsuri/asset/export_character_track.py head-turn-seated.blend human OUTPUT_DIRECTORY ARCHIVE_ROOT/human-assets
```

- メッシュは基準姿勢で1回だけ削減する。ほかのキーは、元の頂点の変位を最近傍の逆距離重みで写すので、トポロジーは変わらない。
- 表情と漫符はキーに焼かず、グループごとの「表情マスク」と「漫符条件」で実行時に決める。どの表情でも、どのクリップでも使える。
- クリップは別の `.blend` からも取り込める。リグと頂点順が同じなら動き、そのファイルに無い物体（ポップの顔の差分など）は最近傍の頂点の動きに乗せる。
- 陰影の動きが表示の1段階以内の三角形は、色を1つにまとめる。雲（2クリップ・表情6・漫符3）で166 KB。
- 書き出しは `.hca`（展開後）と `.hcz`（deflate済み。ファームが埋め込むのはこちら）の両方を作る。雲＋人間（15クリップ）＋狐（2クリップ）で、アプリ領域には 77,133 B + 257,430 B + 28,213 B（実測、`check_flash.py` の余裕 200 KB）。
- 人間は、顔の絵（頭の160三角形にテクスチャで貼られている）を、絵のある三角形だけ細分割して表情ごとの色に焼く。漫符は元のカメラ前提の位置にあるので、頭の右上に向きと大きさをそろえて置き直す。立位のクリップでは椅子を畳む。
- 狐は、表情（普通・喜び・驚き・困り・まばたき・横目）と漫符を実行時に選ぶ。目とまぶたは、三角形ごとの表示と色を、表情ごとに元の目の材質で評価して焼く（`export_companion_track.py` の `EyeMaterial` を再利用）。クリップは旋回＋呼吸（168フレーム）と呼吸だけのループ（96フレーム）。`fox-2k-bilateral.blend` から 65,136 B。
- 動作の差分（63%）と色の時系列（29%）が大半で、表情の色は 0.5%。左右対称にしても、姿勢ごとの動きが左右非対称なので、データはほとんど減らない。

ホストでは `tools/ayatsuri/model/test_track_character.c` が、ファームと同じ帯の入口で全表情・全漫符・全フレームを描いてPPMに書く。

```text
cc -O1 -I main -I main/hone tools/ayatsuri/model/test_track_character.c main/hone/track_model.c -o t
./t cloud.hca OUTPUT_DIRECTORY
```

元の `.blend` と計測用の `.hcz` は [cardputer-development-archive](https://github.com/dj-oyu/cardputer-development-archive) で管理する。`.hca`（展開後）はホストでの確認に使う。

#### DRAM

`ay_characters` を有効にしても、Companion を開いていない間は静的 DRAM をほとんど使わない（既定の構成との差は +1,280 B。実測、`idf.py size` の DIRAM: 163,343 → 164,623）。Companion が使う作業領域は、開いている間だけヒープに取る。

- 描画の作業バッファ（`local_depth`・`worker_depth`・`cached_pixels`、2コアで内蔵LCD構成は19.2 KB、MSP2807構成は25.6 KB）: `track_model.c` が、最初のキャラクターを開くときに確保し、`ay_live_model_close()` で解放する。
- プローブの状態（`displayed`・`exact_pixels`・`storage`・`probe`、約 14 KB）: `ayatsuri_pose_dma_probe.c` のワークスペースが、最初のフレームで確保し、`ayatsuri_pose_dma_probe_close_after_drain()` で解放する。`storage.band` は DMA の転送元なので、16 バイトに揃えた内部 RAM に置く。
- 以前はこの約 33 KB が静的 DRAM で、`ay_characters` のファームでは他のアプリ（DERBY など）のヒープを、常に減らしていた。DERBY では `demo` チャンクのコンパイルが OOM になった。

#### データ領域 `ay_chars`

展開後の `.hca` は 1 MiB に近いので、RAM にも app 領域にも置かない。ファームは `.hcz` を埋め込み、初回の起動で `ay_chars` パーティション（0x650000 から 0x1B0000。`storage` の使われていない末尾）へ展開し、以後は1体ずつ mmap で読む（`main/hone/track_store.c`）。

- `storage` は 0x270000 から 0xC0000 に縮めた。使っているのは先頭の 0xA6000 まで（ソース保存・`kobako.fs`・下書き）で、位置は変わらない。
- 展開は新しいデータを焼いた後の最初の起動で1回（数秒から十数秒。「LOADING」を出す）。ディレクトリを最後に書くので、途中で電源が切れても次の起動でやり直す。
- 先頭の 64 KiB がディレクトリで、各キャラクターは 64 KiB の境界から始まる。3体と背景で 1.69 MiB（27ページ）を使い、0x1B0000 にちょうど収まる。キャラクターを足すなら、`storage` をさらに縮めるか、パーティションを見直す。
- パーティション表の変更はbrokerの書き込みに含まれる（ブートローダ・表・アプリだけを書く経路）。データ領域そのものはbrokerでは書けないので、この方式にした。

### 背景（バックドロップ）

`assets/backgrounds/backgrounds.hcz` に、アーカイブの [stage-assets](https://github.com/dj-oyu/cardputer-development-archive/tree/main/backgrounds/stage-assets-20261120) の7種（子供部屋・ビーチ・恐竜の森・Pipe Dream 倉庫・Vaporwave Temple・初期 Mac・夕暮れの入江）を入れた。B で順に切り替える（なし → 7種 → なし）。

```text
python tools/ayatsuri/asset/pack_backgrounds.py assets/backgrounds/backgrounds.hcz "CHILD ROOM=child-room/background.png" ...
```

- 各 240×135、不透明の PNG を RGB565（64,800 B）にして、1つのコンテナ（`HBG1`）にまとめる。隣のピクセルとの差分にして deflate した（`HCZ2`）。7枚で 453,728 B が 163,896 B。
- キャラクターと同じ `ay_chars` に展開し、描画では mmap したピクセルを行ごとに合成する（RAM は使わない）。モデルの色が 0 のピクセルは「空」で、背景が見える（ラスター背景の検証と同じ規則）。
- 背景を切り替えると、画面全体を描き直す。
- **アプリ領域の余裕は 35,200 B しかない**（3体＋背景で 3,110,528 B / 3 MiB）。次に足すなら、先に何かを削る。

### ラスター背景の検証

`python tools/hone/make_companion_raster_test.py --header main/ayatsuri/private/assets/live/companion_raster_test_pixels.h` で背景画像を生成し、CMakeの `AYATSURI_RASTER_TEST` を有効にします。起動後は左側に縦線が往復します。`T` で縦線を切り替え、`Enter` で静止背景を重ねたまま性能を計測できます。アセット用リポジトリに同じテスト画像とRGB565への変換手順があります。[LCD背景テスト画像](https://github.com/dj-oyu/cardputer-development-archive/tree/main/backgrounds/lcd-test-chart)
