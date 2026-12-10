#!/bin/sh
# recpt1 を実機なしで試験する
# recpt1/ をビルドしてから実行する: (cd recpt1 && ./autogen.sh && ./configure && make) && test/run_tests.sh
#
# channel_test は searchrecoff() のチャンネル名の解釈を確かめる
# 残りの試験は fakeptx.so で px4_drv のデバイスファイルを真似て、終了コード、切断、recpt1ctl での選局の切り替えを確かめる
set -u

TOP=$(cd "$(dirname "$0")/.." && pwd)
SRC=$TOP/recpt1
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
CC=${CC:-cc}
CPPFLAGS="-I$SRC -I$TOP/driver -Wall -Werror -D_LARGEFILE_SOURCE -D_FILE_OFFSET_BITS=64"

RECPT1=$SRC/recpt1
RECPT1CTL=$SRC/recpt1ctl
DEV=/dev/fakeptx0

# 受信できる搬送波は J83B-H004 (112750kHz)、J83B-H005 (119250kHz)、ISDBC-C52 (399000kHz)
export FAKEPTX_DEVICE=$DEV
export FAKEPTX_LOCK_KHZ=112750,119250,399000
export FAKEPTX_TSMF_STREAMS=2

passed=0
failed=0

pass() { passed=$((passed + 1)); echo "ok   $1"; }
fail() { failed=$((failed + 1)); echo "FAIL $1"; [ -n "${2:-}" ] && [ -f "$2" ] && sed 's/^/     | /' "$2"; }

[ -x "$RECPT1" ] && [ -x "$RECPT1CTL" ] || { echo "build recpt1 first"; exit 2; }

$CC $CPPFLAGS -O2 -o "$WORK/channel_test" "$TOP/test/channel_test.c" "$SRC/recpt1core.o" -lm -pthread || exit 2
# open() と open64() を別々に差し替えるため、_FILE_OFFSET_BITS=64 を付けずにビルドする
$CC -I"$SRC" -Wall -Werror -O2 -fPIC -shared -o "$WORK/fakeptx.so" "$TOP/test/fakeptx.c" -ldl || exit 2

echo "== channel names"
if "$WORK/channel_test" > "$WORK/channel.log"; then
    pass "searchrecoff ($(grep -c '^ok' "$WORK/channel.log") names)"
else
    fail "searchrecoff" "$WORK/channel.log"
fi

now_ms() { echo $(($(date +%s%N) / 1000000)); }

# 偽のデバイスで recpt1 を動かす。結果は $WORK/<name>.{ts,log,stats} に書き出す
start_rec() {
    name=$1; shift
    FAKEPTX_STATS=$WORK/$name.stats LD_PRELOAD=$WORK/fakeptx.so \
        "$RECPT1" --device $DEV "$@" "$WORK/$name.ts" > "$WORK/$name.log" 2>&1 &
    REC_PID=$!
    REC_START=$(now_ms)
}

# recpt1 の終了を待ち、終了コードと所要時間 (ms) を REC_EXIT と REC_MS に入れる
# 終わらない場合は SIGKILL で止め、REC_EXIT を hang にする
wait_rec() {
    limit=$1
    t=0
    while kill -0 $REC_PID 2>/dev/null && [ $t -lt $((limit * 10)) ]; do
        sleep 0.1
        t=$((t + 1))
    done
    if kill -0 $REC_PID 2>/dev/null; then
        kill -KILL $REC_PID
        wait $REC_PID 2>/dev/null
        REC_EXIT=hang
    else
        wait $REC_PID
        REC_EXIT=$?
    fi
    REC_MS=$(($(now_ms) - REC_START))
}

ts_ok() {
    size=$(stat -c %s "$WORK/$1.ts" 2>/dev/null || echo 0)
    [ "$size" -gt 0 ] && [ $((size % 188)) -eq 0 ]
}

stat_of() { sed -n "s/^$2=//p" "$WORK/$1.stats" 2>/dev/null; }

ctl() { "$RECPT1CTL" --pid $REC_PID "$@" > /dev/null 2>&1; }

echo "== recording"
start_rec normal J83B-H004 3
wait_rec 10
if [ "$REC_EXIT" = 0 ] && ts_ok normal; then pass "J.83B recording exits 0"; else fail "J.83B recording: exit=$REC_EXIT" "$WORK/normal.log"; fi

start_rec isdbc ISDBC-C52_1 2
wait_rec 10
if [ "$REC_EXIT" = 0 ] && ts_ok isdbc; then pass "ISDB-C TSMF recording exits 0"; else fail "ISDB-C recording: exit=$REC_EXIT" "$WORK/isdbc.log"; fi

start_rec ground 17 2
wait_rec 10
if [ "$REC_EXIT" = 0 ] && ts_ok ground; then pass "ISDB-T recording exits 0"; else fail "ISDB-T recording: exit=$REC_EXIT" "$WORK/ground.log"; fi

start_rec sigint J83B-H004 -
sleep 1.5
kill -INT $REC_PID
wait_rec 10
if [ "$REC_EXIT" = 0 ] && ts_ok sigint; then pass "SIGINT exits 0"; else fail "SIGINT: exit=$REC_EXIT" "$WORK/sigint.log"; fi

echo "== tuning failures at start"
start_rec unlocked J83B-H006 10
wait_rec 10
if [ "$REC_EXIT" = 1 ] && grep -q "No signal was locked" "$WORK/unlocked.log"; then pass "unlocked carrier exits 1"; else fail "unlocked carrier: exit=$REC_EXIT" "$WORK/unlocked.log"; fi

start_rec nostream ISDBC-C52_2 10
wait_rec 10
if [ "$REC_EXIT" = 1 ] && grep -q "TSMF" "$WORK/nostream.log"; then pass "missing TSMF stream exits 1"; else fail "missing TSMF stream: exit=$REC_EXIT" "$WORK/nostream.log"; fi

FAKEPTX_STATS=$WORK/nodev.stats "$RECPT1" J83B-H004 3 "$WORK/nodev.ts" > "$WORK/nodev.log" 2>&1
e=$?
if [ $e = 1 ] && grep -q "need --device" "$WORK/nodev.log"; then pass "J.83B without --device exits 1"; else fail "J.83B without --device: exit=$e" "$WORK/nodev.log"; fi

echo "== disconnect"
# USB の切断で read() が EIO を返したら、録画時間を待たずに終了コード 1 で終える
export FAKEPTX_EIO_AFTER_MS=1000
for ch in J83B-H004 17; do
    start_rec eio $ch 30
    wait_rec 10
    if [ "$REC_EXIT" = 1 ] && [ $REC_MS -lt 5000 ] && grep -q "Tuner read error" "$WORK/eio.log"; then
        pass "$ch: EIO stops the recording with exit 1 (${REC_MS}ms)"
    else
        fail "$ch: EIO: exit=$REC_EXIT ${REC_MS}ms" "$WORK/eio.log"
    fi
done
unset FAKEPTX_EIO_AFTER_MS

echo "== recpt1ctl"
start_rec switch J83B-H004 4
sleep 1
ctl --channel J83B-H005
wait_rec 15
if [ "$REC_EXIT" = 0 ] && ts_ok switch && [ "$(stat_of switch tunes)" = 2 ]; then pass "J.83B to J.83B switch exits 0"; else fail "J.83B switch: exit=$REC_EXIT tunes=$(stat_of switch tunes)" "$WORK/switch.log"; fi

# 選局の切り替えに失敗したら、受信が止まったまま録画時間の終わりまで待たずに終了コード 1 で終える
start_rec switchfail J83B-H004 20
sleep 1
ctl --channel J83B-H006
wait_rec 30
if [ "$REC_EXIT" = 1 ] && [ $REC_MS -lt 5000 ] && grep -q "Channel change failed" "$WORK/switchfail.log"; then
    pass "failed switch stops the recording with exit 1 (${REC_MS}ms)"
else
    fail "failed switch: exit=$REC_EXIT ${REC_MS}ms" "$WORK/switchfail.log"
fi

start_rec switchnostream ISDBC-C52_1 20
sleep 1
ctl --channel ISDBC-C52_2
wait_rec 30
if [ "$REC_EXIT" = 1 ] && [ $REC_MS -lt 5000 ]; then pass "switch to a missing TSMF stream exits 1"; else fail "switch to a missing TSMF stream: exit=$REC_EXIT ${REC_MS}ms" "$WORK/switchnostream.log"; fi

# 名前の誤りは受信を止める前に判断できるため、元のチャンネルの録画を続ける
# recpt1 は録画時間を秒単位の時刻で数えるため、6 秒の録画は 5 秒過ぎから終わりうる
start_rec switchinvalid J83B-H004 6
sleep 1
ctl --channel J83B-H999
wait_rec 15
if [ "$REC_EXIT" = 0 ] && [ $REC_MS -ge 4500 ] && [ "$(stat_of switchinvalid tunes)" = 1 ] && grep -q "Invalid Channel" "$WORK/switchinvalid.log"; then
    pass "invalid name keeps recording"
else
    fail "invalid name: exit=$REC_EXIT ${REC_MS}ms tunes=$(stat_of switchinvalid tunes)" "$WORK/switchinvalid.log"
fi

# 放送方式をまたぐ切り替えでは、閉じる処理が終わるまで px4_drv が EALREADY を返すため、開き直しを繰り返す
export FAKEPTX_BUSY_MS=300
start_rec cross J83B-H004 6
sleep 1
ctl --channel 17
sleep 2
ctl --channel J83B-H005
wait_rec 20
unset FAKEPTX_BUSY_MS
if [ "$REC_EXIT" = 0 ] && ts_ok cross && [ "$(stat_of cross opens)" = 3 ] && [ "$(stat_of cross busy_rejects)" -gt 0 ]; then
    pass "cross-system switch reopens --device (opens=3, busy=$(stat_of cross busy_rejects))"
else
    fail "cross-system switch: exit=$REC_EXIT opens=$(stat_of cross opens) busy=$(stat_of cross busy_rejects)" "$WORK/cross.log"
fi

# 受信を止めている間の read() は待たずに 0 を返すため、recpt1 は待ってから読み直す
# 2ms の待ちなら 1 秒の選局の間に 500 回程度で、待たない場合の数万回と区別できる
export FAKEPTX_TUNE_MS=1000
start_rec busy J83B-H004 5
sleep 1
ctl --channel J83B-H005
wait_rec 20
unset FAKEPTX_TUNE_MS
reads=$(stat_of busy stopped_reads)
if [ "$REC_EXIT" = 0 ] && [ -n "$reads" ] && [ "$reads" -lt 2000 ]; then pass "reads while stopped are paced ($reads during a 1s tune)"; else fail "reads while stopped: exit=$REC_EXIT stopped_reads=$reads" "$WORK/busy.log"; fi

echo "$passed passed, $failed failed"
[ $failed -eq 0 ]
