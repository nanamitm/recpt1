#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "recpt1core.h"
#include "version.h"
#include "pt1_dev.h"

#define ISDB_T_NODE_LIMIT 24        // 32:ARIB limit 24:program maximum
#define ISDB_T_SLOT_LIMIT 8

/* globals */
boolean f_exit = FALSE;
char  bs_channel_buf[20];
ISDB_T_FREQ_CONV_TABLE isdb_t_conv_set = { 0, CHTYPE_SATELLITE, 0, bs_channel_buf };
/* ISDB-C と J.83B では、set_freq に中心周波数 (kHz)、add_freq に TSMF の TS 番号を入れる */
char  cable_channel_buf[32];
ISDB_T_FREQ_CONV_TABLE cable_conv_set = { 0, CHTYPE_J83B, 0, cable_channel_buf };

/* px4_drv の TSMF で選べる TS 番号の最大値 (driver/tsmf.h の TSMF_STREAM_MAX) */
#define TSMF_STREAM_MAX 14

/* 10 進数だけの文字列を読み、桁がない・数字以外を含む・max を超える場合は -1 を返す */
static long
parse_decimal(const char *s, long max)
{
    long value = 0;

    if(!isdigit((unsigned char)*s))
        return -1;
    while(isdigit((unsigned char)*s)) {
        value = value * 10 + (*s++ - '0');
        if(value > max)
            return -1;
    }
    return (*s == '\0') ? value : -1;
}

/* ISDB-C の物理チャンネル番号 (PTX_SET_CHANNEL と同じ 0〜112) を中心周波数 (kHz) に変換する
 * px4_drv の driver/isdbc_channel.h と同じ表で、地上波と異なり 1/7MHz を加えない */
static int
isdbc_channel_to_khz(int ch)
{
    /* VHF 1-3ch, CATV C13-22ch, VHF 4-12ch, CATV C23-63ch */
    if(ch >= 0 && ch <= 62) {
        /* ARIB STD-B21 付属10 のとおり、帯域が 2MHz ずれている C22ch と VHF 4-7ch だけ 2MHz を加える */
        if(ch >= 12 && ch <= 16)
            return 93000 + ch * 6000 + 2000;
        return 93000 + ch * 6000;
    }
    /* UHF 13-62ch */
    if(ch >= 63 && ch <= 112)
        return 95000 + ch * 6000;
    return -1;
}

/* ISDBC-C13〜C63 / ISDBC-1〜12 (VHF) / ISDBC-13〜62 (UHF) と、省略できる _<TSMF の TS 番号> を読む */
static ISDB_T_FREQ_CONV_TABLE *
search_isdbc(char *channel)
{
    char name[16];
    char *p = channel + strlen("ISDBC-");
    char *stream_sep;
    boolean catv = FALSE;
    long ch, stream = 0;
    int freq_no, khz;

    if(*p == 'C') {
        catv = TRUE;
        p++;
    }
    if(strlen(p) >= sizeof(name))
        return NULL;
    strcpy(name, p);
    stream_sep = strchr(name, '_');
    if(stream_sep) {
        *stream_sep = '\0';
        stream = parse_decimal(stream_sep + 1, TSMF_STREAM_MAX);
        if(stream < 0)
            return NULL;
    }
    ch = parse_decimal(name, 63);
    if(ch < 0)
        return NULL;

    if(catv && ch >= 13 && ch <= 22)
        freq_no = ch - 10;
    else if(catv && ch >= 23 && ch <= 63)
        freq_no = ch - 1;
    else if(!catv && ch >= 1 && ch <= 3)
        freq_no = ch - 1;
    else if(!catv && ch >= 4 && ch <= 12)
        freq_no = ch + 9;
    else if(!catv && ch >= 13 && ch <= 62)
        freq_no = ch + 50;
    else
        return NULL;

    khz = isdbc_channel_to_khz(freq_no);
    if(khz < 0)
        return NULL;

    cable_conv_set.type = CHTYPE_ISDBC;
    cable_conv_set.set_freq = khz;
    cable_conv_set.add_freq = stream;
    snprintf(cable_channel_buf, sizeof(cable_channel_buf), "%s", channel);
    return &cable_conv_set;
}

/* J83B-H001〜H105 (H001 は 93.25MHz、以降 6.5MHz 刻み) か、J83B-<中心周波数 (kHz)> を読む
 * 地域によって 6.5MHz 刻みからずれた周波数で送られる搬送波があるため、周波数での指定も受け付ける */
static ISDB_T_FREQ_CONV_TABLE *
search_j83b(char *channel)
{
    char *p = channel + strlen("J83B-");
    long khz;

    if(*p == 'H') {
        long ch;

        if(strlen(p + 1) != 3)
            return NULL;
        ch = parse_decimal(p + 1, 105);
        if(ch < 1)
            return NULL;
        khz = 93250 + (ch - 1) * 6500;
    }
    else {
        /* 周波数がチューナーで扱える範囲かは、ドライバーが判断する */
        khz = parse_decimal(p, 4000000);
        if(khz < 1)
            return NULL;
    }

    cable_conv_set.type = CHTYPE_J83B;
    cable_conv_set.set_freq = khz;
    cable_conv_set.add_freq = 0;
    snprintf(cable_channel_buf, sizeof(cable_channel_buf), "%s", channel);
    return &cable_conv_set;
}

/* ISDB-C と J.83B を PTXT_SET_PARAMS と PTXT_TUNE で選局し、失敗したら -errno を返す */
int
tune_ptxt(int fd, const ISDB_T_FREQ_CONV_TABLE *table)
{
    struct ptxt_additional_param prop;
    struct ptxt_params params;

    memset(&params, 0, sizeof(params));
    params.system = (table->type == CHTYPE_ISDBC) ? PTX_ISDB_C_SYSTEM : PTX_J83B_SYSTEM;
    params.freq = table->set_freq;
    /* J.83B は TSMF を使わないため、TS 番号は ISDB-C だけで渡す */
    if(table->type == CHTYPE_ISDBC) {
        prop.prop = PTXT_TSMF_STREAM_PARAM;
        prop.data = table->add_freq;
        params.num_prop = 1;
        params.prop = (__u64)(uintptr_t)&prop;
    }

    if(ioctl(fd, PTXT_SET_PARAMS, &params) < 0 || ioctl(fd, PTXT_TUNE, 0) < 0)
        return -errno;
    return 0;
}

/* --device のデバイスを開く
 * px4_drv のデバイスファイルは同時に1つしか開けず、recpt1ctl での選局の切り替えで閉じた直後は、読み出し中の read() が戻るまで
 * 閉じる処理が終わらず EALREADY を返すため、2秒を期限に開き直す */
static int
open_tuner_device(const char *device)
{
    struct timespec now, deadline;
    int fd;

    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += 2;
    while((fd = open(device, O_RDONLY)) < 0 && (errno == EALREADY || errno == EBUSY)) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        if(now.tv_sec > deadline.tv_sec ||
           (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
            break;
        usleep(20000);
    }
    return fd;
}

/* px4_drv は、ロックしない搬送波を EAGAIN、指定した番号の TS がない搬送波を ENODATA で返す */
void
print_ptxt_error(int err, const ISDB_T_FREQ_CONV_TABLE *table, const char *device)
{
    const char *dev = device ? device : "";

    switch(err) {
    case -EAGAIN:
        fprintf(stderr, "No signal was locked at %d kHz: %s\n", table->set_freq, dev);
        break;
    case -ENODATA:
        fprintf(stderr, "TSMF stream %d does not exist in this carrier: %s\n", table->add_freq, dev);
        break;
    case -ENOTTY:
    case -ENOSYS:
    case -EINVAL:
        fprintf(stderr, "This device or driver does not support %s at %d kHz: %s\n",
                table->type == CHTYPE_ISDBC ? "ISDB-C" : "J.83B", table->set_freq, dev);
        break;
    default:
        fprintf(stderr, "Cannot tune to the specified channel: %s: %s\n", strerror(-err), dev);
        break;
    }
}


#if 0
/* lookup frequency conversion table*/
ISDB_T_FREQ_CONV_TABLE *
searchrecoff(char *channel)
{
    int lp;

    for(lp = 0; isdb_t_conv_table[lp].parm_freq != NULL; lp++) {
        /* return entry number in the table when strings match and
         * lengths are same. */
        if((memcmp(isdb_t_conv_table[lp].parm_freq, channel,
                   strlen(channel)) == 0) &&
           (strlen(channel) == strlen(isdb_t_conv_table[lp].parm_freq))) {
            return &isdb_t_conv_table[lp];
        }
    }
    return NULL;
}
#endif

/* lookup frequency conversion table*/
ISDB_T_FREQ_CONV_TABLE *
searchrecoff(char *channel)
{
    int lp;
    long tsid = 0xffff;
    long network_id;

    if(strncmp(channel, "ISDBC-", strlen("ISDBC-")) == 0)
        return search_isdbc(channel);
    if(strncmp(channel, "J83B-", strlen("J83B-")) == 0)
        return search_j83b(channel);

    if(channel[0] == '0' && channel[1] == 'x') {
        char *end;
        tsid = strtol(channel + 2, &end, 16);
        if (end != channel + strlen(channel)) {
            tsid = 0xffff;
        }
    } else if(isdigit(channel[0])) {
        char *end;
        tsid = strtol(channel, &end, 10);
        if (end != channel + strlen(channel)) {
            tsid = 0xffff;
        }
    }

    network_id = tsid >> 12;
    if(tsid != 0xffff && network_id == 4) {
        /* BS */
        long transponder = (tsid >> 4) & 0x1f;
        if((transponder % 2) == 1 && transponder >= 1 && transponder <= 23) {
            isdb_t_conv_set.set_freq = transponder / 2;
            isdb_t_conv_set.add_freq = tsid;
            return &isdb_t_conv_set;
        }
    } else if(tsid != 0xffff && (network_id == 6 || network_id == 7)) {
        /* CS */
        long transponder = (tsid >> 4) & 0x1f;
        if((transponder % 2) == 0 && transponder >= 2 && transponder <= 26) {
            isdb_t_conv_set.set_freq = transponder / 2 + 11;
            isdb_t_conv_set.add_freq = tsid;
            return &isdb_t_conv_set;
        }
    }

    if(channel[0] == 'B' && channel[1] == 'S') {
        int node = 0;
        int slot = 0;
        char *bs_ch;

        bs_ch = channel + 2;
        while(isdigit(*bs_ch)) {
            node *= 10;
            node += *bs_ch++ - '0';
        }
        if(*bs_ch == '_' && (node&0x01) && node < ISDB_T_NODE_LIMIT) {
            if(isdigit(*++bs_ch)) {
                slot = *bs_ch - '0';
                if(*++bs_ch == '\0' && slot < ISDB_T_SLOT_LIMIT) {
                    isdb_t_conv_set.set_freq = node / 2;
                    isdb_t_conv_set.add_freq = slot;
                    snprintf(bs_channel_buf, sizeof(bs_channel_buf), "BS%d_%d", node, slot);
                    return &isdb_t_conv_set;
                }
            }
        }
        return NULL;
    }
    for(lp = 0; isdb_t_conv_table[lp].parm_freq != NULL; lp++) {
        /* return entry number in the table when strings match and
         * lengths are same. */
        if((memcmp(isdb_t_conv_table[lp].parm_freq, channel,
                   strlen(channel)) == 0) &&
           (strlen(channel) == strlen(isdb_t_conv_table[lp].parm_freq))) {
            return &isdb_t_conv_table[lp];
        }
    }
    return NULL;
}

int
close_tuner(thread_data *tdata)
{
    int rv = 0;

    if(tdata->tfd == -1)
        return rv;

    if(tdata->table->type == CHTYPE_SATELLITE) {
        if(ioctl(tdata->tfd, PTX_DISABLE_LNB_POWER, 0) < 0) {
            rv = 1;
        }
    }
    close(tdata->tfd);
    tdata->tfd = -1;

    return rv;
}

float
getsignal_isdb_s(int signal)
{
    /* apply linear interpolation */
    static const float afLevelTable[] = {
        24.07f,    // 00    00    0        24.07dB
        24.07f,    // 10    00    4096     24.07dB
        18.61f,    // 20    00    8192     18.61dB
        15.21f,    // 30    00    12288    15.21dB
        12.50f,    // 40    00    16384    12.50dB
        10.19f,    // 50    00    20480    10.19dB
        8.140f,    // 60    00    24576    8.140dB
        6.270f,    // 70    00    28672    6.270dB
        4.550f,    // 80    00    32768    4.550dB
        3.730f,    // 88    00    34816    3.730dB
        3.630f,    // 88    FF    35071    3.630dB
        2.940f,    // 90    00    36864    2.940dB
        1.420f,    // A0    00    40960    1.420dB
        0.000f     // B0    00    45056    -0.01dB
    };

    unsigned char sigbuf[4];
    memset(sigbuf, '\0', sizeof(sigbuf));
    sigbuf[0] =  (((signal & 0xFF00) >> 8) & 0XFF);
    sigbuf[1] =  (signal & 0xFF);

    /* calculate signal level */
    if(sigbuf[0] <= 0x10U) {
        /* clipped maximum */
        return 24.07f;
    }
    else if (sigbuf[0] >= 0xB0U) {
        /* clipped minimum */
        return 0.0f;
    }
    else {
        /* linear interpolation */
        const float fMixRate =
            (float)(((unsigned short)(sigbuf[0] & 0x0FU) << 8) |
                    (unsigned short)sigbuf[0]) / 4096.0f;
        return afLevelTable[sigbuf[0] >> 4] * (1.0f - fMixRate) +
            afLevelTable[(sigbuf[0] >> 4) + 0x01U] * fMixRate;
    }
}

void
calc_cn(int fd, int type, boolean use_bell)
{
    int     rc;
    double  P;
    double  CNR;
    int bell = 0;

    if(ioctl(fd, PTX_GET_CNR, &rc) < 0) {
        fprintf(stderr, "Tuner Select Error\n");
        return ;
    }

    /* px4_drv は ISDB-C と J.83B でも、地デジと同じ PT1/PT3 互換の値を返す */
    if(type == CHTYPE_GROUND || IS_PTXT_CHTYPE(type)) {
        P = log10(5505024/(double)rc) * 10;
        CNR = (0.000024 * P * P * P * P) - (0.0016 * P * P * P) +
                    (0.0398 * P * P) + (0.5491 * P)+3.0965;
    }
    else {
        CNR = getsignal_isdb_s(rc);
    }

    if(use_bell) {
        if(CNR >= 30.0)
            bell = 3;
        else if(CNR >= 15.0 && CNR < 30.0)
            bell = 2;
        else if(CNR < 15.0)
            bell = 1;
        fprintf(stderr, "\rC/N = %fdB ", CNR);
        do_bell(bell);
    }
    else {
        fprintf(stderr, "\rC/N = %fdB", CNR);
    }
}

void
show_channels(void)
{
    FILE *f;
    char *home;
    char buf[255], filename[255];

    fprintf(stderr, "Available Channels:\n");

    home = getenv("HOME");
    sprintf(filename, "%s/.recpt1-channels", home);
    f = fopen(filename, "r");
    if(f) {
        while(fgets(buf, 255, f))
            fprintf(stderr, "%s", buf);
        fclose(f);
    }
    else
        fprintf(stderr, "13-62: Terrestrial Channels\n");

    fprintf(stderr, "BS01_0: BS朝日\n");
    fprintf(stderr, "BS01_1: BS-TBS\n");
    fprintf(stderr, "BS01_2: BSテレ東\n");
    fprintf(stderr, "BS03_0: WOWOWプライム\n");
    fprintf(stderr, "BS03_1: BSアニマックス\n");
    fprintf(stderr, "BS03_2: BS釣りビジョン\n");
    fprintf(stderr, "BS05_0: WOWOWライブ\n");
    fprintf(stderr, "BS05_1: WOWOWシネマ\n");
    fprintf(stderr, "BS09_0: BS11イレブン\n");
    fprintf(stderr, "BS09_1: BS12トゥエルビ\n");
    fprintf(stderr, "BS13_0: BS日テレ\n");
    fprintf(stderr, "BS13_1: BSフジ\n");
    fprintf(stderr, "BS13_2: 放送大学\n");
    fprintf(stderr, "BS15_0: NHKBS1\n");
    fprintf(stderr, "BS15_1: BS10スターチャンネル\n");
    fprintf(stderr, "BS15_2: BS10\n");
    fprintf(stderr, "BS19_0: J SPORTS 4\n");
    fprintf(stderr, "BS19_1: J SPORTS 1\n");
    fprintf(stderr, "BS19_2: J SPORTS 2\n");
    fprintf(stderr, "BS19_3: J SPORTS 3\n");
    fprintf(stderr, "BS21_0: WOWOWプラス\n");
    fprintf(stderr, "BS21_1: 日本映画専門ch\n");
    fprintf(stderr, "BS21_2: グリーンチャンネル\n");
    fprintf(stderr, "BS23_0: ディズニーch\n");
    fprintf(stderr, "BS23_1: BSよしもと\n");
    fprintf(stderr, "BS23_2: BS松竹東急\n");
    fprintf(stderr, "C13-C63: CATV Channels\n");
    fprintf(stderr, "CS2-CS24: CS Channels\n");
    fprintf(stderr, "ISDBC-C13-ISDBC-C63, ISDBC-1-ISDBC-62[_n]: ISDB-C Channels (--device required, _n: TSMF stream 0-14)\n");
    fprintf(stderr, "J83B-H001-J83B-H105, J83B-<kHz>: J.83 Annex B Channels (--device required)\n");
}


#if 0
int
parse_time(char *rectimestr, thread_data *tdata)
{
    /* indefinite */
    if(!strcmp("-", rectimestr)) {
        tdata->indefinite = TRUE;
        tdata->recsec = -1;
        return 0;
    }
    /* colon */
    else if(strchr(rectimestr, ':')) {
        int n1, n2, n3;
        if(sscanf(rectimestr, "%d:%d:%d", &n1, &n2, &n3) == 3)
            tdata->recsec = n1 * 3600 + n2 * 60 + n3;
        else if(sscanf(rectimestr, "%d:%d", &n1, &n2) == 2)
            tdata->recsec = n1 * 3600 + n2 * 60;
        else
            return 1;
        return 0;
    }
    /* HMS */
    else {
        char *tmpstr;
        char *p1, *p2;
        int  flag;

        if( *rectimestr == '-' ){
            rectimestr++;
            flag = 1;
        }else
            flag = 0;
        tmpstr = strdup(rectimestr);
        p1 = tmpstr;
        while(*p1 && !isdigit(*p1))
            p1++;

        /* hour */
        if((p2 = strchr(p1, 'H')) || (p2 = strchr(p1, 'h'))) {
            *p2 = '\0';
            tdata->recsec += atoi(p1) * 3600;
            p1 = p2 + 1;
            while(*p1 && !isdigit(*p1))
                p1++;
        }

        /* minute */
        if((p2 = strchr(p1, 'M')) || (p2 = strchr(p1, 'm'))) {
            *p2 = '\0';
            tdata->recsec += atoi(p1) * 60;
            p1 = p2 + 1;
            while(*p1 && !isdigit(*p1))
                p1++;
        }

        /* second */
        tdata->recsec += atoi(p1);
        if( flag )
            *recsec *= -1;

        free(tmpstr);
        return 0;
    } /* else */

    return 1; /* unsuccessful */
}
#endif

int
parse_time(char *rectimestr, int *recsec)
{
    /* indefinite */
    if(!strcmp("-", rectimestr)) {
        *recsec = -1;
        return 0;
    }
    /* colon */
    else if(strchr(rectimestr, ':')) {
        int n1, n2, n3;
        if(sscanf(rectimestr, "%d:%d:%d", &n1, &n2, &n3) == 3)
            *recsec = n1 * 3600 + n2 * 60 + n3;
        else if(sscanf(rectimestr, "%d:%d", &n1, &n2) == 2)
            *recsec = n1 * 3600 + n2 * 60;
        else
            return 1; /* unsuccessful */

        return 0;
    }
    /* HMS */
    else {
        char *tmpstr;
        char *p1, *p2;
        int  flag;

        if( *rectimestr == '-' ){
            rectimestr++;
            flag = 1;
        }else
            flag = 0;
        tmpstr = strdup(rectimestr);
        p1 = tmpstr;
        while(*p1 && !isdigit(*p1))
            p1++;

        /* hour */
        if((p2 = strchr(p1, 'H')) || (p2 = strchr(p1, 'h'))) {
            *p2 = '\0';
            *recsec += atoi(p1) * 3600;
            p1 = p2 + 1;
            while(*p1 && !isdigit(*p1))
                p1++;
        }

        /* minute */
        if((p2 = strchr(p1, 'M')) || (p2 = strchr(p1, 'm'))) {
            *p2 = '\0';
            *recsec += atoi(p1) * 60;
            p1 = p2 + 1;
            while(*p1 && !isdigit(*p1))
                p1++;
        }

        /* second */
        *recsec += atoi(p1);
        if( flag )
            *recsec *= -1;

        free(tmpstr);

        return 0;
    } /* else */

    return 1; /* unsuccessful */
}

void
do_bell(int bell)
{
    int i;
    for(i=0; i < bell; i++) {
        fprintf(stderr, "\a");
        usleep(400000);
    }
}

/* from checksignal.c */
int
tune(char *channel, thread_data *tdata, char *device)
{
    char **tuner;
    int num_devs;
    int lp;
    struct ptx_freq freq;
    enum ptx_system_type system;

    /* get channel */
    tdata->table = searchrecoff(channel);
    if(tdata->table == NULL) {
        fprintf(stderr, "Invalid Channel: %s\n", channel);
        return 1;
    }

    freq.freq_no = tdata->table->set_freq;
    freq.slot = tdata->table->add_freq;

    /* ISDB-C と J.83B に対応するデバイスは限られ、自動選択の一覧 (地デジ用と BS 用) からは選べないため、デバイスの指定を必須にする */
    if(IS_PTXT_CHTYPE(tdata->table->type) && !device) {
        fprintf(stderr, "ISDB-C and J.83B channels need --device: %s\n", channel);
        return 1;
    }

    /* open tuner */
    /* case 1: specified tuner device */
    if(device) {
        tdata->device = device;
        tdata->tfd = open_tuner_device(device);
        if(tdata->tfd < 0) {
            fprintf(stderr, "Cannot open tuner device: %s\n", device);
            return 1;
        }

        if(IS_PTXT_CHTYPE(tdata->table->type)) {
            int err;

            /* 信号がないあいだだけ選局を繰り返し、TS 番号の誤りや非対応のデバイスは繰り返しても直らないため失敗させる */
            while((err = tune_ptxt(tdata->tfd, tdata->table)) < 0) {
                if(tdata->tune_persistent && err == -EAGAIN) {
                    if(f_exit) {
                        close_tuner(tdata);
                        return 1;
                    }
                    fprintf(stderr, "No signal. Still trying: %s\n", device);
                    continue;
                }
                print_ptxt_error(err, tdata->table, device);
                close(tdata->tfd);
                tdata->tfd = -1;
                return 1;
            }
            fprintf(stderr, "device = %s\n", device);
            goto tuned;
        }

        /* power on LNB */
        if(tdata->table->type == CHTYPE_SATELLITE) {
            if(ioctl(tdata->tfd, PTX_ENABLE_LNB_POWER, tdata->lnb) < 0) {
                fprintf(stderr, "Power on LNB failed: %s\n", device);
            }
        }

        /* set system mode */
        if(tdata->table->type == CHTYPE_SATELLITE) {
            system = PTX_ISDB_S_SYSTEM;
            if(ioctl(tdata->tfd, PTX_SET_SYSTEM_MODE, system) < 0) {
                fprintf(stderr, "Set ISDB-S Mode failed: %s\n", device);
            }
        } else if (tdata->table->type == CHTYPE_GROUND) {
            system = PTX_ISDB_T_SYSTEM;
            if(ioctl(tdata->tfd, PTX_SET_SYSTEM_MODE, system) < 0) {
                fprintf(stderr, "Set ISDB-T Mode failed: %s\n", device);
            }
        }

        /* tune to specified channel */
        while(ioctl(tdata->tfd, PTX_SET_CHANNEL, &freq) < 0) {
            if(tdata->tune_persistent) {
                if(f_exit) {
                    close_tuner(tdata);
                    return 1;
                }
                fprintf(stderr, "No signal. Still trying: %s\n", device);
            }
            else {
                close(tdata->tfd);
                fprintf(stderr, "Cannot tune to the specified channel: %s\n", device);
                return 1;
            }
        }

        fprintf(stderr, "device = %s\n", device);
    }
    else {
        /* case 2: loop around available devices */
        if(tdata->table->type == CHTYPE_SATELLITE) {
            tuner = bsdev;
            num_devs = NUM_BSDEV;
        }
        else {
            tuner = isdb_t_dev;
            num_devs = NUM_ISDB_T_DEV;
        }

        for(lp = 0; lp < num_devs; lp++) {
            int count = 0;

            tdata->tfd = open(tuner[lp], O_RDONLY);
            if(tdata->tfd >= 0) {
                /* power on LNB */
                if(tdata->table->type == CHTYPE_SATELLITE) {
                    if(ioctl(tdata->tfd, PTX_ENABLE_LNB_POWER, tdata->lnb) < 0) {
                        fprintf(stderr, "Warning: Power on LNB failed: %s\n", tuner[lp]);
                    }
                }

                /* set system mode */
                if(tdata->table->type == CHTYPE_SATELLITE) {
                    system = PTX_ISDB_S_SYSTEM;
                    if(ioctl(tdata->tfd, PTX_SET_SYSTEM_MODE, system) < 0) {
                        fprintf(stderr, "Set ISDB-S Mode failed: %s\n", tuner[lp]);
                    }
                } else if (tdata->table->type == CHTYPE_GROUND) {
                    system = PTX_ISDB_T_SYSTEM;
                    if(ioctl(tdata->tfd, PTX_SET_SYSTEM_MODE, system) < 0) {
                        fprintf(stderr, "Set ISDB-T Mode failed: %s\n", tuner[lp]);
                    }
                }

                /* tune to specified channel */
                if(tdata->tune_persistent) {
                    while(ioctl(tdata->tfd, PTX_SET_CHANNEL, &freq) < 0 &&
                          count < MAX_RETRY) {
                        if(f_exit) {
                            close_tuner(tdata);
                            return 1;
                        }
                        fprintf(stderr, "No signal. Still trying: %s\n", tuner[lp]);
                        count++;
                    }

                    if(count >= MAX_RETRY) {
                        close_tuner(tdata);
                        count = 0;
                        continue;
                    }
                } /* tune_persistent */
                else {
                    if(ioctl(tdata->tfd, PTX_SET_CHANNEL, &freq) < 0) {
                        close(tdata->tfd);
                        tdata->tfd = -1;
                        continue;
                    }
                }

                fprintf(stderr, "device = %s\n", tuner[lp]);
                break; /* found suitable tuner */
            }
        }

        /* all tuners cannot be used */
        if(tdata->tfd < 0) {
            fprintf(stderr, "Cannot tune to the specified channel\n");
            return 1;
        }
    }

tuned:
    if(!tdata->tune_persistent) {
        /* show signal strength */
        calc_cn(tdata->tfd, tdata->table->type, FALSE);
    }

    return 0; /* success */
}


#if 0
/* from recpt1.c */
int
tune(char *channel, thread_data *tdata, char *device)
{
    char **tuner;
    int num_devs;
    int lp;
    FREQUENCY freq;

    /* get channel */
    tdata->table = searchrecoff(channel);
    if(tdata->table == NULL) {
        fprintf(stderr, "Invalid Channel: %s\n", channel);
        return 1;
    }

    freq.frequencyno = tdata->table->set_freq;
    freq.slot = tdata->table->add_freq;

    /* open tuner */
    /* case 1: specified tuner device */
    if(device) {
        tdata->tfd = open(device, O_RDONLY);
        if(tdata->tfd < 0) {
            fprintf(stderr, "Cannot open tuner device: %s\n", device);
            return 1;
        }

        /* power on LNB */
        if(tdata->table->type == CHTYPE_SATELLITE) {
            if(ioctl(tdata->tfd, LNB_ENABLE, tdata->lnb) < 0) {
                fprintf(stderr, "Power on LNB failed: %s\n", device);
            }
        }

        /* tune to specified channel */
        if(ioctl(tdata->tfd, SET_CHANNEL, &freq) < 0) {
            close(tdata->tfd);
            fprintf(stderr, "Cannot tune to the specified channel: %s\n", device);
            return 1;
        }
    }
    else {
        /* case 2: loop around available devices */
        if(tdata->table->type == CHTYPE_SATELLITE) {
            tuner = bsdev;
            num_devs = NUM_BSDEV;
        }
        else {
            tuner = isdb_t_dev;
            num_devs = NUM_ISDB_T_DEV;
        }

        for(lp = 0; lp < num_devs; lp++) {
            tdata->tfd = open(tuner[lp], O_RDONLY);
            if(tdata->tfd >= 0) {
                /* power on LNB */
                if(tdata->table->type == CHTYPE_SATELLITE) {
                    if(ioctl(tdata->tfd, LNB_ENABLE, tdata->lnb) < 0) {
                        fprintf(stderr, "Warning: Power on LNB failed: %s\n", tuner[lp]);
                    }
                }

                /* tune to specified channel */
                if(ioctl(tdata->tfd, SET_CHANNEL, &freq) < 0) {
                    close(tdata->tfd);
                    tdata->tfd = -1;
                    continue;
                }

                break; /* found suitable tuner */
            }
        }

        /* all tuners cannot be used */
        if(tdata->tfd < 0) {
            fprintf(stderr, "Cannot tune to the specified channel\n");
            return 1;
        }
    }

    /* show signal strength */
    calc_cn(tdata->tfd, tdata->table->type, FALSE);

    return 0; /* success */
}
#endif
