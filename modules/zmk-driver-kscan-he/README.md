# LiTomNoa SC4823 kscan driver

MIT の gohanda11/zmk-driver-kscan-he からの派生です。元のリビジョン、著作権と変更内容は [UPSTREAM.md](UPSTREAM.md)、ライセンスは [LICENSE](LICENSE)。元コードは `upstream/` に保存しています。

このパッケージは `firmware/zephyr/module.yml` 経由で読み込みます。独立moduleとして同時に追加しないでください。設定・ビルド・2点較正・USBログは [firmware README](../../README.md) を参照してください。

LiTomNoa版では `mux-key-indices`、`rest-mv`、`bottom-mv`、`sleep-gpios`、`wakeup-gpios` が必須です。SC4823は押下で電圧が下がる固定極性。起動時自動ゼロや動的bottom更新を使わず、較正値はdevicetreeに保存します。ただし、設定ページの「イニシャライズ」（Studio の `he__rest`、`src/he_rest.c`、決定237）で、手を離したと確かめてから全キーの離した電圧を測り直し、rest を settings に保存できます（較正の違うファームでは使わない。元に戻す・ファームの値に戻すあり）。ラピッドトリガーは実装しません。
