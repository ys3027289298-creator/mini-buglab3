# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## permbits：权限位（本工作单）

现象：设了只读文件还是能写，设了可写反而写不了，两种都设时才对得上；
0..7 逐位试只有少数组合行为正确；只读位设上去写照样成功；一天几十次误判，
越界一次报错都没有；上层按这个判定决定要不要拦，拦不住。

根因（基线 `src/permbits.c`）：

1. **八进制字面量写成了十进制。** `1100` 实际是 `0o2114`、`644` 实际是
   `0o1204`，落盘 mode 与请求的 0600 / 0644 完全对不上。
2. **判定看错了位。** 旧判定把"能读"当成"能写"（`bits & 4`），写位
   （`bits & 2`）根本没看。于是：
   - bits=4（只读）→ 报"可写"，写成功（要求拒绝）；
   - bits=2（可写）→ 报"只读"，写被拒（要求成功）；
   - bits=6（读写都设）→ 恰好对（这是"只有几个组合对"的那几个）；
   - bits=8..255 → 一律按读位给结论，从不报错。

修复后的模型（`include/permbits.h`、`src/permbits.c`）：

- 权限位与属主 `rwx` 一一对应：`PERM_READ=4`、`PERM_WRITE=2`、
  `PERM_EXEC=1`，合法值域 0..7；越界一律 `EINVAL`，不静默截断。
- 写权限唯一由 `PERM_WRITE` 决定，`perm_can_write` / `perm_is_readonly`
  是 `static inline` 的纯位测试，热路径一次与比较，不碰系统调用。
- 磁盘 mode 与位的映射只有一个方向各一份（`perm_to_mode` /
  `perm_from_mode`），`open` 之后立刻 `fchmod` 绕开 umask；
  `make_private` 落 0600、`make_public` 落 0644。
- `perm_gate_t` 是"权限门"：文件只打开一次，改位在同一个常开描述符上
  `fchmod` 并把新位原子发布；下一次 `perm_gate_write` 就按新位裁决，
  调用方不需要重开文件。内核只在 `open(2)` 时检查权限，所以应用层这道
  门才是"改成只读之后下一次写必须被拒"的保证。

对应题目八条要求的验收见 `acceptance/`：

```bash
./acceptance/run_acceptance.sh          # plain 满规模 + ASan + 服务端 e2e
FAST=1 ./acceptance/run_acceptance.sh   # 快速档
```

实测结论（2026-12-10，Ubuntu 24.04 / gcc 13.3 / WSL2，16 核）：

| 要求 | 结果 |
|---|---|
| 只读 → 写拒绝；可写 → 写成功；两者都设 → 成功；两者都不设 → 拒绝 | PASS（四条语义 + 真实落盘写入） |
| 0..7 每一档满足前四条 | PASS（8 档全部，磁盘 mode 与位一致） |
| 一百万个随机权限值与实际行为一致 | PASS（`plain-random-1m`，100 万次改位+写，mismatches=0） |
| 判定只读 ≤ 5ns | PASS（串行依赖链 + 基准差，见 `reports/key-metrics.txt`） |
| 改权限后立刻生效、不重开文件 | PASS（同 fd 切换 + 1000 轮交替 + 4 线程并发压测） |
| 越界权限值报错 | PASS（8..255 共 248 档 `EINVAL`，HTTP 400） |
| 服务端文件路径上使用 | `server/permserver.c`：每次创建/改位都 fchmod 到真实路径 |
| 权限记录落数据库权限表 | SQLite `file_permissions`（path/bits/时间戳/接受/拒绝计数） |
| 前端按接口显示每个文件权限 | `web/index.html` + `web/app.js`，轮询 `/api/files` |

## permbits 服务端形态

```bash
make -C server
PERM_PORT=18081 PERM_DATA=./server/data PERM_WEB_DIR=./web ./server/build/permserver
# 浏览器打开 http://127.0.0.1:18081/
```

接口：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/health` | 健康检查 |
| GET | `/api/files` | 列出权限表（合并数据库行与实时门状态） |
| POST | `/api/files` | `{"name":"a.txt","bits":6}` 创建并落位 |
| POST | `/api/files/<id>/bits` | `{"bits":4}` 改位，立刻生效 |
| POST | `/api/files/<id>/write` | `{"data":"abc"}` 经权限门写入；只读返回 403 |
| GET | `/api/files/<id>/write?data=abc` | 同上（便于浏览器直试） |
| GET | `/api/decide?bits=4` | 纯判定，返回只读/可写 |
| DELETE | `/api/files/<id>` | 从权限表移除（磁盘文件保留） |
| GET | `/` | 前端面板 |

设计说明见 `docs/permbits-redesign.md`；验收套件说明见
`acceptance/README.md`。

注：其余 39 个 `test_*` 是 buglab 保留的缺陷演示，部分会以信号崩溃退出
（如 lockorder 的非递归锁自死锁），属题库自带，与本任务无关。
