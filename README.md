# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## alloc0：零字节分配越界写修复（本工单）

`src/alloc0.c` 的 `alloc_n(n, elem)` 原先直接 `malloc((size_t)n*elem)`：
`n*elem == 0` 时 `malloc(0)` 返回实现定义的可写小块，调用方写第一个字节
不报错，随后破坏相邻内存，释放时检查工具报越界写。

修复后的契约（八条验收，全部由 `verify/run.sh` 自动验证）：

1. 零字节分配返回**只读保护区指针**（256MiB `PROT_READ` 匿名映射内单调
   bump、每块地址唯一）；映射失败时退化为返回 `NULL`（契约允许的另一策略）。
2. 对零指针 `free_n` 只做区间识别与计数，不调用 `free`，ASan/UBSan/TSan
   下均无报告；`free_n(NULL)` 同样安全。
3. 非零请求按 15 档 2 的幂尺寸类分配，返回块 16 字节对齐，可用容量
   `alloc0_usable_size()` ≥ 请求字节数；尾部 16 字节金丝雀在释放/检查时校验。
4. 零指针上的写必被内核以 SIGSEGV/SIGBUS 拦截：验收用进程内信号恢复探针
   （1000 次全部捕获）与 fork 子进程探针双重证明；`tests/probe_alloc0.c`
   提供黑盒探针。
5. `-O2` 下 `tests/bench_alloc0.c` 以多轮批量计时、min-of-rounds 闸门：
   0/1/16/64/256/4096 字节各档 alloc/free 中位数最小值均 ≤ 30ns
   （本机实测 alloc ~12–19ns、free ~5–15ns，高负载下稳定通过）。
6. 连续 1000 次零分配得到 1000 个互异只读指针，1000 次写全部被拦截。
7. 档位网格覆盖 0–256 逐字节密档、幂/边界档直至 64MiB，每档验证
   可写边界、金丝雀与释放。
8. 每尺寸类设单格隔离区：刚释放的块先隔离、下一次释放才轮转回空闲栈，
   因此 `free` 后紧接同尺寸 `alloc` 必然拿到**不同地址**，同时块仍可回收复用。

服务端写路径贯通（工单的部署要求）：

```
make liballoc0 probe-alloc0     # build/liballoc0.so + build/probe_alloc0
python3 server/ingest_demo.py   # 300 次零分配 + 120 次混合缓冲，落 SQLite 分配表
python3 server/server.py        # HTTP API + SQLite alloc_records + 前端页面
# 浏览器打开 http://127.0.0.1:8080/ ：按接口显示每次申请的字节数，
# 可发起 0/1/16/4K/1M/64M 分配、写入回读、零字节写探针、释放与档位 sweep。
python3 server/e2e_check.py     # 全链路 E2E（自动起服务、核对 DB 与前端）
```

一键验收（C 三模式 + -O2 复跑 + 纳秒闸门 + Python 编译 + 流量落库 + E2E）：

```
bash verify/run.sh          # 可选参数：纳秒闸门阈值，默认 30
```

> 环境注记：本机 WSL2（Linux 6.18）下 ThreadSanitizer 运行时与内核映射
> 布局冲突，裸跑 TSan 程序会 `FATAL: unexpected memory mapping`/段错误；
> `verify/run.sh` 的 TSan 阶段自动使用 `setarch $(uname -m) -R` 关闭 ASLR
> 绕过。ASan+UBSan 与 plain 模式不受影响。

其余 39 个模块保持 lab 原样，各自的 `tests/test_*.c` 仍是运行时缺陷演示。
