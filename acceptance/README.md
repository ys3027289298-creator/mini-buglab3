# reentrant 模块并发/重入验收

被测对象：`include/reentrant.h` / `src/reentrant.c`

- `const char *itoa_cached(long v)`：整数转文本，返回线程内部缓冲。
- `const char *pair_text(long a, long b)`：返回 `"a|b"`。

## 缺陷与修复

修复前两个函数共用**进程级**静态缓冲（`static char g_buf[24]`、`static char out[64]`）：

1. `pair_text` 内两次 `itoa_cached` 返回同一指针，第一次结果被第二次覆盖，串行下 `pair_text(11,22)` 就错误地返回 `"22|22"`；
2. 两个线程同时调用时写同一块内存，互相覆盖，压测中千万次里数百次串结果，碰撞时两次返回同一个值；
3. 重入嵌套时外层 `out` 被内层覆盖。

修复后每个线程持有 `_Thread_local` 的**轮转缓冲环**（每函数 64 槽，2 的幂掩码轮转）：

- 线程之间零共享可变状态、无锁、无竞争；
- 同一线程连续调用或深度 ≤16 的重入链中，各层拿到不同槽位，原始指针在环转满一圈前始终有效；
- 整数格式化手写完成：两位一组查表（`D2`）、商只除一次余数回算、辅助函数
  `always_inline`，并给两个公开入口加 GCC `optimize("O2")` 属性——根 Makefile
  默认 `-O0 -g`（不带 `-O`），函数级 O2 保证 60ns 硬门限在项目默认构建口径下
  也成立；对 `-O2` 构建该属性冗余，对 sanitizer 插桩无影响；`LONG_MIN` 正确处理。

API 签名保持不变（头文件另加了 `extern "C"` 保护）。

## 八条验收标准与本目录程序的对应

`reentrant_accept.c` 是独立验证程序，只通过公开 API 被测；期望值由独立的
`snprintf` 参考实现给出。子命令：

| 题面条款 | 模式 | 检查内容 | 本次实测（本机 Ryzen 9700X / Ubuntu 24.04 WSL2, gcc 13.3） |
|---|---|---|---|
| R1 两线程各拿自己的结果 | `quick` / `stress` | 启动屏障对齐，不相交输入域，逐次比对期望串 | 2×100k 零错误 |
| R2 串行与并发一致 | `quick` 内 R2 | 20 万组输入（含 LONG_MIN/MAX 等边界）串行对照 snprintf 建快照；重复串行确定性；8 线程并发重算比对快照 | 200000/200000 一致，0 差异 |
| R3 重入不覆盖 | `quick` R3 / `depth` | 深度 16 递归，保存每层**原始指针**，展开后统一核对 pair + 两个 itoa | PASS |
| R4 单次 ≤60ns | `quick`（acc_o0：harness 按项目 `-O0 -g`，库热函数函数级 O2）/ `latency`（acc_o2 全 O2） | 每负载 100 万（quick）/300 万（latency）次、3 轮取最优批均值；四种负载：顺序小值、宽值混合、**全 64 位幅 19 位随机**、itoa；另附 rdtsc 分位数 | **acc_o0 最优均值 pair_seq 7.9 / pair_wide 12.3 / pair_full 32.3 / itoa 4.3 ns**；acc_o2 为 8.9/11.7/33.7/4.6 ns；全幅 p99（含计时开销）约 50ns |
| R5 两线程各 1000 万次零串 | `stress 10000000` | 合计 2000 万次逐次校验 | **bad=0，wall 0.52s，约 3840 万调用/s** |
| R6 线程数 2..64 每档满足前四条 | `tiers 20000` | 63 档（2,3,…,64）全跑，每档屏障启动、每线程 2 万次、不相交域 | **63/63 档零失败，累计 4158 万调用零不一致** |
| R7 连续一小时后与单线程一致 | `soak <秒> 2` | 多线程定时长持续调用逐次校验；结束后重跑 10 万组串行快照比对 | 180s 实测 **44.32 亿次调用 bad=0**（179.5s，约 2469 万调用/s），浸泡后快照一致；`SOAK_SECONDS=3600` 即完整一小时口径（`13_soak_1h.log` 为后台 3600s 实测） |
| R8 重入深度 1..16 每档满足前三 | `depth` | 深度 1..16 各档串行原始指针存活 + 每档 4 线程并发重入 | 16 档串行 + 16 档×4 线程并发，20 项检查全 PASS |

负面对照 `negctrl/buggy_repro.c` 逐字保留修复前实现，用同一套期望方法跑
2×200 万次：两轮运行分别观测到 **3,997,366 / 3,999,900** 次不一致（机器并发
负载越高，跨线程覆盖产生的乱码越多），证明验收检查对该缺陷敏感
（不是永远通过的橡皮图章）。

## 一键运行

```bash
bash acceptance/run.sh
```

脚本会用项目 Makefile 的默认 flags（`-std=c11 -Wall -Wextra -Iinclude -g`，
**不加 -O**）编译 `acc_o0`（60ns 门限按此严格口径判定），另编 `-O2` 版作旁证，
并构建负对照。日志与 `summary.txt` 写入 `artifacts/acceptance/`。

可调规模：

```bash
R5_N=10000000 TIER_N=20000 SOAK_SECONDS=3600 bash acceptance/run.sh   # 完整题面口径（含一小时浸泡）
R5_N=200000   TIER_N=500    SOAK_SECONDS=20  bash acceptance/run.sh   # 快速冒烟
```

单独运行某个模式：

```bash
acceptance/build/acc_o0 quick
acceptance/build/acc_o0 stress 10000000
acceptance/build/acc_o0 tiers 20000
acceptance/build/acc_o0 depth
acceptance/build/acc_o0 latency 3000000
acceptance/build/acc_o0 soak 3600 2
```

##  sanitizer 

- 仓库自带回归：`make build/plain/test_reentrant && ./build/plain/test_reentrant`
  （已改为带断言，失败返回非 0；输出保留 `pair=11|22`、`same_ptr=0 p=1 q=2` 行）。
- ASan+UBSan：`make MODE=asan build/asan/test_reentrant && ./build/asan/test_reentrant`，
  以及 `acceptance/build/acc_asan depth|stress 300000|tiers 1000`，均无报告。
- TSan：本环境内核为 6.18，gcc-13 的 TSan 运行时直接运行会报
  `FATAL: ThreadSanitizer: unexpected memory mapping`（环境兼容问题，与被测代码无关），
  用 `setarch x86_64 -R` 关闭 ASLR 后运行即可，零 race 报告：
  ```bash
  make MODE=tsan build/tsan/test_reentrant
  setarch x86_64 -R ./build/tsan/test_reentrant
  ```

## 证据文件（artifacts/acceptance/）

- `01_quick.log` … `07_negctrl.log`：最终源码完整运行各阶段原始日志；
- `summary.txt`：各阶段 PASS/FAIL 与关键指标摘录；
- `08_tsan_repo_test.log`、`09_tsan_harness.log`、`10_asan_harness.log`、
  `11_repo_san_tests.log`：最终源码的 sanitizer 验证记录（TSAN 经 `setarch -R`）；
- `12_make_run_plain.log`：根 Makefile 全量 `make run` 记录——它在字母序靠前的
  `test_lockorder`（该模块本身的死锁缺陷演示，会挂起）处被超时终止，
  与 reentrant 无关；reentrant 目标已单独在 plain/asan/tsan 下验证；
- `13_soak_1h.log`：最终二进制 `soak 3600` 完整一小时浸泡的持续进度与最终
  SUMMARY（`setsid` 脱离会话运行，结束时追加 `SOAK_1H_FINISHED` 标记）；
  `13_soak_1h_v1digitloop_partial.log` 是优化前格式化器的 5 分钟旁证（43 亿次零错误）。
