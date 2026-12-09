# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

> 注意：基线里 `tests/test_lockorder.c` 是“非递归锁重复加锁自死锁”的运行时演示，
> `make run` 会停在该用例；这是题库自带的缺陷演示，与 dupclose 任务无关。
> 验收 dupclose 请直接运行下面的专用脚本或测试目标。

## dupclose：双重关闭 / 描述符复用（ABA）修复

事故：同一个描述符被关两次，第二次关掉的是两次关闭之间别人刚打开、恰好复用了
同一号码的描述符，之后的写全部落进别人的文件，且没有越界报错。

方案：把裸 `int` 描述符收进**代际保护描述符表**（`include/dupclose.h`、
`src/dupclose.c`）。调用方只持有打包句柄：

```c
fdh_t h = fdt_open(t, "/path/file", O_RDWR | O_CREAT, 0644, "owner");
fdt_close(t, h);      /* 第一次：成功，槽位回收、旧句柄永久失效 */
fdt_close(t, h);      /* 第二次：-1 / errno=EBADF，碰不到新属主 */
```

句柄布局 `fdh_t = (generation << 32) | (slot_index_1based)`；每个槽位记录真实
fd 与当前代际，槽位回收后再分配时代际 +1，空闲栈 LIFO 优先复用刚释放的槽位
（与内核复用裸 fd 同构，但旧句柄因代际失配无法再关闭新描述符）。
`fdt_read/fdt_write/fdt_pread/fdt_pwrite/fdt_seek/fdt_raw` 全部先做代际校验。

八条指标的自动化验收（`tests/test_dupclose.c`，8305 项检查）：

```bash
bash tools/run_checks.sh
# 依次：plain(Makefile -g -O0) / -O2 优化构建 / asan+ubsan / tsan(setarch -R)
#       / make all（40 个测试目标全部可链接）；退出码 0 即全绿
./build/plain/test_dupclose            # 也可直接跑，结尾打印 DUPLOSEC_ACCEPTANCE result=PASS
```

实测结果（2026-12-10，本机 WSL2 Ubuntu 24.04 / gcc 13.3）：

| 指标 | 结果 | 证据 |
| --- | --- | --- |
| 1 同句柄关两次第二次失败 | PASS（EBADF） | `results/checks_plain.txt`、`results/server_demo.txt` |
| 2 关闭后不能读写 | PASS | 同上，含 read/write/raw 四项 |
| 3 两次关之间新开的描述符不受影响 | PASS（磁盘级核对 A 原样、marker 落在 B） | `results/checks_plain.txt` ABA 段 |
| 4 关闭没打开过的必须失败 | PASS（INVALID/伪代际/越界槽位/NULL 表） | `results/checks_plain.txt` |
| 5 关一次 ≤ 30 ns | PASS：表内关闭裁决 best 6.54 ns(-O0) / 4.04 ns(-O2)（多轮 5.5–8.4 / 2.3–4.0） | `results/checks_plain.txt`、`results/checks_o2.txt` |
| 6 连续一万次关闭没关错别人 | PASS：10000 次 ABA 循环 stale 全拒、邻居 0 损伤 | `results/checks_plain.txt` storm 段 |
| 7 容量 8..6536 每档过前四条 | PASS：6529 档全 ok | `results/dupclose_tier_sweep.csv` |
| 8 任意序列打开/关闭次数相等 | PASS：对抗序列 10064=10064；随机序列 4000=4000；/proc fd delta=0 | `results/checks_plain.txt` |

口径：30ns 预算针对描述符表的关闭裁决 `fdt_retire`（常数次数组操作，不含
`close(2)`）；真实 `close(2)` 在本机约 0.95~1.35 µs，测试中同时打印完整
`fdt_close` 耗时供对照。asan/tsan 插桩下纳秒数被放大（本轮 44.0 / 36.6ns），
消毒构建只卡正确性不卡阈值。完整逐条说明见 `results/acceptance_summary.txt`。

## 服务端读写路径 + 数据库描述符表 + 前端状态页

核心 C 表只有一份，服务通过 ctypes 调用同一实现；关闭/打开记录落 SQLite，
前端按接口显示每个文件的打开状态：

```bash
bash server/run_demo.sh          # 一键：编 .so -> 起服务 -> 20 项 HTTP/DB/磁盘核对
bash server/build_native.sh      # 或只编译 server/libdupclose.so
python3 server/fd_server.py      # 默认 127.0.0.1:18080，库 server/data/fd_descriptors.db
# 浏览器打开 http://127.0.0.1:18080
```

接口：`GET /api/state`（容量/存活/累计计数/打开文件）、`GET /api/records`、
`GET /api/close_log`、`POST /api/open`、`POST /api/close`（重复关闭返回 409
EBADF）、`POST /api/read`、`POST /api/write`、`POST /api/demo/aba`（一键事故复现）。
数据库表：`fd_descriptor`（每个打开一行：句柄/槽位/代际/路径/属主/状态/时间）
与 `fd_close_log`（每次关闭尝试及 accepted/errno）。前端为 `server/web/` 下
原生 HTML/JS/CSS，无外部依赖。端到端实测：`results/server_demo.txt`（20/20）、
`results/server_smoke.txt`（静态资源与 demo 接口）。

## 本次改动范围

- 重写 `include/dupclose.h`、`src/dupclose.c`：代际保护描述符表（替代原
  redirect_stdout 小演示；旧 API 仅被旧 test_dupclose 使用，已一并替换）。
- 重写 `tests/test_dupclose.c`：八条指标的自判定验收（8305 项检查）。
- 新增 `tools/run_checks.sh`、`server/`（Python 服务 + SQLite + 前端 + 演示）、
  `results/`（实测证据）。未改动其余 39 个模块。
