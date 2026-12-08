#include <stddef.h>

/* 份数取值范围：配置校验和运行时共用同一套边界。 */
#define MIN_PARTS 1
/* 实际份数只到几百，留出余量。 */
#define MAX_PARTS 1000

/*
 * 全模块唯一的除法入口：分母为 0 或结果溢出时返回 0（失败），
 * 成功时把商写进 *out 并返回 1。调用方一律不得再自己做判零。
 */
int safe_div(long num, long denom, long *out);

/* 按总数和份数算每份多少，份数为 0 时返回 0。 */
long per_share(long total, int parts);
/* 算百分比，总量为 0 时返回 0。 */
int percent(long part, long total);

/* 上游配置校验结果。 */
typedef enum {
    CFG_OK = 0,
    CFG_NOT_NUMBER,
    CFG_OUT_OF_RANGE,
    CFG_NULL
} cfg_status_t;

/*
 * 校验"份数"配置：除了必须是十进制整数，取值还必须落在
 * [MIN_PARTS, MAX_PARTS] 内。成功时把份数写进 *out。
 */
cfg_status_t parse_parts_config(const char *s, int *out);

/* 结算表中的一条：一份的金额。 */
typedef struct {
    long share_amount;
} settlement_entry_t;

/*
 * 服务端执行一次分摊：把 total 按 parts 份拆开，各份金额写入
 * 结算表 entries。任一参数非法（份数为 0、空表）返回 -1，成功返回 0。
 */
int split_settlement(long total, int parts, settlement_entry_t *entries);
