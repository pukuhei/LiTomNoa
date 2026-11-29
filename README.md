# LiTomNoa ファームウェア（ZMK）

分割キーボード LiTomNoa の ZMK ファームウェアです。右手がセントラル、左手がペリフェラルです。マイコンは XIAO nRF52840（ZMK のボード名 `xiao_ble//zmk`）です。

- ZMK は cormoran の `main+dya`（Zephyr 4.1）を使っています。版は `config/west.yml` で、すべてコミットの SHA で固定しています。
- OLED は [pukuhei/zmk-tom-oled](https://github.com/pukuhei/zmk-tom-oled) を使っています。
- キーマップは ZMK Studio（DYA Studio）でも変えられます。

![キーマップ](docs/litomnoa-keymap.svg)

## UF2 の取り方

GitHub Actions がファームウェアをビルドします。`main` に push すると、自動でビルドが始まります。

1. このリポジトリの **Actions** タブを開きます。
2. いちばん上の成功した実行（✅ Build ZMK firmware）を開きます。
3. 下の **Artifacts** の `firmware` を落とします（GitHub へのログインが要ります）。
4. zip を開くと、次の UF2 が入っています。

| ファイル | 中身 |
|---|---|
| `litomnoa-left.uf2` | 左手の通常版 |
| `litomnoa-right.uf2` | 右手の通常版 |
| `litomnoa-left-diagnostic.uf2` | 左手の診断版（USB でログを出す。不具合を調べるとき用） |
| `litomnoa-right-diagnostic.uf2` | 右手の診断版（同上） |
| `litomnoa-settings-reset.uf2` | 設定のリセット用 |

自分でビルドしたいときは、このリポジトリを fork して **Actions → Build ZMK firmware → Run workflow** を押します。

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

## 構成

| 場所 | 中身 |
|---|---|
| `config/west.yml` | ZMK と外部モジュールの版 |
| `config/litomnoa.keymap`、`config/keymap/` | キーマップ（7層） |
| `config/boards/shields/litomnoa/` | シールドの定義（左右の overlay・conf） |
| `modules/litomnoa/` | 自作のモジュール（電池・起床・ADC の共有・自動マウス層など） |
| `modules/zmk-driver-kscan-he/` | キーの走査のドライバー。[gohanda11/zmk-driver-kscan-he](https://github.com/gohanda11/zmk-driver-kscan-he)（MIT）を元に変えたものです。元の LICENSE と元のファイル（`upstream/`）を残しています。 |
| `snippets/litomnoa-diagnostic/` | 診断版の設定 |
| `calibration/` | 左右のキーの較正の値。作者の手元の個体で測った値です。 |
| `build.yaml`、`.github/workflows/build.yml` | GitHub Actions のビルド |

## キーの読み取りのドライバー

キーの読み取りのドライバー（`modules/zmk-driver-kscan-he/`）は、gohanda11 さんの [zmk-driver-kscan-he](https://github.com/gohanda11/zmk-driver-kscan-he)（MIT、コミット `b4a37e2`）を元に改造して使っています。元のファイルは `upstream/` に、元の LICENSE はそのまま残しています。

主な変更（詳しくは [UPSTREAM.md](modules/zmk-driver-kscan-he/UPSTREAM.md)）：

- ADC・MUX・平滑化（EMA）・しきい値で読む、元の仕組みはそのまま
- マクロで作る関数を、確かめを入れた1つの実体にした
- 休止（SLEEP）のパルス、AWAKE の見張り、1回の走査をまとめて読む処理を足した
- 較正の値を保存して使うようにし、休止に入るときに安全に止めるようにした

## ライセンス

MIT License です（[LICENSE](LICENSE)）。`modules/zmk-driver-kscan-he/` は、元のライセンス（MIT、Copyright (c) 2026 gohanda11）に従います。
