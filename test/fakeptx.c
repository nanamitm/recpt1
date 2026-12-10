/* recpt1 の試験用に、px4_drv の PTX デバイスファイルを真似る LD_PRELOAD ライブラリ
 * FAKEPTX_DEVICE (既定 /dev/fakeptx0) を開くと /dev/null を開いて差し替え、その fd への ioctl() と read() を px4_drv の戻り値に合わせて返す
 *
 * 環境変数
 *   FAKEPTX_DEVICE        差し替えるデバイスファイルのパス
 *   FAKEPTX_LOCK_KHZ      PTXT_TUNE でロックする中心周波数 (kHz) のカンマ区切り。ほかの周波数は EAGAIN (未ロック)
 *   FAKEPTX_TSMF_STREAMS  ISDB-C の搬送波にある TSMF の TS の数。これ以上の番号は ENODATA (既定 1)
 *   FAKEPTX_TUNE_MS       PTX_SET_CHANNEL と PTXT_TUNE にかかる時間 (既定 300)
 *   FAKEPTX_EIO_AFTER_MS  最初の受信開始からこの時間が過ぎると、USB の切断と同じく read() と ioctl() が EIO を返す
 *   FAKEPTX_BUSY_MS       閉じてからこの時間は、閉じる処理が終わっていない px4_drv と同じく open() が EALREADY を返す
 *   FAKEPTX_STATS         終了時に、受信停止中の read() の回数などを書き出すファイル
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <linux/types.h>
#include "ptx_ioctl.h"

static int fake_fd = -1;
static int streaming;
static int disconnected;
static long long first_start_ms = -1;
static long long closed_ms = -1;
static uint32_t ptxt_system, ptxt_freq, ptxt_stream;
static unsigned char cc;

/* 結果の集計 (FAKEPTX_STATS) */
static long stopped_reads, opens, busy_rejects, tunes, tune_failures;

static long long
now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long
env_long(const char *name, long def)
{
    const char *v = getenv(name);

    return (v && *v) ? strtol(v, NULL, 10) : def;
}

static const char *
device_path(void)
{
    const char *v = getenv("FAKEPTX_DEVICE");

    return (v && *v) ? v : "/dev/fakeptx0";
}

static bool
khz_locks(uint32_t khz)
{
    const char *v = getenv("FAKEPTX_LOCK_KHZ");
    char *end;

    while(v && *v) {
        if(strtoul(v, &end, 10) == khz)
            return true;
        v = (*end == ',') ? end + 1 : NULL;
    }
    return false;
}

static void
sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000 };

    nanosleep(&ts, NULL);
}

/* 受信開始から FAKEPTX_EIO_AFTER_MS が過ぎたら、切断したとみなす */
static bool
check_disconnect(void)
{
    long after = env_long("FAKEPTX_EIO_AFTER_MS", -1);

    if(!__atomic_load_n(&disconnected, __ATOMIC_SEQ_CST) && after >= 0 &&
       __atomic_load_n(&first_start_ms, __ATOMIC_SEQ_CST) >= 0 &&
       now_ms() - __atomic_load_n(&first_start_ms, __ATOMIC_SEQ_CST) >= after)
        __atomic_store_n(&disconnected, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(&disconnected, __ATOMIC_SEQ_CST);
}

static int
open_fake(const char *path, int flags)
{
    static int (*real_open)(const char *, int, ...);
    long busy = env_long("FAKEPTX_BUSY_MS", 0);
    int fd;

    if(!real_open)
        real_open = dlsym(RTLD_NEXT, "open");
    if(__atomic_load_n(&disconnected, __ATOMIC_SEQ_CST)) {
        errno = ENOENT;
        return -1;
    }
    /* px4_drv のデバイスファイルは同時に1つしか開けない */
    if(fake_fd >= 0 || (closed_ms >= 0 && now_ms() - closed_ms < busy)) {
        busy_rejects++;
        errno = EALREADY;
        return -1;
    }
    fd = real_open("/dev/null", O_RDONLY);
    if(fd >= 0) {
        fake_fd = fd;
        streaming = 0;
        opens++;
    }
    (void)path;
    (void)flags;
    return fd;
}

#define DEFINE_OPEN(name)                                               \
int name(const char *path, int flags, ...)                              \
{                                                                       \
    static int (*real)(const char *, int, ...);                         \
    mode_t mode = 0;                                                    \
    if(flags & O_CREAT) {                                               \
        va_list ap;                                                     \
        va_start(ap, flags);                                            \
        mode = va_arg(ap, mode_t);                                      \
        va_end(ap);                                                     \
    }                                                                   \
    if(!strcmp(path, device_path()))                                    \
        return open_fake(path, flags);                                  \
    if(!real)                                                           \
        real = dlsym(RTLD_NEXT, #name);                                 \
    return real(path, flags, mode);                                     \
}

DEFINE_OPEN(open)
DEFINE_OPEN(open64)

int
close(int fd)
{
    static int (*real_close)(int);

    if(!real_close)
        real_close = dlsym(RTLD_NEXT, "close");
    if(fd >= 0 && fd == fake_fd) {
        fake_fd = -1;
        streaming = 0;
        closed_ms = now_ms();
    }
    return real_close(fd);
}

/* 受信中は 188 バイトの TS パケットを返し、停止中は px4_drv と同じく待たずに 0 を返す */
static ssize_t
read_fake(void *buf, size_t count)
{
    unsigned char *p = buf;
    size_t n = count - count % 188, i;

    if(check_disconnect()) {
        errno = EIO;
        return -1;
    }
    if(!__atomic_load_n(&streaming, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&stopped_reads, 1, __ATOMIC_SEQ_CST);
        return 0;
    }
    for(i = 0; i < n; i += 188) {
        memset(p + i, 0xff, 188);
        p[i] = 0x47;
        p[i + 1] = 0x01;
        p[i + 2] = 0x00;
        p[i + 3] = 0x10 | (cc++ & 0x0f);
    }
    /* 実機の受信と同じく、データが届くまでの時間を置く */
    sleep_ms(2);
    return (ssize_t)n;
}

ssize_t
read(int fd, void *buf, size_t count)
{
    static ssize_t (*real_read)(int, void *, size_t);

    if(fd >= 0 && fd == fake_fd)
        return read_fake(buf, count);
    if(!real_read)
        real_read = dlsym(RTLD_NEXT, "read");
    return real_read(fd, buf, count);
}

/* _FORTIFY_SOURCE でビルドすると read() は __read_chk() になる */
ssize_t
__read_chk(int fd, void *buf, size_t count, size_t buflen)
{
    static ssize_t (*real_read_chk)(int, void *, size_t, size_t);

    if(fd >= 0 && fd == fake_fd)
        return read_fake(buf, count);
    if(!real_read_chk)
        real_read_chk = dlsym(RTLD_NEXT, "__read_chk");
    return real_read_chk(fd, buf, count, buflen);
}

static int
fail(int err)
{
    errno = err;
    return -1;
}

static int
ioctl_fake(unsigned long req, void *arg)
{
    if(check_disconnect())
        return fail(EIO);

    switch(req) {
    case PTX_SET_CHANNEL:
        sleep_ms(env_long("FAKEPTX_TUNE_MS", 300));
        tunes++;
        return 0;
    case PTX_START_STREAMING:
        if(__atomic_load_n(&streaming, __ATOMIC_SEQ_CST))
            return fail(EALREADY);
        if(first_start_ms < 0)
            __atomic_store_n(&first_start_ms, now_ms(), __ATOMIC_SEQ_CST);
        __atomic_store_n(&streaming, 1, __ATOMIC_SEQ_CST);
        return 0;
    case PTX_STOP_STREAMING:
        if(!__atomic_load_n(&streaming, __ATOMIC_SEQ_CST))
            return fail(EALREADY);
        __atomic_store_n(&streaming, 0, __ATOMIC_SEQ_CST);
        return 0;
    case PTX_GET_CNR:
        *(int *)arg = 10000;
        return 0;
    case PTX_ENABLE_LNB_POWER:
    case PTX_DISABLE_LNB_POWER:
    case PTX_SET_SYSTEM_MODE:
        return 0;
    case PTXT_SET_PARAMS: {
        const struct ptxt_params *params = arg;
        const struct ptxt_additional_param *prop =
            (const struct ptxt_additional_param *)(uintptr_t)params->prop;
        uint32_t i;

        if((params->system != PTX_ISDB_C_SYSTEM && params->system != PTX_J83B_SYSTEM) ||
           !params->freq || params->reserved || params->num_prop > 1)
            return fail(EINVAL);
        ptxt_stream = 0;
        for(i = 0; i < params->num_prop; i++) {
            if(prop[i].prop != PTXT_TSMF_STREAM_PARAM || params->system != PTX_ISDB_C_SYSTEM ||
               prop[i].data > 14)
                return fail(EINVAL);
            ptxt_stream = prop[i].data;
        }
        ptxt_system = params->system;
        ptxt_freq = params->freq;
        return 0;
    }
    case PTXT_TUNE:
        sleep_ms(env_long("FAKEPTX_TUNE_MS", 300));
        tunes++;
        /* px4_drv は、ロックしない搬送波を EAGAIN、指定した番号の TS がない搬送波を ENODATA で返す */
        if(!khz_locks(ptxt_freq)) {
            tune_failures++;
            return fail(EAGAIN);
        }
        if(ptxt_system == PTX_ISDB_C_SYSTEM && ptxt_stream >= (uint32_t)env_long("FAKEPTX_TSMF_STREAMS", 1)) {
            tune_failures++;
            return fail(ENODATA);
        }
        return 0;
    default:
        return fail(ENOTTY);
    }
}

int
ioctl(int fd, unsigned long req, ...)
{
    static int (*real_ioctl)(int, unsigned long, ...);
    va_list ap;
    void *arg;

    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);
    if(fd >= 0 && fd == fake_fd)
        return ioctl_fake(req, arg);
    if(!real_ioctl)
        real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    return real_ioctl(fd, req, arg);
}

__attribute__((destructor))
static void
write_stats(void)
{
    const char *path = getenv("FAKEPTX_STATS");
    FILE *f;

    if(!path || !*path)
        return;
    f = fopen(path, "w");
    if(!f)
        return;
    fprintf(f, "stopped_reads=%ld\nopens=%ld\nbusy_rejects=%ld\ntunes=%ld\ntune_failures=%ld\n",
            stopped_reads, opens, busy_rejects, tunes, tune_failures);
    fclose(f);
}
