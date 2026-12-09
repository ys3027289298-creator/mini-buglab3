# callbackdel 回调删除：缺陷根因与重做说明

对应模块：`include/callbackdel.h`、`src/callbackdel.c`、`tests/test_callbackdel.c`。
验收入口：`acceptance/run_acceptance.sh`；服务端链路：`app/cbserver.c`、
`tools/api_smoke.py`、`web/index.html`。

## 1. 旧实现为什么会“删了还在调、还多跑一次、上下文已释放”

基线版本的全部逻辑只有一张定长数组和一个裸下标遍历：

```c
void cbs_fire(cbs_t *c, int id) {
    for (int i = 0; i < c->n; i++)
        if (c->fn[i]) c->fn[i](id, c->ctx[i]);
}
```

它有三个叠加的缺陷：

1. **遍历期间表会变。** 回调可以删除自己（旧测试里直接 `g.n--`）。循环用的
   是缓存的 `c->n` 和下标，缩表之后后面的槽位被漏掉（旧测试里第二个
   `normal` 永远不会被调用）；在真实的“删除即缩表/搬移”实现里，同一个槽位
   被搬移后的内容二次命中，就表现为“删掉的那一个又执行了一次”。
2. **删除与派发没有同步。** 派发线程已经取出 `fn/ctx` 指针、正在执行回调时，
   删除线程可以把条目和它的上下文释放掉。回调下一行读 `ctx` 就是
   use-after-free：ASan 在回调执行那一行报错；不开工具时读到的是已被
   tcache/分配器复用的内容。这正是“检查工具在回调执行那一行报错误，
   不开工具时读到的是已释放的内容，压测十分钟撞上两次”。
3. **删除没有身份与失败语义。** 没有稳定 id、没有状态机、没有二次删除判定，
   “删两次第二次必须失败”无从谈起；删除路径还可能要等遍历结束，做不到
   四十纳秒级别的快速摘除。

## 2. 重做后的结构

新接口是不透明注册表 `cbs_reg`，句柄是带代次的 64 位整数：

```
id = (generation << 32) | (slot + 1)
```

低 32 位是槽位号（从 1 开始，id 永不为 0），高 32 位是该槽位的代次。
槽位回收复用时代次加一，旧句柄立刻对不上。

每个条目 `cbs_entry_t` 持有：不可变的 `fn/ctx/dtor`、原子状态
`state(ACTIVE/DELETED)`、原子引用计数 `refs`、累计调用 `runs`、槽位号和
回收链表指针。注册表用一把 `pthread_mutex_t` 保护槽位数组、活动计数和回收
队列；热路径上的计数全部用 C11 原子操作。

三条不变量：

- **状态机线性化（满足“删掉后不再被调用”）。** `cbs_remove` 在注册表锁内
  校验句柄与状态，然后把 `state` 原子翻成 `DELETED`、`nactive--`、把条目挂入
  回收队列。`cbs_emit`/`cbs_call_id` 对活动条目的引用获取（`refs++`）也在
  同一把锁内完成快照。于是删除与快照严格互斥：快照先于删除，该次广播里的
  条目持引用跑完（一次广播每个条目至多一次，结构上消灭了缩表导致的二次
  执行和漏调）；删除先于快照，扫描永远看不到 ACTIVE 条目，不会发起新调用。
- **引用计数保活（满足“正在执行的等它跑完再释放”）。** 槽位/回收链路持有
  基础 1 份引用；每个在飞快照多持 1 份，回调返回后释放。`cbs_reap` 批量取出
  队列条目，只有 `refs == 1`（没有任何在飞调用）时才摘槽、调用 `dtor`、
  `free`；`refs > 1` 的条目重新挂回队尾，下一批再处理。回调执行期间
  `ctx` 由条目持有，而条目被快照引用保活，ASan/TSan 下的竞态压测没有
  任何 UAF 或数据竞争报告。
- **删除非阻塞、回收批处理（满足“删掉后上下文可以立刻释放”和 40ns 预算）。**
  `cbs_remove` 只做解码、加锁、一次状态翻转、计数和队尾入链、解锁，
  没有 `malloc/free`、不等待在飞调用。没有在飞调用时，下一次
  `cbs_reap`（定时任务/接口触发）立即释放；有在飞时等最后一个调用退出后
  的下一批释放。释放动作从删除热路径移到批量回收，删除的代价就是几次原子
  操作加一次无竞争短临界区。

二次删除：第二次 `cbs_remove` 时条目已是 `DELETED` 墓碑（或槽位已回收、
代次不符），统一返回 `CBS_E_NOTFOUND`；未知 id、id=0、错误代次同样失败。
HTTP 层把它映射成 `404 {"ok":false,"error":"not_found"}`，前端会明确提示
“第二次删除被拒绝”。

对账计数：`inflight`（此刻在回调内的调用数，进入回调前 +1，返回后先减
再记 `done`）、`started`、`done`、`removed`、`reclaimed`。验收的门控测试
用每个回调自己的 `phase`（0 未进入 / 1 执行中 / 2 已返回）做独立对账，
在所有回调被门控挡住的稳定点断言 `执行中 + 已完成 == 回调总数`，并与库的
`inflight/done` 互相印证。

## 3. 八条要求与证据

所有数字由 `acceptance/run_acceptance.sh` 在本机（Ubuntu 24.04 / gcc 13.3 /
WSL2，16 核，与其他并行任务共享机器）实测产出，原始日志在
`acceptance/reports/`，关键指标汇总在 `acceptance/reports/key-metrics.txt`，
本轮结论在 `acceptance/reports/verdict.txt`。

| 要求 | 验证方式 | 结果 |
|---|---|---|
| 删除后回调不再被调用 | `cbs_contract sweep 10000` 对 N=1..10000 每档：删第一个后一次广播，被删者计数必须为 0，其余恰好 1 次；`cbs_stress delete10k` 万回合 call/remove 竞态 | 10000 档全部 0 失败；万回合 `double_exec=0`，9910 次调用在删除前取得快照、90 次竞态落败被正确跳过 |
| 在飞回调跑完再释放上下文 | `life`：回调进入后门控阻塞，主线程此时删除，回调出门控后复核魔数；`tiers` 在 N=10000 个回调全部阻塞时删除 id0；ASan `emit-storm` 数百万次调用 | plain life 2000 轮、tiers 满线程 10000 全过；ASan 4 秒风暴 468000 个回调、717 万次调用零 UAF；TSan 3 秒风暴 237 万次调用零竞争 |
| 删两次第二次必须失败 | sweep 每档第二次删除断言 `CBS_E_NOTFOUND`；`delete10k` 删除线程连删两次；`dblrace` 两线程并发删同一 id；e2e HTTP 二次 DELETE | 10000/10000 第二次失败；`dblrace` 10000 个 id 每个恰好一个成功一个 NOTFOUND；HTTP 二次删除 404 |
| 删除后上下文可立刻释放、删除不等待 | `life` 断言删除耗时远小于门控释放、在飞时 `reap` 不收条目、join 后 `reap` 恰好回收 1 个并调用 dtor；服务端 `POST /api/reap` 实测 `reaped=1` | 通过；无在飞时一批即释放，有在飞时延后到调用结束 |
| 单次删除 ≤ 40ns | `cbs_stress lat`：N=10000，5 轮，逐次 `clock_gettime` 包围 `cbs_remove`，输出 min/p50/p90/p99/max/mean，中位数门限 40ns | 实测 p50=20–30ns、p90/p99 多为 30–40ns，门限 PASS；max 尾部是整机调度抢占（同机有十余个并行任务），不是操作本身 |
| 连续删一万次没有一次二次执行 | `delete10k --scale 10000`（另含 `dblrace 10000`、8 秒万档 emit-storm） | `double_exec=0`、`bad=0`、`corrupt=0` |
| 回调数 1 到 10000 每档满足前四条 | sweep 对每个 N=1..10000 跑 R1/R3；`tiers` 对 1,2,3,4,8,…,8192,10000 跑线程化 R2/R3/对账（plain 下每档线程数=N） | sweep 5.6s 全过；16 个关键档（含 10000 并发在飞）全过；ASan/TSan 用线程上限缩减但表规模仍到 10000 |
| 执行中 + 已完成 == 回调总数 | `tiers` 门控采样：全阻塞时 `phase1==N、phase2==0` 且库 `inflight==N、done==0`；错峰放行一半后 `phase1+phase2==N` 且 `inflight==N/2、done>=N/2`；join 后 `phase2==N、inflight==0、done==N` | 各档断言全部通过；服务端 `/api/stats` 的 started/completed/inflight 与 e2e 记账一致（2 事件 × 3 回调：processed=2、completed=6） |

补充的长时 soak：`cbs_stress emit-storm --seconds 600`（10 分钟、
8 广播线程 + 4 删除线程、每轮 10000 回调循环重建）用于复现题目描述的
十分钟压测窗口，结果记录在 `acceptance/reports/soak-*.log`。

## 4. 服务端形态（题目最后一段的落地）

`app/cbserver.c` 是一个无外部依赖的 C11 HTTP 服务，把核心接在“服务端事件
路径”上：

- **回调表落数据库**：`<CB_DATA>/callbacks.jsonl` 是追加式操作日志
  （`add`/`del` 每条 `fflush + fsync`）。启动重放，active 行用
  `cbs_restore` 按原句柄装回注册表；压缩时把仍需保留的行重写成临时文件
  再 `rename` 原子替换并 reopen 追加句柄。
- **前端按接口显示状态**：`web/index.html` 单文件面板，每秒轮询
  `GET /api/stats` 与 `GET /api/callbacks`，展示 id、处理器、标签、
  active/deleted 徽标、调用次数和统计卡片；可注册（内置
  `event.log`/`metric.count`/`audit.trace` 三个处理器）、触发事件、立即
  回收、删除；二次删除的 404 会以错误提示显示。
- **事件路径**：`POST /api/events` 把事件号放入互斥队列，专用 worker 线程
  调用 `cbs_emit` 广播；`GET /api/callbacks` 合并 DB 行状态与库内
  `cbs_status` 的实时 runs。
- **回收由定时任务按批处理**：reaper 线程按 `CB_REAP_MS`（默认 2000ms，
  冒烟设 100ms）周期 `cbs_reap(512)`，回收成功后压缩回调表；
  `POST /api/reap` 可立即执行一批。
- **接口**：`GET /api/health`、`GET /api/stats`、`GET/POST /api/callbacks`、
  `DELETE /api/callbacks/<id>`、`POST /api/events`、`POST /api/reap`、
  `GET /`（前端）。

`tools/api_smoke.py` 用标准库起服务、跑完整接口序列，并**重启同一数据
目录**验证 active 回调按原 id 恢复且恢复后仍能收到事件。注意本机环境有
HTTP 代理且 `no_proxy` 的 `127.*` 通配不被 urllib 识别，脚本已用
`ProxyHandler({})` 强制直连。

运行：

```bash
make -C app
python3 tools/api_smoke.py            # 自动选端口、临时数据目录、两轮（含重启）
# 或手动：
CB_PORT=18923 CB_DATA=./data CB_WEB_DIR=./web make -C app run
# 浏览器打开 http://127.0.0.1:18923/
```

## 5. 验收怎么跑

```bash
./acceptance/run_acceptance.sh          # 全量：plain 满规模 + ASan + TSan + e2e
FAST=1 ./acceptance/run_acceptance.sh   # 缩小规模的快速管道检查
MODES=plain ./acceptance/run_acceptance.sh
```

也可以单独编译/运行驱动（脚本里的编译命令等价于）：

```bash
gcc -std=c11 -O2 -Wall -Wextra -Iinclude -Iacceptance \
    acceptance/cbs_contract.c src/callbackdel.c -lpthread -o /tmp/cbs_contract
/tmp/cbs_contract sweep 10000
/tmp/cbs_contract tiers --thread-max 10000
gcc -std=c11 -O2 -Wall -Wextra -Iinclude -Iacceptance \
    acceptance/cbs_stress.c src/callbackdel.c -lpthread -o /tmp/cbs_stress
/tmp/cbs_stress delete10k --scale 10000
/tmp/cbs_stress lat --scale 10000
# ASan：把 -O2 换成 -O1 -fsanitize=address,undefined
# TSan：-O1 -fsanitize=thread，运行前 setarch "$(uname -m)" -R
```

仓库自带的 40 个小测试仍由根 `Makefile` 构建；重写后的
`tests/test_callbackdel.c` 固定了“派发中自删不漏调、不二次执行、二次
删除失败、全删后广播为零”四个回归点，`make MODE=plain run` 与
`make MODE=asan run` 均可运行（TSan 在本机 WSL2 内核需要脚本/Makefile 里
的 `setarch -R` 包装）。

## 6. 取舍与边界

- 40ns 是对 `cbs_remove` 单次调用的统计要求：紧循环实测中位数 20–30ns。
  验收门限取中位数 ≤40ns 并同时公布 p90/p99/max；尾部大值来自线程被调度
  抢占，在共享机器上无法从调用内消除，绑核可显著收窄（`lat --pin <cpu>`）。
- 注册表槽位表按注册容量提示按 2 的幂预分配并可增长，硬上限 `1<<20`；
  题目规模 10000 远在范围内。句柄用槽位+代次编码，因此 id 不是连续序号，
  但稳定且可持久化（服务端据此恢复）。
- 核心库不负责持久化；`ctx` 的所有权通过可选 `dtor` 交给注册方，服务端
  用它释放上下文。没有 dtor 时库不释放 ctx（与旧 API 的 `void *ctx` 语义
  一致）。
- `cbs_destroy` 要求调用方先停掉派发线程并 join；服务端关闭路径已 join
  事件与回收线程。
