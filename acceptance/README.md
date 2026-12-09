# permbits 验收套件

`include/permbits.h` / `src/permbits.c` 是权限位的唯一实现。总入口：

```bash
./acceptance/run_acceptance.sh              # plain 满规模 + ASan + 服务端 e2e
FAST=1 ./acceptance/run_acceptance.sh       # 快速档
MODES=plain ./acceptance/run_acceptance.sh  # 只跑 plain
SKIP_E2E=1 ./acceptance/run_acceptance.sh   # 跳过服务端
```

产物：

- `reports/verdict.txt`：每个步骤 PASS/FAIL；
- `reports/run-<时间戳>.log`：本轮完整输出；
- `reports/<序号>-<步骤名>.log`：单步原始日志；
- `reports/key-metrics.txt`：关键指标行（合同/随机/实时/延迟/并发/e2e）汇总；
- `latest.log`：最新一轮总日志副本。

## 驱动

| 文件 | 子命令 | 覆盖的要求 |
|---|---|---|
| `perm_contract.c` | `contract` | 四种语义组合；0..7 每档真实落盘 + 门写入；位/mode 互逆；越界 248 档报 EINVAL |
| `perm_contract.c` | `random` | 100 万个随机权限值，逐值"判定 + 真实写"对账；磁盘字节数 == 接受次数 |
| `perm_contract.c` | `live` | 改位后同 fd 立刻生效；1000 轮交替；磁盘位同步；fd 不重开 |
| `perm_contract.c` | `latency` | 只读判定 ≤ 5ns：串行依赖链 + 等量基准差，七轮取最好并公布每轮 |
| `perm_contract.c` | `stress` | 4 写线程 × 10 万次改位：结果只有成功/EACCES，文件大小 == 成功次数 |
| `perm_legacy_probe.c` | — | 复现基线缺陷：8 档只对 4 档、越界 248  silently accepted、只读判定说可写 |
| `perm_e2e.py` | — | 服务端 HTTP：创建/改位/写入、SQLite 权限表、前端、重启恢复 |

单独编译：

```bash
gcc -std=c11 -O2 -Wall -Wextra -Iinclude \
    acceptance/perm_contract.c src/permbits.c -lpthread -o /tmp/perm_contract
/tmp/perm_contract contract
/tmp/perm_contract random      # PERM_RANDOM_N=1000 可缩小
/tmp/perm_contract latency
gcc -std=c11 -O2 -Wall -Wextra -Iinclude -Iserver \
    server/permserver.c server/permdb.c src/permbits.c -lpthread -lsqlite3 \
    -o acceptance/build/permserver
python3 acceptance/perm_e2e.py # PERM_E2E_RANDOM=2000 可缩小
```

## 口径

- 5ns 预算针对 `perm_is_readonly` / `perm_can_write` 这一层纯位判定（`static
  inline`，一次与比较），不含 fchmod / write(2) / HTTP。延迟驱动用两版
  除一行外完全相同的串行依赖循环，扣掉基准后报数与门限；ASan 构建只卡
  正确性。
- "一百万个随机权限值"在 `plain-random-1m` 用 `perm_contract random` 对
  真实文件做 100 万次改位 + 写入；`e2e-100k` 另外在 HTTP 路径上做 10 万次
  （全量 100 万 HTTP 往返约数分钟，快速档缩减）。
- 服务端 `permserver` 的权限表是 SQLite `file_permissions`（path/bits/
  时间戳/接受/拒绝计数），磁盘文件 fchmod 到同一份位；重启时按表恢复。
