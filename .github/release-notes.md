LiTomNoa のファームウェア（ZMK）の UF2 です。下の Assets から、GitHub にログインしなくても落とせます。

## どれを書き込むか

ふだんは **左と右の2つ** だけを使います。診断版と設定のリセットは、困ったときに使います。

| ファイル | 中身 |
|---|---|
| `litomnoa-left.uf2` | 左手（ふだん使う版） |
| `litomnoa-right.uf2` | 右手（ふだん使う版） |
| `litomnoa-left-diagnostic.uf2` | 左手の診断版（USB でログを出す。不具合を調べるとき用） |
| `litomnoa-right-diagnostic.uf2` | 右手の診断版（同上） |
| `litomnoa-settings-reset.uf2` | 設定のリセット用（ペアリングや保存した設定を消す。左右の**両方**に書き、そのあと左右にふだんの版を書き戻す） |

## 書き込み方

1. **右手から**書き込みます。右手の XIAO を USB で PC につなぎます。
2. XIAO のリセットボタンを**すばやく2回**押します。
3. `XIAO-BOOT` というドライブが出たら、`litomnoa-right.uf2` をコピーします。コピーが終わると自動で再起動し、ドライブは消えます。
4. 左手も同じように、`litomnoa-left.uf2` を書き込みます。

設定のリセットのくわしい手順は [README](https://github.com/pukuhei/LiTomNoa#readme) にあります。

## 設定ページ

作動点やイニシャライズは、設定ページで変えます。右手を USB で PC につなぎ、Chrome などで開きます。

https://sonickobo.com/litomnoa/settings/
