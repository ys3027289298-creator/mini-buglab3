# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## 动态数组（reallocptr）扩容重做

缺陷：realloc 搬家后三处缓存的旧地址悬空；失败时旧指针被覆盖成空、数据丢失。
重做后两条铁律：**扩容只认 realloc 返回的新指针，任何缓存重新取；
失败路径先保住旧指针，成功之后才覆盖。**

### 四件套验收（结果分开记录在 `artifacts/results/`）

```
make -f vec.mk test       # 构建并运行，产出 01~05 五份日志
```

| 结果文件 | 内容 |
|----------|------|
| `01_readback.log`  | 30 万元素逐元素读值比对 |
| `02_allocfail.log` | 构造分配失败的丢数据检查（18 个搬家点 + 连续失败） |
| `03_cache.log`     | 三处缓存点改造清单的运行时验证 |
| `04_perf.log`      | 扩容次数计数 + 单次追加 P99（预算 40ns） |
| `05_stress.log`    | 200 轮多翻倍压测，随机搬家时刻注入失败 |

清单文档：`artifacts/results/00_cache_points_checklist.md`

### 扩容次数落数据库 + 前端

```
make -f vec.mk ingest                 # 真实追加跑出来的扩容事件写入 SQLite 扩容表
python3 -I server/vec_api.py          # 只读 HTTP 接口 + 前端，默认 http://127.0.0.1:8080
```

- 数据库：`artifacts/vec.db`，表 `vec_growth`（扩容表，每次搬家一行）、
  `vec_run`（长度/容量/扩容次数汇总）。
- 接口：`/api/array`（前端据此显示数组长度）、`/api/growth`（扩容表）、
  `/api/results`（四份验收结果）。
