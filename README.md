# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

> WSL2 内核下 TSan 直接运行可能报 `unexpected memory mapping`，
> Makefile 的 `run` 目标已自动用 `setarch $(uname -m) -R` 包装；
> 手动跑 TSan 二进制时同样加该前缀。

## callbackdel：回调删除并发契约（已重做）

`include/callbackdel.h` / `src/callbackdel.c` 原来是定长数组 + 裸下标遍历，
删除与派发无同步，存在二次执行、漏调与上下文 use-after-free。重做后提供
带代次句柄的状态机注册表：锁内快照 + 引用计数保活 + 批量回收队列，
保证删除后不再调用、在飞回调跑完才释放、二次删除返回 `CBS_E_NOTFOUND`、
删除热路径中位约 20–30ns。

完整验收（N=1..10000 逐档、万次删除零二次执行、门控对账、40ns 延迟、
ASan/TSan、服务端/回调表/接口/前端/重启恢复 e2e）：

```
./acceptance/run_acceptance.sh        # 全量，日志在 acceptance/reports/
FAST=1 ./acceptance/run_acceptance.sh # 快速档
```

设计说明与逐条证据见 `docs/callbackdel-redesign.md`，套件说明见
`acceptance/README.md`。

题目描述的服务端形态在 `app/`（C HTTP 服务 + JSONL 回调表 + 事件 worker +
批量回收线程）与 `web/index.html`（状态面板）：

```
make -C app
python3 tools/api_smoke.py            # 接口/持久化/重启恢复冒烟
# 或手动启动后打开 http://127.0.0.1:18923/
CB_PORT=18923 CB_DATA=./data CB_WEB_DIR=./web make -C app run
```
