# sprintf2 容量约束重做记录

## 1. 缺陷与复现

旧实现（基线提交 `1d8eef6`）：

```c
int row_format(const row_t *r, char *out, size_t cap) {
    int n = sprintf(out, "%d,%s,%.3f", r->id, r->name, r->score);
    (void)cap;                 /* 容量参数传进来却没用上 */
    return n < 0 ? -1 : n;      /* 返回的是“期望长度”，不是实际写入 */
}
```

任务原始输入 `{42, "a_reasonably_long_name_for_testing", 3.14159}` 的完整行是
`42,a_reasonably_long_name_for_testing,3.142`（43 字节），调用方缓冲只有 `char small[8]`：

- plain 构建：`sprintf` 写 43 字节 + NUL，破坏栈金丝雀，进程
  `*** stack smashing detected ***`，退出码 134；
- ASan+UBSan：`AddressSanitizer: stack-buffer-overflow ... WRITE of size 44 ... in vsprintf`。

证据留档：`artifacts/acceptance/baseline_overflow.log`（由 `tools/capture_baseline.sh` 从
`git HEAD` 重新取旧代码编译运行生成）。

## 2. 新契约（签名与 `row_t` 不变，语义重做）

```c
int row_format(const row_t *r, char *out, size_t cap);
int row_format_ex(const row_t *r, char *out, size_t cap, int *truncated);
```

| 项 | 旧语义 | 新语义 |
|---|---|---|
| 写入边界 | 忽略 `cap`，`sprintf` 全量写 | 只写 `out[0 .. cap-1]`，恒补 NUL；容量一到即停 |
| 返回值 | 格式化函数给的期望长度（完整行长度） | **实际写入的内容字节数**（= 返回后 `strlen(out)`） |
| 超长 | 栈写穿 / 或被调用方按旧契约误判 | 安全截断到 `cap-1`；`row_format_ex` 额外给 `truncated` 标志；截断不是错误 |
| `-1` | 声称“缓冲不够”，但实现并不会返回 | 仅用于非法参数（`r==NULL`，或 `cap>0 && out==NULL`） |
| `cap==0` | 未定义（旧代码直接写） | 返回 0，不动 `out` |
| 短记录字节 | — | 与旧 `sprintf("%d,%s,%.3f", ...)` **逐字节一致** |

## 3. 实现方案与取舍

选择题目给出的“带容量的一次调用”路线，而不是“先 `snprintf(NULL,0,…)` 算长度再格式化”的
两遍路线：后者每次格式化跑两遍，成本差约一个数量级，且仍要处理分配/截断；新实现是**单遍
容量受限汇集器**（`src/sprintf2.c`）：

- `row_writer_t` 记录 `buf/cap/len/truncated`；`rw_putc` 在 `len+1 >= cap` 时置
  `truncated` 并停止写入，永远保留 1 字节给 NUL；
- `%d` 手工十进制输出，负数先提升到 `long long` 取绝对值再转无符号
  （直接 `(unsigned)v` 会拿到二进制位模式——差分测试曾据此抓到 `-1671477347` 被打成
  `-2623489949` 的缺陷，已修复；`INT_MIN` 也安全）；
- `%s` 逐字节透传（UTF-8、标点、`%` 样字符均不受影响），`name==NULL` 时与 glibc
  `sprintf("%s",NULL)` 一样输出 `(null)`；
- `%.3f` 字段仍由同一个 libc `snprintf` 渲染进 **320 字节内部暂存**（任何 double 的
  `%.3f` 最长约 315 字节），保证舍入/特殊值与旧转换器逐字节相同；暂存绝不指向调用方
  缓冲，之后每个字节仍经过 `rw_putc` 的容量检查。

性能（本机、与 Makefile 一致的 `-g` 无 `-O` 构建，200 万次、真实样本循环，
`artifacts/acceptance/r4_p99.log`）：

| 构建 | P50 | P95 | **P99** | P999 | 硬线 |
|---|---|---|---|---|---|
| `-g`（官方） | 179 ns | 328 ns | **498 ns = 0.498 µs** | 1334 ns | ≤ 6000 ns ✅ |
| `-O2` 对照 | 119 ns | 199 ns | **299 ns** | 658 ns | ✅ |

相对 6 µs 硬线有约 12 倍余量；测量只包住单次 `row_format` 调用本身。

## 4. 九个调用点与四个旧语义判断点

应用层 `app/rowpipe.c` 实现记录流水线，九个调用点各有独立函数、固定缓冲容量并把容量
真实传入 `row_format_ex`；每次调用计时并把结果写入 SQLite `format_log` 表。

| # | 调用点 tag | 缓冲 cap | 旧语义成败判断 | 迁移后 |
|---|---|---|---|---|
| 1 | `ingest` | 128 | **是①** `if (n<0) 拒绝`（旧契约称不足返回 -1） | `n<0` 仅判非法参数；`truncated` 记截断、继续 |
| 2 | `validate` | 64 | 否（本就用 `strlen`） | 接入新返回值 |
| 3 | `audit` | 256 | 否 | 接入 |
| 4 | `export_csv` | 512 | **是②** 用期望长度与 cap 比较判成败 | 返回值即实际长度，直接用作写出长度 |
| 5 | `api_render` | 128 | **是③** `if (n<0) return 500` 并按 n 发字节 | n 即响应体长度；截断正常返回 |
| 6 | `metric_tag` | 48 | **是④** `if (n<0) 丢弃指标`（小缓冲最易触发） | 截断也产出合法前缀标签并落库 |
| 7 | `search_index` | 192 | 否 | 接入 |
| 8 | `notify` | 96 | 否 | 接入 |
| 9 | `archive_wal` | 1024 | 否 | 接入 |

`./app/build/rowpipe --selfcheck` 对九个站点逐一构造超长/短记录断言新决策，
结果 `SELFCHECK PASS`（日志见 `artifacts/acceptance/callsites.log` 头部）。

流水线用 95 条真实形态样本 × 2 轮 × 9 站点 = **1710 次调用、1710 行日志、0 错误**，
其中 78 次截断，所有站点 `line_len ≤ cap-1`（SQL 分组核验）。

## 5. 数据库日志表与前端接口

SQLite 表（`app/rowlog.c`，库文件 `artifacts/rowlog.db`）：

```sql
CREATE TABLE format_log (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts_ns INTEGER NOT NULL,      -- 纳秒时间戳
  site TEXT NOT NULL,          -- 九个调用点之一 / api_manual
  rec_id INTEGER NOT NULL,
  name TEXT NOT NULL, score REAL NOT NULL,
  cap INTEGER NOT NULL,        -- 调用方缓冲容量
  line_len INTEGER NOT NULL,   -- row_format 实际写入字节数（新返回值）
  truncated INTEGER NOT NULL,  -- 是否截断
  latency_ns INTEGER NOT NULL,-- 单次格式化耗时
  line TEXT NOT NULL           -- 实际写入的那一行（截断后内容）
);
```

HTTP 服务 `app/rowserver.c`（仅绑定 127.0.0.1，每连接一线程，DB 互斥）：

- `GET /api/stats` — 总数/截断数/平均最大耗时；
- `GET /api/rows?limit=200&site=...` — 最近日志，含每次的 `cap` 与 **`line_len`**；
- `POST /api/format` — 入参 `{id,name,score,cap,site}`，现场执行一次受容量约束的
  格式化、落库并返回 `{n,truncated,line,latency_ns,row_id}`（`cap` 限定 1..65536）；
- `GET /` — `web/index.html` 单文件前端：统计卡片、发起格式化表单（含原始复现/
  300 字符超长名/容量快捷填充）、每次调用的长度表（长度列高亮、截断徽标、输出行、
  2 秒自动刷新）。

端到端断言 `tools/api_smoke.py` 共 22 项全部通过
（`artifacts/acceptance/api_smoke.log`），包括 POST `cap=8` 精确返回 `n=7/"42,a_re"`、
400 字符名 `cap=64` 精确前缀、短记录 `7,alice,12.500` 逐字节一致、`cap=0` 返回 400、
新记录出现在列表与统计中、首页可访问。

启动方式：

```bash
./scripts/serve.sh                 # 默认 http://127.0.0.1:18080/ （PORT 可覆盖）
# 或先重建库再冒烟：
./scripts/e2e_smoke.sh             # 自动选空闲端口，重建库并跑全部接口断言
```

> 共享机器上 18080 可能被其他并行任务占用；`e2e_smoke.sh` 未指定 `PORT` 时会让内核
> 分配空闲端口。

## 6. 四份验收（分开测）

一键：`./verify.sh`；仅四份验收：`./acceptance/run_acceptance.sh`。
报告：`artifacts/acceptance/summary.md` 与 `results.json`；每份有独立日志与退出码。

| 编号 | 验收要求 | 驱动 | 结果 |
|---|---|---|---|
| R1 | 真实样本完整性 | `acceptance/r1_integrity.c` | 95 条语料逐条对旧 `sprintf` 逐字节比对 + 锚点行 + **200 万**条确定性随机/边界差分，**0 不一致** |
| R2 | 超长样本截断检查 | `acceptance/r2_truncation.c`（+ASan 构建） | 20 种名称长度 × 27 容量 + full/full+1 边界，**560 组**前后金丝雀守卫全部通过；ASan/UBSan 无报告 |
| R3 | 返回值逐条比对 | `acceptance/r3_return_codes.c` | **1524** 个 `(样本,容量)` 用例逐条比对 `新返回 == min(旧期望长度, cap-1) == strlen(out)` 与截断标志及前缀字节，**0 不符** |
| R4 | 单次格式化分位数 | `acceptance/r4_p99.c` | 200 万次计时：`-g` 构建 P99=498 ns（硬线 6000 ns）；`-O2` P99=299 ns |

语料由 `tools/make_samples.py` 以固定种子生成（`acceptance/samples/real_rows.tsv`，
95 行，含原始复现行、UTF-8、标点、超长名、舍入边界与特殊浮点）。

仓库内置测试 `tests/test_sprintf2.c` 已从打印演示升级为 20 项断言契约测试
（plain 与 ASan 均 `ALL PASS`），`make MODE=plain run` 中该目标退出码 0。

## 7. 变更文件

- `include/sprintf2.h` — 新契约文档 + `row_format_ex`（签名/`row_t` 不变）
- `src/sprintf2.c` — 容量受限单遍格式化重做
- `tests/test_sprintf2.c` — 断言式契约测试
- `acceptance/` — R1–R4 驱动、共享计时/加载头、语料、汇总器、运行脚本
- `app/` — `rowlog.{h,c}`（SQLite）、`rowpipe.c`（九调用点流水线）、
  `rowserver.c`（HTTP/JSON）、`Makefile`
- `web/index.html` — 长度展示前端
- `tools/` — 样本生成、API 冒烟、基线证据抓取
- `scripts/` — `e2e_smoke.sh`、`serve.sh`
- `verify.sh` — 全量一键验证
- `artifacts/acceptance/` — 四份日志/报告、调用点日志、API 冒烟、基线证据
