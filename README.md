# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## 统一描述符生命周期

`src/fdlife.c` / `include/fdlife.h` 是唯一负责打开与关闭描述符的模块。散在
`fdleak`、`errnoreset`、`mreuse`、`permbits`、`dupclose` 里的 `open`/`dup`/`close`
已全部收口到它；`src/` 下除 `fdlife.c` 外不再直接调用这些系统调用。

- 调用方只持有 `fdh_t` 句柄（池内序号），不持有 `int` 描述符。
- 成功、读失败、写失败、打开失败、池满，都走同一个 `fdlife_close`。
- 进程常驻描述符有硬上限：`FDLIFE_CAP = 192`，池满时打开返回 `FDH_INVALID`，
  不会因请求增长；超过上限的打开会当场关闭新描述符。
- 句柄刻意保持很轻（一个序号 + 池里一条 `{fd, owner}`），因此生命周期可以
  承担所有关闭责任，而不把额外资源所有权塞进句柄。

### `read_many` 返回值约定（本次变更）

旧：`int read_many(paths, n, buf, sz)` 只回成功计数。
新：`int read_many(paths, n, buf, sz, &stats)`，`stats` 区分三类结果：

| 字段 | 含义 |
|---|---|
| `ok` | 完整读到的个数（`read` >= 0） |
| `open_failed` | 打不开的个数（`open` 失败） |
| `read_failed` | 打开了但读不了的个数（`read` 失败） |

返回值：`0` 全成功；`1` 存在失败；`-1` 参数无效。旧式调用方只需读
`stats.ok` 即可保持原有语义。

## 运维曲线

```
make ops
python3 -I ops/collect_fd.py --db build/ops/fd_ops.db --snapshot-bin ./build/ops/fd_opsd
python3 -I ops/serve_api.py --db build/ops/fd_ops.db --www ops/web --port 8100
# 前端 http://127.0.0.1:8100/ ，接口 /api/fd_series?hours=48
```

`fd_ops` 表每小时一行（`ts_hour` 为主键）；`fd_opsd` 通过 `/api/fd` 暴露
`fdlife_live()` / `fdlife_capacity()` / `fdlife_open_failures()`。前端是单序列
折线：2px 线、发丝网格、端点直接标注、十字准线 tooltip、可展开数据表、亮/暗两套色。

## 验收

四份数据分开落在 `results/`，互不合并：

```
make acceptance BASE_DIR=<HEAD 原始源码的独立检出目录>   # 需要用于对照的旧实现
```

| 编号 | 文件 | 内容 |
|---|---|---|
| 1 | `results/n1_equiv.txt` | 读配置等价（套件 stdout/退出码 + 接口计数 + 旧调用方） |
| 2 | `results/n2_failure.txt` | 失败路径两类输入（打不开 / 读不了） |
| 3 | `results/n3_fd_curve.csv` | 批读十万次描述符曲线（旧/新并存） |
| 4 | `results/n4_timing.txt` | 一万文件批读耗时（受控每文件开销 + 端到端 P99） |

`BASE_DIR` 可用 `git archive HEAD | tar -x -C <新建空目录>` 生成。
`tools/` 与 `ops/` 只读，不会被当成业务代码链接进主库。
