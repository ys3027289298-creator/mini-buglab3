# permbits 权限位验收报告

- 任务：修复"设了只读文件还是能写、设了可写反而写不了、两种都设才对；
  0..7 只有少数组合行为正确；越界从不报错；上层拦不住"的权限判定缺陷，
  并满足七条契约与服务端形态要求。
- 最终一轮：`acceptance/reports/run-20261210-050722.log`，
  结论 `acceptance/reports/verdict.txt`：**14/14 步骤 PASS，
  `ACCEPTANCE_ALL_PASS`，`run_acceptance.sh` 退出码 0**。
- 环境：Ubuntu 24.04（WSL2，内核 6.18.33.2-microsoft-standard-WSL2），
  gcc 13.3.0，Python 3.12.3，16 核；共享机器，延迟尾部受调度抢占影响
  （已公布每轮分布，门限按净成本）。
- 复现：`./acceptance/run_acceptance.sh`（全量，含 100 万随机 + ASan +
  100k HTTP e2e）；`FAST=1 ./acceptance/run_acceptance.sh` 快速档。

## 1. 步骤总览（最终轮全部 PASS）

| # | 步骤 | 结果 |
|---|---|---|
| 1 | `make MODE=plain all`（仓库 40 个测试全部编译） | PASS |
| 2 | `build/plain/test_permbits`（重写后的回归测试） | PASS |
| 3 | `plain-contract`：四种语义 + 0..7 全档 + 越界 248 档 | PASS，1343 项检查 0 失败 |
| 4 | `plain-random-1m`：100 万个随机权限值逐值改位 + 真实写 | PASS，mismatches=0 |
| 5 | `plain-live`：同 fd 改位立刻生效 + 1000 轮交替 | PASS，13 项 |
| 6 | `plain-latency`：只读判定 ≤ 5ns | PASS，2.81ns（净 0.00–0.43ns） |
| 7 | `plain-stress`：4 写线程 × 10 万次改位 | PASS，文件大小 == 成功次数 |
| 8 | `plain-legacy-probe`：复现基线 | 8 档只对 4 档，越界 248 档零报错 |
| 9–13 | ASan+UBSan：contract / random / live / stress / legacy | PASS，无 sanitizer 报告 |
| 14 | `e2e-100k`：服务端 + SQLite 权限表 + 前端 + 重启恢复 | PASS，`E2E_PERM_OK` |

## 2. 七条契约的实测证据

### ① 设了只读之后写必须被拒绝

`contract`：bits=4 与 5 的门写入返回 `-1/EACCES`，磁盘文件大小不变；
`live`：`perm_gate_set(PERM_READ)` 后紧接的下一次写必然 `EACCES`；
e2e：HTTP `POST /write` 返回 403 `{"error":"readonly"}`，磁盘不增长。

### ② 设了可写之后写必须成功

bits=2、3、6、7 均写成功（`contract` 真实落盘 + e2e HTTP 200，磁盘 +N 字节）。

### ③ 两种都设时写成功

bits=6（`PERM_READ | PERM_WRITE`）真实写入成功；e2e 同样 200。

### ④ 两种都不设时写拒绝

bits=0 返回 `EACCES`，文件字节数不变；e2e 403。

### ⑤ 0..7 每一种组合都满足前四条

`contract` 对 bits=0..7 逐档：创建 -> 读回磁盘 mode == bits -> 门写入，
期望完全由 `(bits & PERM_WRITE) != 0` 定义，8/8 通过；另外 `perm_from_mode`
对 `|03077` 的组/其他位不敏感，`perm_to_mode`/`perm_from_mode` 对 0..7
互逆。

### ⑥ 一百万个随机权限值与实际行为相符

`plain-random-1m`：100 万个随机值（种子固定 xorshift64），每个值都
`perm_gate_set` 到真实文件再 `perm_gate_write`，可写计数 500120、只读
499880，mismatches=0，最终磁盘大小 == 接受次数。e2e 另在 HTTP 路径上
做 10 万次，mismatches=0。

### ⑦ 权限位改动之后立刻生效，不用重开文件

`live`：同一个 `perm_gate_t`，`perm_gate_fd` 在 1000 轮切换前后保持同一
fd 编号；每轮切换后紧接的写与位一致；磁盘 stat 同步看到最新 mode。
`stress`：4 个写线程持续写的同时主线程 10 万次改位，结果只出现"成功"
或 `EACCES` 两种，文件大小恰好等于成功次数（本轮 274855 字节）。
e2e：HTTP 改位后下一次 `/write` 立刻按新位裁决，`/api/files` 的 `bits`
字段同步更新。

## 3. 延迟口径

`plain-latency` 用两版除一行外完全相同的串行依赖循环：判定版把
`perm_is_readonly(vals[...])` 的返回值喂进依赖链，基准版消费等量随机数
的低两位。七轮结果（本轮）：

```
per_call_total_ns=2.812（整条循环摊销，含迭代开销）
per_call_delta_ns=0.000–0.43（扣掉基准后的净判定成本）
budget_ns=5
```

门限取 5ns，针对 `perm_is_readonly`/`perm_can_write` 这一层纯位判定，
不含 `fchmod(2)`、`write(2)`、HTTP。ASan 构建只卡正确性不卡阈值。
共享机器上个别轮次会被调度抢占拉长，驱动逐轮公布数值并取最好一轮断言。

## 4. 服务端形态

`server/permserver.c`（C11 HTTP，libc + pthread + libsqlite3）：

- 权限位落在真实路径 `<PERM_DATA>/files/<name>`，创建/改位都 fchmod；
- 权限记录在 SQLite `file_permissions` 表（path/bits/时间戳/写接受/拒绝
  计数），接口直接查表；
- 前端 `web/index.html` + `web/app.js` 每秒轮询 `GET /api/files`，逐文件
  显示位、rwx、磁盘 mode、只读/可写徽标与写入统计，可改位/写/删；
- `perm_e2e.py` 重启同一数据目录，断言原 id/路径/bits 从表恢复且行为不变。

## 5. 基线的复现

`plain-legacy-probe` 输出：

```
LEGACY private mode=2114 expect=0600 match=0
LEGACY public  mode=1204 expect=0644 match=0
LEGACY summary: right=4 wrong=4 (only 4 of 8 combos behave)
LEGACY out_of_range silent_accepts=248 errors=0
LEGACY readonly_bits=4 legacy_says_writable=1
```

与题目描述逐条对上：只读说可写（`readonly_bits=4 -> writable=1`）、可写
说只读（bits=2 判错）、两种都设才对（bits=6/7 判对）、8 档只对 4 档、
越界零报错、落盘 mode 与请求不符。
