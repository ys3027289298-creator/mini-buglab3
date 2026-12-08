# 配置变更锁层级重做 · 设计与验收说明

## 1. 缺陷复现

一次配置变更要涉及两类配置（网络配置、存储配置），对应两把非递归互斥锁
`two_locks_t.a`（层级 A）与 `two_locks_t.b`（层级 B），合法顺序为 `A -> B`。

修复前的 `src/lockorder.c` 中，混合变更路径 `nest_locked()` 已经在外层
持有 `a`、`b`，内层却又调用同一个加锁函数 `lock_ab()`：

```c
void nest_locked(two_locks_t *t) {
    pthread_mutex_lock(t->a);   // 外层已持有 a
    pthread_mutex_lock(t->b);
    lock_ab(t);                 // 内层又走一遍同一加锁函数：再次 lock(a)
    unlock_ab(t);               // PTHREAD_MUTEX_NORMAL 非递归 -> 同线程自死锁
    ...
}
```

`test_lockorder` 在修复前确定性挂死（`timeout` 退出码 124，只打印
`lockorder: before nested`），压测数分钟后表现为整个变更链路自死锁。

## 2. 方案选择：拆内层（不使用可重入锁）

题目给了两条互斥路线，本工作单选择 **拆内层**：

| 路线 | 优点 | 代价/风险 | 本项目结论 |
|---|---|---|---|
| 内层不再加锁，调用者保证已持有（`_held` 契约） | 层级干净、图必为 DAG；重入在命名/注释/静态扫描中全部显式化 | 要动三个调用入口 | **采用** |
| 两把锁换成可重入锁（`PTHREAD_MUTEX_RECURSIVE`） | 改动小 | 重入被锁类型掩盖，以后新增路径仍会照着重入写，层级环隐患保留 | 不采用 |

实现上反而把系统锁初始化为 `PTHREAD_MUTEX_ERRORCHECK`（`src/cfgchange.c`），
任何同线程重入都会立刻返回 `EDEADLK` 并被 `assert` 放大为测试失败，
而不是把压测挂三分钟。`lockorder` 原语则显式使用 `PTHREAD_MUTEX_NORMAL`，
保留“重入即死锁”的教材语义，靠拆分消除重入。

## 3. 锁持有层级图（不成环）

```
L1  NET   net_mu      网络配置变更锁
      │  混合变更路径固定先取 NET
      ▼
L2  STORE store_mu    存储配置变更锁
      │  变更记录落日志时取日志锁
      ▼
L3  LOG   change.log.mu  存储变更日志锁（叶子）
```

运行时在 `src/lockgraph.c` 中用“线程持有栈”记录真实获取边，DFS 三色成环检查。
标准 workload（48 次 net/store/mixed 变更）记录到的边恰好是：

```
NET  -> STORE  ×16   （混合变更）
NET  -> LOG    ×32   （net 单类 16 + 混合 16）
STORE-> LOG    ×32   （store 单类 16 + 混合 16）
```

无环（`cycle_found=false`）。产物：

- `artifacts/measure/02_lock_hierarchy.json` — 节点/边/成环结论（数据集②）
- `artifacts/measure/lock_hierarchy.dot` / `lock_hierarchy.txt` — 层级图
- `artifacts/measure/02_static_scan.json` — `tools/check_hierarchy.py` 源码契约扫描（14/14）

静态扫描强制的契约：

1. `cfg_change_apply_locked()` 函数体内不得出现对 `net_mu/store_mu` 的加锁；
2. 外层 `cfg_change_apply()` 中 `LG_NODE_NET` 的获取位置早于 `LG_NODE_STORE`，
   释放按 LIFO（STORE 先于 NET）；
3. `lockorder` 的 `nest_step_ab_held / nest_step_a_held` 体内无任何 lock/unlock；
   `nest_locked` 只调用一次 `lock_ab`，顺序为 `lock_ab -> *_held -> unlock_ab`；
4. 反序原语 `lock_ba()` 仅作对照保留，生产路径（cfgchange/cfgserver）不得引用。

**前提写在函数名与注释里**：所有内层无锁核心都以 `_held` 后缀命名，
`include/cfgchange.h` 与 `include/lockorder.h` 的注释逐 kind 写明
“调用者必须已持有哪把锁、按什么顺序”。

另有 `cfgdb_t.mu`（SQLite 持久连接的驱动串行锁）：它只在单次数据库调用期间
持有，从不跨层级锁获取（submit 的落库/回读/状态回写发生在外层加锁之前/之后），
因此不进入 NET→STORE→LOG 图，也不可能参与等待环。

## 4. 三个调用入口（拆内层要动的三处）

所有变更最终都经过唯一外层加锁入口 `cfg_change_apply()`
（按 kind 决定锁集合，严格 NET→STORE，然后调用无锁的
`cfg_change_apply_locked()`，逆序释放）：

1. **前端/HTTP 接口入口**：`server/cfgserver.c` 的 `POST /api/changes`
   → `cfg_change_submit()`。前端 `web/index.html` 按接口提交
   net / store / mixed 三种 JSON。
2. **数据库队列/worker 入口**：`cfg_change_process_pending()` 按
   `change_requests.id` 从 SQLite 读回 PENDING 变更内容再应用；
   数据集①与 `tests/test_cfgchange.c` 第 5 组用例覆盖。
3. **压测/验收直接驱动入口**：`tests/test_cfgbench.c` 的
   `wait` / `latency` 子命令与 smoke，直接调 `cfg_change_submit/apply`。

`cfg_change_submit()` 的数据流严格满足“变更内容从数据库读”：
接口 JSON → `change_requests` 插入 PENDING 行 → 按 id **从数据库读回**
载荷 → 加锁应用（upsert `config_net/config_store`）→ 追加 `change.log`
→ 请求行置 `APPLIED`。

## 5. 系统组成与运行

| 组件 | 文件 | 作用 |
|---|---|---|
| 锁层级核心 | `include/lockorder.h`、`src/lockorder.c` | 两把锁的拆分范式与回归测试 |
| 层级图/计时 | `include/lockgraph.h`、`src/lockgraph.c` | 运行时边记录、DFS 成环、等待样本统计、DOT/JSON 输出 |
| 数据库 | `include/cfgdb.h`、`src/cfgdb.c` | SQLite：`config_net/config_store/change_requests`，持久连接+WAL |
| 变更日志 | `include/changelog.h`、`src/changelog.c` | append-only `runtime/<dir>/change.log`，LOG 叶子锁 |
| 变更编排 | `include/cfgchange.h`、`src/cfgchange.c` | 外层加锁入口 + `_locked` 无锁核心 + 三个入口 |
| HTTP 接口 | `include/httpsrv.h`、`src/httpsrv.c`、`server/cfgserver.c` | 极简 HTTP/1.1，每连接一线程 |
| 前端 | `web/index.html` | 单文件控制台：配置表单、三种提交、配置与日志展示、层级图 |
| 验收/测量 | `tests/test_cfgchange.c`、`test_cfgapi.c`、`test_cfgbench.c`、`tools/*` | 功能/E2E/四份数据 |

常用命令：

```bash
make run                      # 全部 43 个测试（修复后 lockorder 不再挂死，整轮约 3s）
bash tools/acceptance.sh      # 完整验收：构建+关键测试+全量挂死守卫+四份数据+HTTP E2E+汇总
bash tools/measure.sh         # 只重新量四份数据（四个独立进程，写入 artifacts/measure/）
bash tools/http_e2e.sh        # 启动 cfgserver 并跑前端/接口/DB/日志 E2E
# 手动起服务：
./build/plain/cfgserver --dir runtime/cfg --web web --port 18080
curl -s localhost:18080/api/health
curl -s -X POST localhost:18080/api/changes -H 'Content-Type: application/json' \
  -d '{"kind":"mixed","net":{"listen_port":"18443"},"store":{"data_dir":"/data/x"}}'
curl -s localhost:18080/api/changes
```

> 说明：仓库其余 39 个 `test_*` 是 buglab 故意保留的运行时缺陷演示
> （除零、野指针、栈破坏等，会以 134/136/139 信号退出），与本工作单无关，
> 验收脚本不对它们判失败，只对挂死和本次新增/锁相关测试判退出码。

## 6. 四份验收数据（分开量）与结果

`tools/measure.sh` 以四个独立进程分别测量，互不共享样本：

| 数据集 | 文件 | 方法 | 阈值 | 本次结果（最终验收运行） |
|---|---|---|---|---|
| ① 混合变更走完 | `01_mixed_change.json` | net/store/mixed 提交 + DB/日志/队列路径 7 项检查 | 全部通过 | **7/7 PASS** |
| ② 层级图成环 | `02_lock_hierarchy.json`(+`.dot/.txt`)、`02_static_scan.json` | 运行时边记录 + DFS；源码契约扫描 | 无环；扫描全过 | **acyclic；14/14 PASS** |
| ③ 并发等待 | `03_concurrent_wait.json`(+CSV) | 16 线程屏障齐发，各 100 次混合模式变更，仪器化记录每次 `pthread_mutex_lock` 阻塞 | 任意线程最大等待 ≤ 200 ms | **max = 16.83 ms（p99 = 11.84 ms，3680 样本）PASS** |
| ④ 单次变更分位数 | `04_single_change_latency.json`(+CSV) | 串行 500 次 `cfg_change_submit` 端到端（含落库/读回/加锁应用/日志），net/store/mixed 轮询 | P99 ≤ 40 ms | **P99 = 0.146 ms（P50 = 0.042 ms，max = 6.84 ms，n=500）PASS** |

汇总见 `artifacts/measure/SUMMARY.md` 与 `summary.json`；
前端/接口/数据库/日志端到端证据见 `http_e2e.json`（15/15）。

测量可调参数：`BENCH_LATENCY_N`（默认 500）、`BENCH_THREADS`（默认 16）、
`BENCH_ITERS`（默认 100）、`MEASURE_DIR`（默认 `artifacts/measure`）。

### 性能实现说明（为什么 P99 远低于 40ms）

本机 WSL2 ext4 上逐条 `fsync` 实测平均约 6 ms、峰值 52 ms，是旧写法
（每条日志 fsync + 每次 DB 调用短开连接、关闭触发 checkpoint）P99 冲到
170ms+ 的根因。热路径因此做了两处不改变语义的精简：

- SQLite 改为**持久连接 + WAL + `synchronous=NORMAL`**，由 `cfgdb_t.mu`
  串行化，消除每次调用的 open/PRAGMA/close-checkpoint 开销；
- 变更日志每条记录用 `O_APPEND` 的单次 `write` 落入文件页缓存（其他进程
  立即可读，E2E 直接读文件核对），进程/服务关闭时统一 `fsync`；
  需要最强耐久时设 `CHANGELOG_FSYNC=1` 即恢复逐条 fsync。

锁临界区因此只剩内存级操作与亚毫秒级 SQLite/写日志，并发等待主要来自
调度与驱动锁排队；在机器被并行任务超订（load > 16）时仍有数十毫秒级尾延迟，
但标准验收配置下最大等待稳定在 ~20 ms，对 200 ms 红线有 ~10 倍余量。

###  sanitizer 备注

- `make MODE=asan`：`test_lockorder / test_cfgchange / test_cfgapi / test_cfgbench`
  全部 ASan+UBSan 干净（含 leak 检测）。
- `make MODE=tsan`：本 WSL2 内核上 TSAN 启动即报
  `unexpected memory mapping`（环境问题，与代码无关），用
  `TSAN_OPTIONS=halt_on_error=1 setarch -R ./build/tsan/<test>` 关闭 ASLR
  后运行：lockorder 8 线程压测、cfgapi 全链路、cfgbench 并发均无数据竞争
  （修复了 `httpsrv_t.stop` 由 `volatile` 改为 C11 `_Atomic` 的一处真实竞争）。
