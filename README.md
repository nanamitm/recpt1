# recpt1

[recpt1(STZ版)][link_recpt1]に対して以下の変更をしたものです。

* `driver/pt1_ioctl.h` からpx4_drvに付属の`ptx_ioctl.h`に変更
* チャンネル変更時に`ioctl(PTX_SET_SYSTEM_MODE)`を実行
* BS放送に対するTSID選局に対応
* libdvbv5形式のISDB-Sチャンネルファイルに対応
* ISDB-C (トランスモジュレーション方式 CATV) と J.83 Annex B (スカパー！プレミアムサービス光) の選局に対応

TSIDによる選局対応は[recpt1(otya128)][link_otya128]、libdvbv5形式への対応は[ini][link_inilib]で行いました。

変更の目的は以下です。

* [px4_drv(tsukumijima)][link_px4drv]でチャンネルC13-C24を使えるようにする
* BSに対して相対TS番号`BSxx_y`による選局ではなくTSIDによる選局を可能にする
* libdvbv5形式のISDB-Sチャンネルファイルに対応し、dvbv5-zapと共通化する
* BS放送におけるトランスポンダー移動やTSID変更時の対応を一本化する

libdvbv5形式のISDB-Sチャンネルファイルを使用する場合は、TSIDによる選局となるため、ドライバ側の対応が必要です。
動作確認は[px4_drv(tsukumijima)][link_px4drv]のみで、PT1,PT2,[PT3][link_pt3drv]のchardevドライバには対応していません。
また、libdvbv5形式のISDB-Sチャンネルファイルはrecpt1をコマンドラインからの起動した場合にのみ有効です。
httpサーバーやrecpt1ctlでは使用できません。

```console
recpt1 --device /dev/pxm1urvideo0 --dvbv5 /usr/local/etc/dvbv5/dvbv5_channels_isdbs.conf BS01_0 10 a.ts
```

### ISDB-C と J.83 Annex B

ISDB-C と J.83 Annex B は、px4_drv の周波数を指定する選局 (`PTXT_SET_PARAMS` と `PTXT_TUNE`) で受信します。
px4_drv で対応しているのは、ISDB-C は PX-MLT 系、J.83 Annex B は PX-MLT 系と XIT-SQR100 です。
対応するデバイスは自動選択の一覧から選べないため、`--device` でデバイスファイルを指定します。

* `ISDBC-C13` 〜 `ISDBC-C63` (CATV)、`ISDBC-1` 〜 `ISDBC-12` (VHF)、`ISDBC-13` 〜 `ISDBC-62` (UHF)
  * 末尾の `_n` で、TSMF で1つの搬送波に多重された TS のうち、0 から数えた番号 (0〜14) の TS を選びます。省略すると TS0 です
  * TSMF を使わない搬送波は TS0 だけで、1 以上を指定すると選局に失敗します
* `J83B-H001` 〜 `J83B-H105`、`J83B-<中心周波数 (kHz)>`
  * H001 は 93.25MHz で、以降 6.5MHz 刻みです (H105 は 769.25MHz)
  * 地域によって 6.5MHz 刻みからずれた周波数で送られている搬送波は、`J83B-374950` のように中心周波数で指定します

`C30` などの指定は、従来どおり地デジのパススルー (ISDB-T) の選局です。
recpt1ctl での選局の切り替えにも対応しています。

```console
recpt1 --device /dev/sqr100video0 J83B-H004 10 a.ts
recpt1 --device /dev/sqr100video0 ISDBC-C52_1 10 a.ts
```

-----

[recpt1(STZ版)][link_recpt1]のREADMEを以下に示します。

```txt
【recpt1 HTTPサーバ版RC4 + α（STZ版）】
Linux用PT1/PT2/PT3録画プログラムです。
こちらは亜流版ですのでご注意下さい。

本家はこちら→ http://hg.honeyplanet.jp/pt1/
※ドライバー部分は本家やその他分家（↓）のものをお使い下さい。
　PT1/PT2：http://sourceforge.jp/projects/pt1dvr/
　PT3：https://github.com/m-tsudo/pt3
※libarib25はこちら→ https://github.com/stz2012/libarib25

cd recpt1/recpt1
./autogen.sh
./configure --enable-b25
make
でビルドした後、
./recpt1 録画するチャンネル 録画秒数 出力先ファイル名
で録画されます。
詳しいオプションはrecpt1 --helpをご覧下さい。

Special Thanks:
・2chの「Linuxでテレビ総合」スレッドの皆様

動作確認環境:
  Debian 11 x86_64 GNU/Linux
  Linux 5.10.0 SMP
  Ubuntu 22.04 LTS x86_64 GNU/Linux
  Linux 5.15.0 SMP
```

[link_px4drv]: https://github.com/tsukumijima/px4_drv
[link_recpt1]: https://github.com/stz2012/recpt1
[link_otya128]: https://github.com/otya128/recpt1
[link_inilib]: https://github.com/ClecioJung/ini
[link_pt3drv]: https://github.com/m-tsudo/pt3