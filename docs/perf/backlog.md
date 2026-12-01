# 性能作業のバックログ

まだ手を付けていない、または着手したが結論が出ていない性能候補だけを置く。終わった項目・当たらなかった項目はここに残さず、知見として [pie-simd.md](pie-simd.md) 側の該当節に畳み込む。各行は出所（誰が・どのブランチ/issueで見積もったか）と現在の状態を明記する。

## カーネル・PIE化の候補

**着手した分の順序と根拠は [pie-opt-plan.md](pie-opt-plan.md)（`perf/pie-opt`）にある。**
下の表は未着手・未決のものだけを残す（T1 `bell` 帯棄却・T2 装飾光線の厳密カーネル・T3 MP3 FIR の
3行は plan 側を見ること。**うち T3 は `perf/mp3-fir` として本体線（`vm/main` 起点の直線10コミット+
補間の int32 化）へ着地済み ── 実測 +896 B flash / +16 B DIRAM、ホスト10本のハッシュは変更前と一致、
実機の時間だけ未確認**）。

| 項目 | 出所 | 状態 | メモ |
| --- | --- | --- | --- |
| canopy カーネルの追加削減（`wsr.sar 0` の重複、`dx` の直接保持、定数31の二重ロード、`f=(q*39322)>>16` を `EE.VMUL.U16` 1本に） | pie-simd.md §7 実装時の副産物 | 未着手 | `stalls.py` 静的解析ベース。§7 で canopy 全体が「差なし」から「−0.71ms」に変わった後なので、これらの追加削減が実測でどれだけ効くかは未検証。着手するなら canopy 単独のカウンタ（`garden_prof_canopy`）で測ること |
| テキスト描画のマスク合成の高速化（`coverage_index` の除算を加算に、全0行のスキップ） | issue #4、上流 PocketJS `backends/rgb565/src/lib.rs:715-745` | 未着手（スカラー最適化、PIE化は対象外と判明） | `scale=1` ではグリフ窓が6〜12pxで16px単位のブロックが成立せず、PIEは効かない（pie-simd.md §4.6 相当の結論）。除算8本→0本はホストで出力一致確認済み、全0行は全行の20.7%。上流の固定revision更新が必要で、`render-rgb565` の構造体サイズ検査により古いヘッダでビルドしたアクセラレータは黙って無効化される点に注意 |
| 装飾光線（decor rays）のPIE化 | `perf/flower-decor` ブランチ、`docs/archive/perf/flower-optimisation-options.md` §2-B | 未着手（設計上の壁が明文化されているのみ） | 32bit中間値の扱い、被覆の外で「書かない」を「マスクして書く」への変更、ditherのレーン化が壁。pie-simd.md §4.6 の実測（装飾のスカラーパスは命令数の床の約2.4倍かかる）を踏まえ、命令数を削る前にそのパスを単独計測してから着手すること |
| FPUの除算・平方根をNewton-Raphsonソフトウェア実装に置き換え | pie-simd.md §3.8 | 保留（着手見送り） | seed命令（`sqrt0.s`等）はハードウェアに実在しインラインアセンブリで呼べるが、`-mhard-float-*`フラグは無く手書きが要る。`__divsf3`の実測が推定の1/4だったため、着手コストに見合う根拠が今のところ無い |

## エンジンの外: ビルドオプション・ドライバ層の候補（2026-12-01）

エンジン（`quickjs.c`）の高速化の範囲の外として分けたもの（[vm/backlog.md](../vm/backlog.md)「エンジン高速化の範囲」）。出荷ビルドは表示の周期 33 ms（30 fps 固定）なので、ここの得は 60 fps・2 コアの案・電池のときにだけ効く。

| 項目 | 出所 | 状態 | メモ |
| --- | --- | --- | --- |
| flash を 120 MHz（SDR）に | 2026-12-01、[vm/turn-cpi.md](../vm/turn-cpi.md) §6 の内訳から | 実機未測定・ブローカーの更新待ち | 見込み（推定）: `I_STALL_BUSY` 約 −30%、JS のターンで STRESS −9%・DERBY パドック −16%・レース −11%（DIO→QIO の実測 0.55 倍がクロック数の比と合うことからの外挿）。機体の XMC XM25QH64C（0x204017）は dummy サイクルの調整で高速モードに入るので、`CONFIG_SPI_FLASH_HPM_ENA`・`CONFIG_SPI_FLASH_HPM_DC_ON`・`CONFIG_BOOTLOADER_FLASH_DC_AWARE` が要る（HPM_AUTO のままだと IDF 6.0.1 は `spi_flash_hpm_enable.c` をコンパイルできない）。A/B は `sdkconfig.variant.turnperf120` と `sdkconfig.variant.turnperf80dc`（同じ DC 対応のブートローダー。後者を後に焼いて flash の dummy を戻してから LKG に戻す）。flash の命令の位置は 80dc と 120 で 4 B だけずれる。ブローカーは variant の `ESPTOOLPY_`・`BOOTLOADER_` を拒むので、許可を 3 つだけ足した（esp-device-broker-mcp `9ba4b01`、ブローカーの更新と再起動が要る）。採るなら出荷のブートローダーも変わる |
| 再ウィンドウを `spi_master` から直接レジスタへ | 2026-12-01 のドライバ層の机上調査 | 未着手 | 1 回に `spi_master` の polling の取引が 5 本（`board.c`）。見込み 1 フレーム 0.03〜0.15 ms（推定）。LCD の送信待ちのビジーループ 2〜4 ms（実測）は呼び出し方では戻らず、2 コアで重ねるしかない（[two-core-pipeline.md](two-core-pipeline.md)） |
| `sfx`・`opusdec`・`tcpip` のタスクを CPU 0 に固定 | 同上（ソースの読み取り、実機未確認） | 未着手 | どれも CPU を固定しておらず、音やネットを使うアプリで JS のターン（CPU 1）を横取りしうる。`sfx` は `KASANE_P1_OUTPUT_CORE0`、`tcpip` は `CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU0` がある。[frame-breakdown.md](frame-breakdown.md) §4 の「sfx は CPU 0」は要確認 |
| CPU 0 の flash 上のコードによる命令キャッシュの奪い合い | 同上 | 未測定 | 命令キャッシュは 2 コアで共有（TRM v1.8 p.405）。Wi-Fi は IRAM に置いていない。CPU 0 に 16/32 KiB の flash を歩く負荷タスクを置き、TURNPERF の `istall_busy` で見る実験の案がある（120 MHz を決めた後に） |
| Kasane の `band_signature` で素の項目を直接読む | 2026-12-01 のロジック調査（ホスト計測の見積もり） | 未着手 | `kobako_shiki_frame.c` の `ksn_proc_frame_next`（Xtensa -O2 で 921 B）を模様の行だけにする。見込みホスト −10〜−15k 命令/ターン（レース） |

## FLOWER シーンの候補（見た目が変わる可能性があるもの）

| 項目 | 出所 | 状態 | メモ |
| --- | --- | --- | --- |
| `bell_hit` の緯度帯数を6から減らす | 旧 flower-perf-handoff.md | 未着手・オーナー判断待ち | `FLOWER_BELL_BANDS`。コストはほぼ帯数に比例するはずだが、鐘の輪郭が折れ線近似になり見た目が変わるため「見た目が変わらないこと」を前提にできない |
| 判別式の符号だけで早期に帯を捨てる | 旧 flower-perf-handoff.md | 未着手 | 現状は `a`/`b`/`c` 計算後・`sqrtf`直前で`disc<0`を`continue`。帯の半径範囲から`disc<0`が確定する帯を先に落とせる余地があるかもしれないが未検証 |
| `bell_hit` のPIE化 | 旧 flower-perf-handoff.md | 未着手 | 6帯は独立でベクトル化の形はできるが、`sqrtf`がライブラリ呼び出しである以上そこは直列に残る。着手前に `stalls.py`/`test_kernels.py`/`run_models.py` の3層を通すこと |


## 参照

- [flower-perf.md](flower-perf.md)：FLOWER の実測内訳表（2026-09-19）と、shade・行不変量・棄却実験の記録。`sqrtf` の整数平方根置き換えは実機 A/B で却下済み（整数版が遅い。flower-perf.md の shade 節 §6）。

- [pie-simd.md](pie-simd.md)：カーネルを書くときの知識と、既に測った結果。
- compiler-builtins.md：リンクマップの「会員を取り込んだ理由」は1本しか出ないので、会員（cgu.13 = 10,244 B）を落とせるかはクロスリファレンス表で判断すること。`__fixdfsi` の参照を消しても 1 B も動かないという実測つき。
- `docs/archive/perf/flower-optimisation-options.md`（`perf/flower-decor` ブランチ）：装飾光線・`sqrtf`のPIE化候補の詳細設計。このリポジトリの `main` 系列にはまだ無い。
