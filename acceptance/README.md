# callbackdel 验收套件

总入口：

```bash
./run_acceptance.sh            # plain 满规模 + ASan + TSan + 服务端 e2e
FAST=1 ./run_acceptance.sh     # 快速档
MODES=plain ./run_acceptance.sh
```

产物：

- `reports/verdict.txt`：每个步骤 PASS/FAIL；
- `reports/run-<时间戳>.log`：本轮完整输出（含每个驱动的原始日志）；
- `reports/<序号>-<步骤名>.log`：单步原始日志；
- `reports/key-metrics.txt`：关键指标行（SWEEP/TIER/LIFE/DELETE10K/DBLRACE/
  STORM/LAT/E2E）汇总；
- `latest.log`：最新一轮总日志副本。

驱动（可单独编译运行，编译方式见 `run_acceptance.sh` 的 `build_driver`）：

| 文件 | 子命令 | 覆盖的要求 |
|---|---|---|
| `cbs_contract.c` | `sweep <Nmax>` | N=1..Nmax 每档：删第一个、二次删除失败、广播只调其余、被删者零调用 |
| `cbs_contract.c` | `tiers [--thread-max K]` | 关键档位（含 1 与 10000）线程化门控对账；回调在飞时删除；错峰放行；恰好一次 |
| `cbs_contract.c` | `life [--iters L]` | 删除不阻塞、二次删除失败、上下文魔数在回调返回前有效、reap 引用计数时机、dtor 恰好一次 |
| `cbs_stress.c` | `delete10k [--scale N] [--work W]` | 每回合“单播 vs 删除”竞态 + 连删两次；`double_exec` 必须为 0 |
| `cbs_stress.c` | `dblrace [--scale N]` | 同一 id 两线程并发删除，恰好一个成功一个 NOTFOUND |
| `cbs_stress.c` | `emit-storm [--seconds S] ...` | 多轮注册/广播/删空/回收循环，魔数校验 + 库计数守恒；配合 ASan/TSan |
| `cbs_stress.c` | `lat [--scale N] [--trials T] [--gate-ns G] [--pin CPU]` | `cbs_remove` 延迟分布，中位数超过门限（默认 40ns）退出非零 |
| `../tools/api_smoke.py` | （由脚本调用） | 服务端回调表落盘、HTTP 状态/删除/事件/回收、前端、重启按原 id 恢复 |

TSan 在本机 WSL2 内核需要 `setarch "$(uname -m)" -R` 关闭 ASLR，
`run_acceptance.sh` 已自动包装；直接运行 TSan 二进制若报
`unexpected memory mapping`，同样加该前缀。
