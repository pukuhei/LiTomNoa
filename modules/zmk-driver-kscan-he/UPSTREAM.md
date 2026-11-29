# Upstream

https://github.com/gohanda11/zmk-driver-kscan-he

Revision: `b4a37e270e33d272c5d8da8598f7d8676a00eb1e`; MIT, Copyright (c) 2026 gohanda11.

Original driver/header preserved in `upstream/`. LiTomNoa changes retain the ADC/MUX/EMA/threshold kscan architecture, replacing macro-generated functions with one checked instance; add pulsed SLEEP, AWAKE guard, full-frame transactions, persistent explicit calibration and safe suspend. No HEball GPL configuration or circuit files copied.
