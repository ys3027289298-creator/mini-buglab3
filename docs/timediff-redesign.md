# 时间相减重做：纳秒级间隔、超时判定、落库与汇总

## 缺陷

`ts_before` 只比年份，没有可用的相减。工作单描述的运行时表现：

- 两个时间点在同一秒之内时，间隔被算成 0（实际差九百多毫秒）；
- 只有跨秒时才对的；
- 某次运行里还会得到负值，而后一个时间点确实在后；
- 越界报错一次没有；
- 上层按这个间隔判超时，短的判成零。

`artifacts/timeout.db` 里能直接看到一条：`request_id=3000001`，
`1700000000.000000005 → 1700000000.000000006`（真差 1 ns），
落库 `elapsed_ns=999999999`。

根因有两类，都在「先拆秒、再两侧各自整除」的写法里：

1. `(b.sec - a.sec) * 1000 + (b.nsec / 1e6 - a.nsec / 1e6)`：
   两侧各自整除再相减，同一秒内的 900 ms 被截成 0；
2. 用有符号秒差配反向的借位判断，方向写反时跨秒也错，
   出现「后一个减前一个为负」。

用原样本库 8501 行按旧写法重算（覆盖前记录）：**3508 行**的间隔被算成 0
而真值非零，**4501 行**数值不对。原库未被 git 跟踪且已被本次 `ingest` 覆盖，
可用 `make -f timeout.mk repro` 在旧实现重新生成的 4500 行样本上复现
（`verify/compare_old_method.py`，结果 `artifacts/timediff/00_repro.txt`）。

## 修法

`include/timediff.h` / `src/timediff.c`：

- `tstamp_t { int64_t sec; int32_t nsec; }` 是定宽整数，与字长、字节序、
  编译器无关；
- 先算 `sec_diff = b.sec - a.sec`（带符号，溢出时记方向），再算
  `r = b.nsec - a.nsec`；`r < 0` 时 `ds -= 1; r += 1e9`；最后才乘 1e9。
  同秒内（ds == 0）结果就是 r，不会截零；跨秒的借位由同一个数承担；
  相等提前返回 0，避免溢出路径干扰；
- 乘法前后各做一次溢出检查，超出 int64 纳秒（约 ±292 年）时饱和到
  `INT64_MAX/INT64_MIN`，**方向仍正确**。负数侧用无符号量值计算，
  不触发 `-INT64_MIN` 的未定义行为；
- 不用 `__builtin_{add,sub,mul}_overflow`：freestanding 交叉目标上它们会
  退化成对 libgcc `__subvdi3` 等的调用，验收目标只链自带的内建；
- `tstamp_diff` 返回向下取整的 `{sec, nsec}`，nsec 恒在 `[0, 1e9)`；
- `ts_before` 改为逐字段比较（签名不变）。

服务端 `include/timeout.h` / `src/timeout.c`：间隔直接与预算纳秒比较，
不做除法；预算 ms 为 uint32，乘 1e6 不溢出；结束早于开始判 `invalid`。

## 验收对照（工作单逐条）

| 工作单 | 落在哪里 | 结果 |
|---|---|---|
| 后一个减前一个为正 | 64 个同秒递进 + 100 万随机对（45% 正 / 45% 负 / 强制同秒档） | 全为正（`01_correctness.txt`、`02_random.txt`） |
| 同一秒内的差落在那 个数上 | +899 ms、+1 ms、+1 ns 反方向 | 逐值相等 |
| 跨秒要算对 | 净 1.9 s、100 ms、服务端跨一秒 3~999 ms | 逐值相等 |
| 相等时差为零 | 含负纪元秒 | 0 |
| 减一次 ≤ 10 ns | 65536/批、2000 批，剔除调度抖动批，P99 ≤ 10 ns（-O2） | ~1.7 ns |
| 100 万随机对方向全对 | 90% 常规档逐值与 `__int128` 参考一致；10% 极端档只比方向与饱和值 | wrong=0 |
| 1 ms~1 年每档满足前三类 | 13 档跨度矩阵，正反两方向 + 反向向下取整校验 | 13/13 |
| 两台机器相同 | x86_64-LE(gcc -O0/-O2/-O3) / s390x-BE(clang, qemu) / i386(32 位, qemu)，20 万对 | sha256 一致，逐字节相同 |

跨平台取样器 `verify/emit.c`：自带 xorshift、手写十进制（不用 64 位除法），
freestanding 目标只依赖 `src/timediff.c` + `verify/free_syscalls.c` +
`verify/free_builtins.c`，不碰 libc。

## 契约与落库

- 新增 `tstamp_diff_ns` / `tstamp_diff` / `tstamp_cmp` / `tstamp_normalize`
  （`timediff.h`）；新增 `timeout_check` / `timeout_remaining_ms`（`timeout.h`）。
- 新增表 `requests`（逐笔耗时）、`budgets`（预算档位）、`request_stats`
  （按批汇总），见 `db/schema.sql`；`elapsed_ns` 由 `timediff` 算出。
- `server/request_log.c` 走超时路径（真实时钟 / 同秒 / 跨秒三组各 2000 笔），
  用预编译语句落库；`server/aggregate.py` 增量汇总（幂等，`--force` 全量）；
  `server/timeout_api.py` + `server/index.html` 逐笔展示并重算自检。

## 运行

```bash
make -f timeout.mk accept     # 验收 1~5，结果在 artifacts/timediff/
make -f timeout.mk ingest     # 生成请求耗时行 + 跑一次按批汇总
python3 -I server/timeout_api.py   # 接口 + 前端，默认 http://127.0.0.1:8090
```

`make MODE=plain run` 中的 `test_timediff` / `test_timecmp` 与既有缺陷演示
互不影响；`test_timecmp` 现在逐字段断言，不再只比年份。
