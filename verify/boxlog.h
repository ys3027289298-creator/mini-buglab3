#ifndef BOXBLOG_H
#define BOXBLOG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* 结构化事件日志：记录容器接口层（服务端读接口）每次
 * set / get / free 的真实顺序，带单调序号与单调时钟时间戳，
 * 供 verify/audit_log.py 独立核对“释放与读的顺序”。
 *
 * 单次进程内使用；seq 按事件写出顺序单调递增，与实际调用顺序一致。
 * 日志使用无缓冲 FILE*，每条事件一次 write，崩溃也不丢最后一条。
 */
typedef struct {
    FILE *f;
    uint64_t seq;
    char driver[24];
    char impl[24];
} boxlog_t;

uint64_t boxlog_now_ns(void);

/* 打开 JSONL 日志；path 为输出路径，driver/impl 写入每条记录。
 * 成功返回 0，失败返回 -1。 */
int boxlog_open(boxlog_t *log, const char *path,
                const char *driver, const char *impl);

/* 记录一条事件。
 *   box   : 容器实例名（如 "box-marker"）
 *   phase : 场景阶段（如 "alive" / "postfree-immediate" / "postfree-delayed"
 *           / "hf-alive-batch" / "hf-postfree-batch"）
 *   op    : "init" | "set" | "get" | "free"
 *   result: "ok" | "null" | "fail" | "violation"
 *   len   : 相关长度（字符串长度或批量读取条数见 count）
 *   count : 本事件代表的实际容器操作次数（单条为 1，批量为循环次数）
 */
void boxlog_event(boxlog_t *log, const char *box, const char *phase,
                  const char *op, const char *result,
                  size_t len, uint64_t count);

void boxlog_close(boxlog_t *log);

#endif /* BOXBLOG_H */
