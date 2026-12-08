# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## 配置变更锁层级重做（本工作单）

`lockorder` 的混合变更路径曾在外层已持两把非递归锁后又走同一加锁函数，
压测数分钟自死锁。已按**拆内层**方案重做：内层 `*_held` 函数不再加锁、
前提写入函数名与注释，外层按固定层级 `NET(1) -> STORE(2) -> LOG(3)` 加锁，
层级图运行时记录并 DFS 成环检查（无环）。

配套实现了完整配置变更系统：SQLite 读变更内容（`src/cfgdb.c`）、
HTTP 接口 + 单文件前端（`src/httpsrv.c`、`server/cfgserver.c`、`web/index.html`）、
变更记录落 append-only 变更日志（`src/changelog.c`）。

```bash
bash tools/acceptance.sh     # 完整验收，证据在 artifacts/measure/SUMMARY.md
bash tools/measure.sh        # 只量四份数据（混合走完/层级成环/并发等待/单次分位）
make run                     # 全量测试；test_lockorder 修复后不再挂死（整轮约 3s）
make server                  # 构建 build/<MODE>/cfgserver
./build/plain/cfgserver      # 默认 127.0.0.1:18080，前端 http://127.0.0.1:18080/
```

设计细节、层级图、三个调用入口与阈值结果见 [`docs/lock-hierarchy.md`](docs/lock-hierarchy.md)。
注：其余 39 个 `test_*` 是 buglab 保留的缺陷演示，部分会以信号崩溃退出，属预期。

