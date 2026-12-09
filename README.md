# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## reentrant 模块（并发/重入缓冲缺陷）验收

`src/reentrant.c` 已改为每线程 `_Thread_local` 轮转缓冲环，修复跨线程覆盖与
重入覆盖，单次调用在项目默认 `-O0 -g` 下均值约 23–30ns（门限 60ns）。

八条验收标准（双线程各千万次零串、线程数 2..64 全档、重入深度 1..16、
一小时浸泡、串行/并发一致、60ns 延迟）的独立验证程序与一键脚本见
[`acceptance/README.md`](acceptance/README.md)：

```
bash acceptance/run.sh                     # 完整证据链（R1–R8 + 负对照）
./build/plain/test_reentrant               # 仓库内断言回归（make build/plain/test_reentrant）
```

完整一小时口径：`SOAK_SECONDS=3600 bash acceptance/run.sh`。
