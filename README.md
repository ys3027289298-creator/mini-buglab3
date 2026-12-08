# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## 信号处理器改造（异步信号安全 + 无锁环形缓冲）

详见 [SIGNAL_HANDLER_DESIGN.md](SIGNAL_HANDLER_DESIGN.md)。

```
# 单元测试：无锁环形缓冲与 total==consumed+dropped 不变量
make MODE=plain all
./build/plain/test_sigring
./build/plain/test_sigctx

# 服务（主循环消费 + HTTP 频率回显 + sqlite 落库）
make MODE=plain service
./build/plain/sigservice --port 8080 --ring 4096 --db data/s.db --log data/s.log

# 处理器符号机器审计：证明无锁/无分配/无格式化/无 libc 调用
python3 -I tools/audit_handler.py build/plain/sigservice artifacts/acceptance

# 十分钟信号压测，产出四份独立验收数据到 artifacts/acceptance/
python3 -I tools/stress_test.py build/plain/sigservice 600 18200

# 前端按接口回显频率（服务端落 freq_config 表）
python3 -I frontend/frontend.py set http://127.0.0.1:8080 50000
```

四份验收数据（分开记录，互不混写）：

| 文件 | 数据 |
|------|------|
| `artifacts/acceptance/01_liveness.*` | 十分钟压测存活性 |
| `artifacts/acceptance/handler_symbols.*` | 处理器内被调函数符号清单 |
| `artifacts/acceptance/03_latency_quantiles.*` | 处理一次信号的分位数 |
| `artifacts/acceptance/04_ring_overflow.*` | 环形缓冲满的丢弃计数 |
