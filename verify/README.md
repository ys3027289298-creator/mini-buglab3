# dangling 容器重做 —— 验收工具链

本目录是 `include/dangling.h` / `src/dangling.c` 中 `strbox_t` 字符串容器
缺陷修复的**独立验收工具链**。任务要求的四份结果分开测量，产物全部写入
`../artifacts/`。

## 缺陷与修复

原始实现（提交 `1d8eef6`，即仓库 HEAD）：

```c
void box_free(strbox_t *b) {
    free(b->s);
    /* 释放之后没有置空 */            // ← 悬垂指针
}
const char *box_get(const strbox_t *b) { return b->s; }  // ← 读前不判空
```

释放后 `box_get` 仍返回旧指针，解引用会读到释放前写入的字符串残留
（glibc tcache 会覆写前 16 字节，但长字符串尾部在数秒后、无再分配时仍在；
ASan 下直接报 `heap-use-after-free`）。

重做后的契约（两道保证缺一不可）：

1. `box_free()`：`free(b->s)` 后立即 `b->s = NULL; b->n = 0;` —— **释放必置空**；
2. `box_get()`：先判 `b->s == NULL`，为空返回 `NULL` —— **读前必判空**；
3. 存活路径行为不变：`box_set` 写入什么，`box_get` 就逐字节返回什么。

## 一键复现

```bash
bash verify/run_verify.sh
```

脚本会：

1. 从缺陷基线提交 `1d8eef6da641847e22ccd01c2ced2c4db9af30d1` 提取原始
   `dangling.c/.h` 与原始 `test_dangling.c` 到 `verify/ref/`（固定 sha，
   不受后续提交影响），作为对照实现；
2. 编译全部探针（plain / ASan+UBSan / TSan / `-O0` / `-O2`）；
3. 依次执行 R1–R4 测量；
4. 生成四份独立报告与 `artifacts/REPORT.md`，四项全过则退出码 0。

依赖：`gcc`、`make`、`python3`（仅标准库，脚本以 `python3 -I` 运行）、
可选 `taskset`/`setarch`（绑核与 TSan 的 ASLR 规避；缺失时程序内部仍会
best-effort 绑核）。

## 四份结果

| 结果 | 测量内容 | 驱动/工具 | 产物 |
|------|----------|-----------|------|
| **R1** | 释放后读的返回检查 | `drivers/check_postfree.c`，同一驱动分别链接 fixed 与 ref；HF 每箱 20 万次存活读 + 20 万次释放后读；LF 分步 pacing、释放后静默 **3 秒不做任何同尺寸再分配** 再延迟读；fixed 另跑 ASan+UBSan、TSan；仓库 `tests/test_dangling` 跑 plain/asan/tsan | `artifacts/r1_postfree.{json,txt}` |
| **R2** | 未释放时内容与现在完全一致 | `drivers/content_match.c` 对 27 个用例（空串、`hello`、长 marker、UTF-8、长度阶梯 1…65536、确定性图案）输出原始字节 hex；`compare_content.py` 对 fixed/ref 两份输出逐字节比对 | `artifacts/r2_content.{json,txt}` |
| **R3** | 单次读 P99 ≤ 25 ns | `drivers/read_p99.c`：每样本 `rdtsc` 包住恰好一次 `box_get`（`lfence` 定序），TSC 频率运行时用 `CLOCK_MONOTONIC_RAW` 校准，每档 5 轮 × 300 万样本，qsort 最近秩百分位，以**最差一轮 P99** 判定；同时测存活路径与释放后 NULL 路径；分别用项目 Makefile 默认 `-O0 -g` 与 `-O2` 构建 | `artifacts/r3_read_p99.{json,txt}`，原始数据 `artifacts/raw/r3_p99_o0.json`、`r3_p99_o2.json` |
| **R4** | 释放与读的顺序在日志里对得上 | `boxlog.c` 产出 JSONL（`seq` 单调序号 + `CLOCK_MONOTONIC_RAW` 的 `ts_ns` + pid/tid/driver/impl/box/phase/op/result/len/count）；`audit_log.py` 独立做 seq 连续性、时间戳单调性、按箱状态机回放（LOADED 的 get 必 ok、EMPTY/释放后的 get 必 null）、LF `free→postfree-delayed` 间隔 ≥2.5s 且结果 null、日志计数与 R1 summary 对账 | `artifacts/r4_log_order.{json,txt}`、`artifacts/logs/log_hf.jsonl`、`artifacts/logs/log_lf.jsonl` |

`artifacts/raw/` 保存所有程序的完整 stdout/stderr、各运行的 summary JSON、
构建日志与 `step_status.tsv`（每步退出码）；`artifacts/run.log` 是整次运行
的完整日志。

只跑仓库自带的 dangling 回归测试（三种模式）：

```bash
make MODE=plain build/plain/test_dangling && ./build/plain/test_dangling
make MODE=asan  build/asan/test_dangling  && ASAN_OPTIONS=detect_leaks=1 ./build/asan/test_dangling
make MODE=tsan  build/tsan/test_dangling  && setarch x86_64 -R env TSAN_OPTIONS=halt_on_error=1 ./build/tsan/test_dangling
```

> 注意：本仓库是 40 个独立缺陷模块的实验目录。`make MODE=plain run` 会
> 顺序跑全部测试，其中 `test_lockorder` 是刻意的非递归锁重入自死锁，
> 整套 `make run` 会挂在它上面（与 dangling 无关）；验收请用上面的定向
> 目标或 `bash verify/run_verify.sh`（后者只构建/运行 dangling 相关目标）。

## 对照证据（修复前确实有缺陷）

- `verify/build/check_ref`（链接 HEAD 原始 `dangling.c`）在 LF 场景释放后
  3 秒延迟读仍返回悬垂指针；长 marker 缓冲前 16 字节被 glibc tcache
  safe-linking 元数据覆写，但尾部 `RELEASE-0123456789-ABCDEF` 仍在，
  驱动在旧指针上扫描到该针脚（`ref_needle_found_delayed=true`）。
- 仓库原始 `tests/test_dangling.c` 链接原始容器并在 ASan 下运行，被捕获
  `heap-use-after-free`（`artifacts/raw/ref_orig_asan.log`）。
- 重做后的同一套场景在 plain / ASan+UBSan / TSan 下全部干净通过。

## 环境备注

- 本机为 WSL2 内核 6.18 + AMD Ryzen 9700X，TSC 恒定约 3.80 GHz
  （`constant_tsc`/`tsc_known_freq`），R3 的周期→纳秒换算用运行时校准值。
- 该内核上 TSan 直接运行会报 `FATAL: ThreadSanitizer: unexpected memory
  mapping`（TSan 影子布局与 ASLR 映射冲突，环境问题）；用
  `setarch x86_64 -R` 关闭进程 ASLR 后 TSan 正常，runner 已自动这样调用。

## 目录说明

```
verify/
  run_verify.sh          一键跑全部测量并生成四份报告 + REPORT.md
  boxlog.h / boxlog.c    结构化 JSONL 顺序日志
  drivers/
    check_postfree.c     R1 驱动（HF/LF × fixed/ref，产 summary 与日志）
    content_match.c      R2 内容探针
    read_p99.c           R3 单次读分位数探针
  compare_content.py     R2 逐字节比对
  summarize_p99.py       R3 分位数汇总与 25ns 判定
  audit_log.py           R4 日志顺序审计
  report_r1.py           R1 汇总（fixed 判定 + sanitizer + ref 对照）
  make_report_md.py      汇总 artifacts/REPORT.md
  ref/                   从缺陷基线提交提取的原始实现（自动重建）
  build/                 编译产物（gitignore）
```
