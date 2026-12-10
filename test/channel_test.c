/* searchrecoff() のチャンネル名の解釈を、実機なしで確かめる試験
 * ISDB-C の周波数は px4_drv の driver/isdbc_channel.h、J.83 Annex B の周波数は H001 = 93.25MHz から 6.5MHz 刻みの表と照らし合わせる
 * 地デジと BS/CS の名前は、既存の表と TSID 指定の解釈が変わらないことを確かめる */
#include <stdio.h>
#include <string.h>
#include "recpt1core.h"

struct expect {
    const char *name;
    int type;
    int set_freq;
    int add_freq;
};

static const struct expect valid[] = {
    /* 地デジ (CATV パススルーを含む) と BS/CS は、既存の表のまま */
    { "13",           CHTYPE_GROUND,     63,     0 },
    { "62",           CHTYPE_GROUND,     112,    0 },
    { "C13",          CHTYPE_GROUND,     3,      0 },
    { "C63",          CHTYPE_GROUND,     62,     0 },
    { "101",          CHTYPE_SATELLITE,  7,      0 },
    { "CS2",          CHTYPE_SATELLITE,  12,     0 },
    { "CS24",         CHTYPE_SATELLITE,  23,     0 },
    { "BS15_0",       CHTYPE_SATELLITE,  7,      0 },
    { "BS1_2",        CHTYPE_SATELLITE,  0,      2 },
    { "0x4010",       CHTYPE_SATELLITE,  0,      0x4010 },
    { "16433",        CHTYPE_SATELLITE,  1,      16433 },

    /* J.83 Annex B: set_freq は中心周波数 (kHz) */
    { "J83B-H001",    CHTYPE_J83B,       93250,  0 },
    { "J83B-H004",    CHTYPE_J83B,       112750, 0 },
    { "J83B-H007",    CHTYPE_J83B,       132250, 0 },
    { "J83B-H105",    CHTYPE_J83B,       769250, 0 },
    { "J83B-374950",  CHTYPE_J83B,       374950, 0 },

    /* ISDB-C: set_freq は中心周波数 (kHz)、add_freq は TSMF の TS 番号 */
    { "ISDBC-1",      CHTYPE_ISDBC,      93000,  0 },
    { "ISDBC-3",      CHTYPE_ISDBC,      105000, 0 },
    { "ISDBC-C13",    CHTYPE_ISDBC,      111000, 0 },
    /* ARIB STD-B21 付属10 のとおり、C22ch と VHF 4-7ch だけ 2MHz 高い */
    { "ISDBC-C22",    CHTYPE_ISDBC,      167000, 0 },
    { "ISDBC-4",      CHTYPE_ISDBC,      173000, 0 },
    { "ISDBC-7",      CHTYPE_ISDBC,      191000, 0 },
    { "ISDBC-8",      CHTYPE_ISDBC,      195000, 0 },
    { "ISDBC-12",     CHTYPE_ISDBC,      219000, 0 },
    { "ISDBC-C23",    CHTYPE_ISDBC,      225000, 0 },
    { "ISDBC-C63",    CHTYPE_ISDBC,      465000, 0 },
    { "ISDBC-13",     CHTYPE_ISDBC,      473000, 0 },
    { "ISDBC-62",     CHTYPE_ISDBC,      767000, 0 },
    { "ISDBC-C52_1",  CHTYPE_ISDBC,      399000, 1 },
    { "ISDBC-C52_14", CHTYPE_ISDBC,      399000, 14 },
};

static const char *invalid[] = {
    "ISDBC-", "ISDBC-C", "ISDBC-0", "ISDBC-63", "ISDBC-C12", "ISDBC-C64",
    "ISDBC-C52_", "ISDBC-C52_15", "ISDBC-C52_1x", "ISDBC-C52x", "ISDBC-C0013000000000000",
    "J83B-", "J83B-H", "J83B-H000", "J83B-H106", "J83B-H04", "J83B-H0044",
    "J83B-abc", "J83B-0", "J83B-12x", "J83B-99999999999",
    "BS2_0", "BS15_8", "XYZ",
};

int
main(void)
{
    int failures = 0;
    size_t i;

    for(i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        char name[64];
        ISDB_T_FREQ_CONV_TABLE *t;

        /* searchrecoff() は引数を書き換えないが、const を受け付けないため複製を渡す */
        snprintf(name, sizeof(name), "%s", valid[i].name);
        t = searchrecoff(name);
        if(!t) {
            printf("FAIL %s: not found\n", valid[i].name);
            failures++;
            continue;
        }
        if(t->type != valid[i].type || t->set_freq != valid[i].set_freq ||
           t->add_freq != valid[i].add_freq) {
            printf("FAIL %s: type=%d set_freq=%d add_freq=%d, expected type=%d set_freq=%d add_freq=%d\n",
                   valid[i].name, t->type, t->set_freq, t->add_freq,
                   valid[i].type, valid[i].set_freq, valid[i].add_freq);
            failures++;
            continue;
        }
        /* recpt1ctl は parm_freq との比較で同じチャンネルへの切り替えを省くため、ISDB-C と J.83B は指定した名前を保つ */
        if(IS_PTXT_CHTYPE(t->type) && strcmp(t->parm_freq, valid[i].name)) {
            printf("FAIL %s: parm_freq=%s\n", valid[i].name, t->parm_freq);
            failures++;
            continue;
        }
        printf("ok   %s\n", valid[i].name);
    }

    for(i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        char name[64];

        snprintf(name, sizeof(name), "%s", invalid[i]);
        if(searchrecoff(name)) {
            printf("FAIL %s: accepted\n", invalid[i]);
            failures++;
        }
        else {
            printf("ok   %s (rejected)\n", invalid[i]);
        }
    }

    printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
