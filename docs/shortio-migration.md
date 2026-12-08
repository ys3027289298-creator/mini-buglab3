# shortio 读写层重做：迁移清单与验收记录

## 1. 旧接口的问题

`write_all` / `read_all` 原来只调一次 `write` / `read` 就返回。
管道、socket、终端等场景下系统调用会短写/短读（本次复现：1 MiB 非阻塞管道
单次 `write` 只收下 65536 字节），旧接口把 `65536` 当返回值交给调用方，
看起来像成功，剩余 983040 字节静默丢失。

## 2. 新接口

```c
long write_all(int fd, const void *buf, size_t n, size_t *written);
long read_all (int fd, void *buf, size_t n, size_t *got);
```

选了“接口自己循环”这一侧：调用方不用改重试逻辑，代价是失败时用
`written` 出参报告断点。

返回值语义：

| 返回 | write_all | read_all |
|---|---|---|
| `n` | n 字节全部写出，`written == n` | 读满，`got == n` |
| `0..n-1` | 不会出现 | 提前 EOF，是正常结束 |
| `-1` | 中途停下，`written` 是断点，`errno` 保留原因 | 出错，`got` 是已读量 |

- 部分写入不是成功也不是失败，函数内部继续写；只有真的停下才返回 -1。
- `EINTR` 自动重试；`EAGAIN`/`EWOULDBLOCK` 不空转，上报断点；
  `write` 返回 0 视为 `EIO`（否则循环不推进）。
- 任何一次返回 `n` 都不允许少写：调用方可立即读回逐字节比对。

## 3. 调用点清单（本仓库实际存在的全部）

| # | 位置 | 原状态 | 改造 |
|---|---|---|---|
| 1 | `src/errnoreset.c:20` `try_read` 内直接 `read` | 短读不可见 | 改走 `read_all`，返回 `-1` 或实际读到的字节数 |
| 2 | `src/fdleak.c:9` `read_head` 内直接 `read` | 短读不可见 | 改走 `read_all` |
| 3 | `tests/test_shortio.c` | 旧三参调用 | 改四参，断言返回值与 `written` |
| 4 | `bench/bench_export.c`（新增） | — | 新接口调用，带出参 |
| 5 | `tests/test_shortio_disk.c`（新增） | — | 1 MiB 落盘验收 |
| 6 | `tests/test_shortio_eintr.c`（新增） | — | EINTR 重试验收 |

`tools/audit_calls.sh` 会列出以上全部位置，并确认 `src/` 下除 `shortio.c`
外没有任何直接 `write`/`read` 调用。

**与任务描述不一致、需要确认的两点：**

1. 本 checkout（`artifacts/workspace.json` 指向的 `mini-buglab3@1d8eef6`）里
   `write_all`/`read_all` 的生产调用点只有上表 1、2 两处，没有六处；
   也没有“两个完全不看返回值”的调用点（两处都用了返回值，只是用了错的语义）。
2. 本仓库没有导出子系统、数据库导出表和前端接口。导出进度落库这一段
   在当前代码里无处可接，故未凭空新增。若目标仓库是另一个包含导出/DB 的
   checkout，需要把其路径给出，我按同一套语义迁过去。

## 4. 四份验收（分开测，不合账）

`make accept` 输出，逐项判定：

| 项 | 内容 | 结果 |
|---|---|---|
| A | 1 MiB 全量写盘：文件大小、`written`、读回、重新读回、`cp` 独立比对 | PASS |
| B | 非阻塞管道构造短写：旧接口 65536 字节报“成功”的数据丢失被复现；新接口 `-1` + `written=65536`；已写入部分读回逐字节一致；读端在线时 1 MiB 全量搬运一致；短读/提前 EOF 正确 | PASS |
| B2 | 每 50 µs 一次 SIGALRM 打断，`write_all` 内部重试后 64 KiB 全量写出 | PASS |
| C | 调用点清单与直接 `write`/`read` 清零 | PASS |
| D | 10 000 次 4 KiB 导出写，legacy 与 `write_all` 分进程各跑一遍 | PASS |

### 性能

- 单次写额外开销：同一 4 KiB 缓冲写 `/dev/null`，新旧实现同进程交替测量，
  `p50` 差值 0–10 ns，`p99` 差值 0 ns；新实现只多了 `off < n` 一次比较和
  `off += w` 一个循环变量。
- 10 000 次导出：旧实现 p99 约 30–390 µs，新实现 p99 约 10–320 µs
  （两者同量级，受 WSL 调度噪声影响波动）；预算 12 000 µs，余量两个数量级。

### 已知边界

- 非阻塞 fd 写满时新接口返回 `-1` + 断点，不阻塞等待可写，也不空转。
  这是“部分写入可见”的直接体现；调用方若想继续，可依据 `written` 续写。
- `read_all` 在提前 EOF 时返回已读量而非 `-1`，避免把正常结束当错误。
