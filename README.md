# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## sprintf2：容量约束格式化重做

`src/sprintf2.c` 的 `row_format` 旧实现把 `cap` 传进来却没用，直接
`sprintf(out, "%d,%s,%.3f", ...)`，长记录名会写穿调用方栈缓冲；返回值还是
格式化函数给的期望长度。现已重做：

- 单遍、容量受限写入：只写 `out[0..cap-1]` 并补 NUL，容量一到即停，绝不越界；
- 返回值改为**实际写入的字节数**（= `strlen(out)`）；超长用 `row_format_ex`
  的 `truncated` 标志表达，截断不是错误；`-1` 仅用于非法参数；
- 短记录与旧 `sprintf` 输出逐字节一致（`%.3f` 仍由同一 libc 转换器渲染）；
- 单次格式化 P99 ≈ 0.5 µs（硬线 6 µs，见 R4 报告）。

设计与九个调用点（四个旧语义判断点）迁移说明：[`docs/sprintf2-redesign.md`](docs/sprintf2-redesign.md)。

### 四份验收（分开测）

```bash
./verify.sh                 # 一键：契约测试(plain+asan) + 四份验收 + 接口冒烟 + 基线证据
./acceptance/run_acceptance.sh   # 只跑 R1–R4，报告在 artifacts/acceptance/summary.md
```

| 编号 | 内容 | 结果 |
|---|---|---|
| R1 | 真实样本完整性：95 条语料逐字节对比 + 200 万随机/边界差分 | 0 不一致 |
| R2 | 超长截断：20 种名称长度 × 容量矩阵 + 前后金丝雀 + ASan | 560 组守卫 0 违规 |
| R3 | 返回值逐条比对：1524 个用例 | 0 不符 |
| R4 | 单次格式化分位数（200 万次，`-g` 与 Makefile 一致） | P99=498–616 ns ≤ 6000 ns |

基线崩溃证据（修复前 stack smashing / ASan stack-buffer-overflow）：
`artifacts/acceptance/baseline_overflow.log`。

### 数据库日志表与前端

九个调用点流水线把每次格式化（站点、容量、实际长度、截断、耗时、输出行）写入
SQLite 表 `format_log`（`artifacts/rowlog.db`）；C HTTP 服务提供
`/api/stats`、`/api/rows`、`POST /api/format`，`web/index.html` 按接口展示每次长度。

```bash
make -C app all
./app/build/rowpipe --selfcheck                      # 九个调用点迁移自检
./app/build/rowpipe --db artifacts/rowlog.db \
    --samples acceptance/samples/real_rows.tsv --cycles 2
./scripts/serve.sh                                   # http://127.0.0.1:18080/ （PORT 可覆盖）
./scripts/e2e_smoke.sh                               # 重建库 + 起服务 + 22 项接口断言
```

> 共享机器上 18080 可能被占用；`e2e_smoke.sh` 未指定 `PORT` 时自动选择空闲端口。
