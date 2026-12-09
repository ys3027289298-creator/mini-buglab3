# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## 时间相减重做（本工作单）

缺陷：同一秒内两个时间点相减得 0（实际差九百多毫秒），跨秒才对；
用有符号秒差配反向借位时还会得到负值。上层据此判超时，短请求的耗时
被当成 0。根因是「先拆秒、再两侧各自整除」：

```
(b.sec - a.sec) * 1000 + (b.nsec / 1e6 - a.nsec / 1e6)   // 同秒 900 ms -> 0
```

修法（`include/timediff.h` + `src/timediff.c`）：

- 时间点用定宽整数 `tstamp_t { int64_t sec; int32_t nsec; }`，与字长（32/64）、
  字节序、编译器无关，两机结果必然相同；全程不经过 double；
- **先得到一个带符号的整数秒差和纳秒差，再做一次借位，最后才乘 1e9**：
  同秒内差值直接就是纳秒差，不会截零；跨秒时负的纳秒差从整秒里借；
  相等直接返回 0；超出 int64 纳秒范围（约 ±292 年）时饱和，方向仍正确；
- `tstamp_diff` 返回向下取整的 `{sec, nsec}`（nsec 恒在 `[0, 1e9)`，
  与 `struct timespec` 一致），便于落库和展示；
- 服务端 `include/timeout.h` + `src/timeout.c` 直接用纳秒间隔判超时，
  预算换算成纳秒后在 int64 内无溢出；结束点早于开始点判 `invalid`。

验收（`make -f timeout.mk accept`，结果写到 `artifacts/timediff/`）：

| 验收 | 落在哪里 | 结果文件 |
|---|---|---|
| 后一个减前一个为正 | 64 个同秒递进 + 100 万随机对 | `01_correctness.txt` / `02_random.txt` |
| 同秒内的差要落在那个数上 | +899 ms / +1 ms / +1 ns，两个方向 | `01_correctness.txt` |
| 跨秒的差要算对 | 净 1.9 s / 100 ms / 跨一秒 3~999 ms | `01_correctness.txt` / `04_service.txt` |
| 相等时差为零 | `equal timestamps`，含负纪元秒 | `01_correctness.txt` |
| 减一次不超过十纳秒 | 65536 次一批、2000 批，稳态 P99 ≤ 10 ns（-O2） | `03_latency.txt` |
| 100 万随机对方向全对 | 90% 常规档逐值与 `__int128` 一致，10% 极端档只比方向与饱和值 | `02_random.txt` |
| 跨度 1 ms~1 年每档满足前三类 | 13 档跨度矩阵，正反两方向 | `01_correctness.txt` |
| 两台机器减出来相同 | x86_64-LE / s390x-BE / i386 各 20 万对逐字节相同 | `05_cross_platform.txt` |

服务端链路：`server/request_log.c` 走真实超时路径（真实时钟 / 强制同秒 /
强制跨秒三组，每组 2000 笔），`elapsed_ns` 落 SQLite `requests` 表；
`server/aggregate.py` 是定时任务入口（`server/cron_aggregate.sh` 每 5 分钟），
按批汇总写 `request_stats`；`server/timeout_api.py` 提供 `/api/requests`、
`/api/batches`、`/api/stats`，前端页面逐笔显示耗时并做一次重算自检。

```bash
make -f timeout.mk accept    # 验收 1~5
make -f timeout.mk ingest    # 生成请求耗时行 + 跑一次按批汇总
python3 -I server/timeout_api.py   # 接口 + 前端 http://127.0.0.1:8090
```

修复前的取证：`artifacts/timediff/00_before.txt`（原样本库的已知缺陷行
`request_id=3000001`，1 ns 被存成 999999999 ns）与 `00_repro.txt`
（用 git 里旧实现重新生成的 4500 行样本上并排复算，同秒区间被截成 0 的行数）。

注：原始 `artifacts/timeout.db` 未被 git 跟踪，我在本次运行 `ingest` 时覆盖了它。
`ingest` 现在默认拒绝清空已存在的库，需显式 `WIPE=1`。

设计说明见 [`docs/timediff-redesign.md`](docs/timediff-redesign.md)。
其余 `test_*` 是 buglab 保留的缺陷演示，部分会以信号崩溃退出，属预期。
