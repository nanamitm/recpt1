# recpt1

このリポジトリは、[recpt1(hendecarows)][link_hendecarows]のフォークです。
hendecarows版の変更に加え、[このフォークでの変更](#このフォークでの変更)を含みます。

## hendecarows版の変更

[recpt1(STZ版)][link_recpt1]に対して以下の変更をしたものです。

* `driver/pt1_ioctl.h` からpx4_drvに付属の`ptx_ioctl.h`に変更
* チャンネル変更時に`ioctl(PTX_SET_SYSTEM_MODE)`を実行
* BS放送に対するTSID選局に対応
* libdvbv5形式のISDB-Sチャンネルファイルに対応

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

## このフォークでの変更

* ISDB-C (トランスモジュレーション方式 CATV) と J.83 Annex B (スカパー！プレミアムサービス光) の選局に対応
* USB の切断などでチューナーのデバイスが使えなくなったときに、録画をすぐに終了
* recpt1ctl での選局の切り替えに失敗したときに、録画を終了 (終了コード 1)
* recpt1ctl での選局の切り替え中に、`read()` を待たずに繰り返さないように変更
* `ptx_ioctl.h` を[px4_drv(nanamitm)][link_px4drv_nanamitm]の定義に更新
* 実機なしで動かせる試験と、GitHub Actions でのビルドと試験を追加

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
recpt1 --device /dev/pxmlt5video0 ISDBC-C52_1 10 a.ts
```

J.83 Annex B は、XIT-SQR100 と[px4_drv(nanamitm)][link_px4drv_nanamitm]で、H004・H005・H007・H008 の録画、中心周波数での指定、recpt1ctl での J.83 Annex B・BS・地デジの間の切り替えを確認しました。
ISDB-C は、実機の受信と TSMF の TS 番号での選局を確認できていません。

### USB の切断時の録画の終了

USB の切断などでデバイスが使えなくなると、px4_drv の `read()` は待たずに `EIO` を返します。
STZ版とhendecarows版は 0 以下の戻り値を録画時間まで読み直し、書き出し側のスレッドが空のキューを60秒待つまでデバイスファイルを閉じません。
px4_drv は利用者がデバイスファイルを閉じるまで USB の切断の処理を待つため、その間は機器の再接続も処理されません。

このフォークでは、`read()` が `EIO` か `ENODEV` を返したときに、`Tuner read error` を表示して録画を終了し、放送方式によらず終了コード 1 で終わります。
recpt1ctl での選局の切り替えでデバイスを開き直す間の `EBADF` は一時的なため、従来どおり読み直します。

### recpt1ctl での選局の切り替え

選局の切り替えでは、受信を止めてから選局し直します。
STZ版とhendecarows版は、選局 (信号のない搬送波など) や受信の再開に失敗すると、受信が止まったまま録画時間の終わりまで何も書き出さず、終了コード 0 で終わります。
このフォークでは、失敗したときに `Channel change failed. Stopping.` を表示して録画を終了し、終了コード 1 で終わります。
指定したチャンネル名が誤っている場合 (`Invalid Channel`) は、受信を止める前に判断できるため、従来どおり元のチャンネルの録画を続けます。

受信を止めている間、`read()` は待たずに 0 を返します。
STZ版とhendecarows版は待たずに読み直すため、切り替えのたびに毎秒数万回の `read()` を繰り返して CPU を使います。
このフォークでは、0 以下が返ったときに 2ms 待ってから読み直します。

### 試験

`test/run_tests.sh` は、実機なしで次の内容を確かめます。
GitHub Actions は push と pull request のたびに、Ubuntu でビルドしてこの試験を実行します。

* `test/channel_test.c`: ISDB-C、J.83 Annex B、地上デジタル、BS/CS のチャンネル名から求める放送方式と周波数
* `test/fakeptx.c`: px4_drv のデバイスファイルの `ioctl()` と `read()` の戻り値を真似る `LD_PRELOAD` ライブラリで、録画、未ロックの搬送波、TSMF の TS の不在、USB の切断 (`EIO`)、recpt1ctl での選局の切り替えと失敗、放送方式をまたぐ開き直し、受信停止中の `read()` の回数を確かめます

```sh
cd recpt1 && ./autogen.sh && ./configure && make && cd ..
sh test/run_tests.sh
```

偽のデバイスは px4_drv の戻り値の契約だけを真似るため、信号の品質、TS の内容、ドライバーの競合は実機で確かめる必要があります。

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
[link_px4drv_nanamitm]: https://github.com/nanamitm/px4_drv
[link_hendecarows]: https://github.com/hendecarows/recpt1
[link_recpt1]: https://github.com/stz2012/recpt1
[link_otya128]: https://github.com/otya128/recpt1
[link_inilib]: https://github.com/ClecioJung/ini
[link_pt3drv]: https://github.com/m-tsudo/pt3