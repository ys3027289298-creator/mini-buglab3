# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## 指针按步数 × 元素宽度移动（ptrmove）

缺陷：把“步数”直接当成字节偏移，漏乘元素宽度。移 0 步时结果恰等于起点，
所以看上下文都是对的；移 1 步以上开始偏，步数越大偏得越多，
读出的是相邻元素的内容。错误偏移通常仍落在缓冲内部，
所以越界报告一次都没有。

契约（与 C 语义一致，服务端读路径、验收测试、基准共用同一实现）：

    走到的字节位置 = 起点 + 步数 × 元素宽度

宽度 4（int）移 3 步 → 12 字节；宽度 1（char）移 3 步 → 3 字节。

### 组成

| 文件 | 作用 |
|------|------|
| `include/ptrmove.h` `src/ptrmove.c` | C 核心：`pm_position`（含溢出检查）/ `pm_move` / `pm_read_elem`（硬边界） |
| `tests/test_ptrmove.c` | 八条标准全量断言（宽度 1..32 × 步数 0..1,000,000 网格、逐字节读回、连续百万步） |
| `tests/bench_ptrmove.c` | 单次移动 ≤ 5 ns 的 -O2 闸门 |
| `server/server.py` | 服务端读路径：偏移由 C 核心计算，每次读取落 SQLite 偏移表 |
| `server/dataset.py` `server/ptrmove_bridge.py` | 确定性元素 oracle + ctypes 桥接 |
| `server/web/index.html` | 前端：显示位置公式，按接口展示偏移表每次读的位置 |
| `scripts/verify_ptrmove.sh` | 一键验收（ASan 全量 + O2 复跑 + 纳秒闸门 + E2E） |

### 验收

```
bash scripts/verify_ptrmove.sh        # 或 make verify-ptrmove
```

对应八条标准：

1. 移 N 步位置 = 起点 + N × 宽度 —— 全量网格逐档断言；
2. 移 0 步不移动；
3. 起点改变后步长项 N × 宽度 不变；
4. 读出的值属于那一步的元素 —— 逐字节 oracle 比对；
5. 单次移动 ≤ 5 ns —— `-O2` 依赖链基准，多轮最小值判定；
6. 连续移 1,000,000 步后位置 = 起点 + 总步数 × 宽度 —— 每个宽度实际走一遍；
7. 宽度 1..32 每一档都满足 1/2/3；
8. 步数 0..1,000,000 每一档都满足 1/2 —— 每个宽度全量扫。

### 服务端与偏移表

```
make libptrmove                       # 构建 C 核心共享库
make ingest-ptrmove                   # 跑一批真实读取，落 SQLite 偏移表
make server-ptrmove PORT=18091        # 起服务 + 前端 http://127.0.0.1:18091
```

- 接口：`POST /api/datasets` 建数据集；`POST /api/reads` 按
  `{dataset,start_pos,steps}` 读一个元素；`GET /api/offset-records`
  取偏移表；`GET /` 前端页面。
- 偏移表 `offset_records`（视图 `offset_table`）每次读取一行，
  记录起点、宽度、步数、C 核心算出的 `position` 与读到的值；
  越界请求也会落 `out_of_range` 记录，不会静默错读。
- 服务端读路径不自己算偏移：位置来自 `libptrmove.so` 的 `pm_position`，
  读取来自 `pm_read_elem` —— 与验收测试、基准链接的是同一份代码。
