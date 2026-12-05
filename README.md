# LiTomNoa ファームウェア（ZMK）

分割キーボード LiTomNoa の ZMK ファームウェアです。右手がセントラル、左手がペリフェラルです。マイコンは XIAO nRF52840（ZMK のボード名 `xiao_ble//zmk`）です。

- ZMK は cormoran の `main+dya`（Zephyr 4.1）を使っています。版は `config/west.yml` で、すべてコミットの SHA で固定しています。
- OLED は [pukuhei/zmk-tom-oled](https://github.com/pukuhei/zmk-tom-oled) を使っています。
- キーマップは ZMK Studio（DYA Studio）でも変えられます。

![キーマップ](docs/litomnoa-keymap.svg)

## UF2 の取り方

UF2 は [Releases](https://github.com/pukuhei/LiTomNoa/releases/latest) に置いています。GitHub にログインしなくても落とせます。

1. https://github.com/pukuhei/LiTomNoa/releases/latest を開きます。
2. 下の **Assets** から UF2 を落とします。ふだんは左と右の2つだけを使います。

| ファイル | 中身 |
|---|---|
| `litomnoa-left.uf2` | 左手の通常版 |
| `litomnoa-right.uf2` | 右手の通常版 |
| `litomnoa-left-diagnostic.uf2` | 左手の診断版（USB でログを出す。不具合を調べるとき用） |
| `litomnoa-right-diagnostic.uf2` | 右手の診断版（同上） |
| `litomnoa-settings-reset.uf2` | 設定のリセット用 |

### ビルドのしくみ（作る人向け）

- `main` などのブランチに push すると、GitHub Actions（Build ZMK firmware）がビルドします。UF2 は、その実行の **Artifacts** の `firmware` に入ります（落とすのに GitHub へのログインが要ります）。
- `v` で始まるタグ（例：`v0.2.0`）を push すると、Release firmware の workflow（`.github/workflows/release.yml`）がビルドして、そのタグの Release に UF2 を付けます。Release の説明は `.github/release-notes.md` です。`-` の入ったタグ（例：`v0.2.0-rc1`）は、プレリリースになります。
- 自分でビルドしたいときは、このリポジトリを fork して **Actions → Build ZMK firmware → Run workflow** を押します。

### 較正の値（仮の値）

公開の UF2 は、どの個体にも合う**仮の較正の値**（キーを離した電圧 2970 mV・底 750 mV、`litomnoa.dtsi` の `calibration-provisional`）でビルドしています。作者の個体で測った値は入れていません。書き込んだら、設定ページの INITIALIZE（下の「イニシャライズ」）で、左右ともキーを離した位置を測ってください。

左手は `distribution/left-distribution.overlay` で、初めから付いている深押し（Q → Esc）を外しています。仮の底の値では、ふつうに底まで打つだけで深押しの線を越えてしまうためです。

## 書き込み方

1. 書き込む側を USB で PC につなぎます。
2. XIAO のリセットボタンを**すばやく2回**押します。
3. `XIAO-BOOT` というドライブが出てきます。
4. そのドライブに UF2 をコピーします。コピーが終わると自動で再起動し、ドライブは消えます。
5. もう片方の手も同じように書き込みます。左手には `left`、右手には `right` の UF2 を書きます。

## 設定のリセット（settings_reset）

Bluetooth のペアリングや、保存した設定（Studio で変えたキーマップなど）を消したいときに使います。ペアリングをやり直してもうまくつながらないときに試してください。

1. 左右の**両方**に `litomnoa-settings-reset.uf2` を書き込みます（書き方は上と同じ）。
2. 左右の**両方**に、通常版（`litomnoa-left.uf2` と `litomnoa-right.uf2`）を書き戻します。
3. PC の Bluetooth の設定から、古い LiTomNoa を削除します。そのあと、もう一度ペアリングします。

左右の片方だけをリセットすると、左右がつながらなくなります。必ず両方をリセットしてください。

## イニシャライズ（キーを離した電圧の取り直し）

スイッチを替えたときなどに、キーを離した位置の電圧がずれることがあります。ずれると、押しっぱなしになったり、作動点が深くなったりします。そのときはイニシャライズで、全キーの「離した位置」を測り直します。

1. 右手を USB で PC につなぎ、Chrome などで設定ページ https://sonickobo.com/litomnoa/settings/ を開きます。
2. 直したい手の欄の先頭の **STAGE 00 INITIALIZE** を見ます。
3. キーから手を離し、何も押していない状態で「イニシャライズ」を押します（約0.5秒、全キーを測ります）。
4. 測った値は保存され、再起動しても残ります。動いていたり、押されているように見えたりしたキーは更新されず、画面に出ます。
5. 戻したいときは、同じ欄の「元に戻す」か「ファームの値に戻す」を使います。

左手は、右手を通して測ります（左手を USB でつなぐ必要はありません）。

## 初期キーマップの変更（2026-11-30）

- BT の層（`&mo 6`）は、右手の4つの丸ボタンの**下のボタン**（キー46）に移しました。
- 前に BT があった左手の親指の段の右端（キー35）は、Cmd+Space にしました。
- Studio でキーマップを変えている場合は、Studio の設定が優先されます。新しい初期キーマップにしたいときは、設定のリセットをしてください。

## 2026-12 の変更（v0.2.0）

- 電池の持ち：左右の OLED の明るさを 32 → 16 に、キーを読む時間を短く（ADC の取り込み 40 → 10 µs、センサーが起きるのを待つ時間 200 → 100 µs）、右手だけを使っている間の左手の読み取りを 8 → 16 ms にしました。
- 右手の入力で左手を起こすのは、ボタンを押したときと、トラックボールを本当に動かしたときだけにしました。
- 電池の残り：1.5 V のリチウム充電池（初めは 600 mAh）では、起きている時間・センサー・OLED の時間と電流の見込みから残りを数えます。左右の OLED と PC に同じ％を出します。電源を入れ直すと 100% から数え直します。電池の種類（Ni-MH なら電圧で見る）と容量は、custom settings `litomnoa__bat` で変えられます。
- 深押し：キーごとに「ふつうに打った底」を測って、深押しの線をそのキーに合わせられるようにしました（Studio のサブシステム `he__rest` の `DEEP_*`・`PEAK_*`）。測っていないキーは、今までどおり共通の線で判定します。
- 較正の値を、作者の個体の値から仮の値にしました（上の「較正の値」）。前の版からの人は、INITIALIZE をやり直してください。

## 構成

| 場所 | 中身 |
|---|---|
| `config/west.yml` | ZMK と外部モジュールの版 |
| `config/litomnoa.keymap`、`config/keymap/` | キーマップ（7層） |
| `config/boards/shields/litomnoa/` | シールドの定義（左右の overlay・conf） |
| `modules/litomnoa/` | 自作のモジュール（電池・起床・ADC の共有・自動マウス層など） |
| `modules/zmk-driver-kscan-he/` | キーの走査のドライバー。[gohanda11/zmk-driver-kscan-he](https://github.com/gohanda11/zmk-driver-kscan-he)（MIT）を元に変えたものです。元の LICENSE と元のファイル（`upstream/`）を残しています。 |
| `snippets/litomnoa-diagnostic/` | 診断版の設定 |
| `distribution/` | 公開の UF2 だけに付ける設定（左の初めの深押しを外す） |
| `build.yaml`、`.github/workflows/build.yml` | GitHub Actions のビルド |
| `.github/workflows/release.yml`、`.github/release-notes.md` | タグを push したときに、UF2 を Release に付ける |

## キーの読み取りのドライバー

キーの読み取りのドライバー（`modules/zmk-driver-kscan-he/`）は、gohanda11 さんの [zmk-driver-kscan-he](https://github.com/gohanda11/zmk-driver-kscan-he)（MIT、コミット `b4a37e2`）を元に改造して使っています。元のファイルは `upstream/` に、元の LICENSE はそのまま残しています。

主な変更（詳しくは [UPSTREAM.md](modules/zmk-driver-kscan-he/UPSTREAM.md)）：

- ADC・MUX・平滑化（EMA）・しきい値で読む、元の仕組みはそのまま
- マクロで作る関数を、確かめを入れた1つの実体にした
- 休止（SLEEP）のパルス、AWAKE の見張り、1回の走査をまとめて読む処理を足した
- 較正の値を保存して使うようにし、休止に入るときに安全に止めるようにした

## ライセンス

MIT License です（[LICENSE](LICENSE)）。`modules/zmk-driver-kscan-he/` は、元のライセンス（MIT、Copyright (c) 2026 gohanda11）に従います。
