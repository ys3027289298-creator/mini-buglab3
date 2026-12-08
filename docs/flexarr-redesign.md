# flexarr 消息体重做：分界约定与读写点改造清单

## 分界约定（新）

一起分配：一条消息 = `msg_new` 的一次 `malloc`，头与数组同块。

```
+-----------+------+------------------+
| magic (4) | n(4) | body[0..n-1]     |
+-----------+------+------------------+
|<- sizeof(msg_t) ->|<- n*sizeof(int)->|
```

- 分界只有一条：`sizeof(msg_t)`。分配大小只由 `msg_new` 计算
  （`sizeof *m + n * sizeof m->body[0]`），调用方不再自己加头。
- 元素个数合法区间 `[1, MSG_MAX_N]`（即 1..300），区间外 `msg_new` 返回 NULL。
- 遍历规则：上层保存分配时传给 `msg_new` 的个数，遍历（`msg_sum`）时原样
  传回；接口与头里的 `n` 交叉比对，头被写坏（magic 或 n 变了）时拒绝遍历，
  不跟着坏边界走。
- 取舍：选"一起分配"是因为单次分配预算 90ns 足够（实测 P99≈14ns，见
  `tests/test_flexarr_perf.c`），且分配次数不翻倍、不引入新的锁竞争；
  代价——每处读写都要走分界——由下面的接口收口，调用方无可记错。

## 读写点改造清单（两处，全部按新分界走，无新旧混用）

| # | 读写点 | 位置 | 旧行为 | 新行为 |
|---|--------|------|--------|--------|
| 1 | 写元素 `msg_set` | src/flexarr.c:31 | 裸写 `m->body[i]`，无边界检查 | 先验头（magic + n 区间），再查 `i < n`，越界返回 -1 不落内存 |
| 2 | 读/遍历 `msg_sum` | src/flexarr.c:43 | 按头里的 `m->n` 遍历，头坏则边界跟着坏 | 调用方传入分配时的个数，与头交叉比对，不一致或头坏返回 -1，不遍历 |

配套改动：

- 分配点 `msg_new`（src/flexarr.c:12）：旧 `malloc(sizeof(int)*n)` 漏头部
  → 新 `malloc(sizeof *m + n*sizeof m->body[0])`，头数组一次分完；
  写入 magic 与 n；n 出区间拒绝。
- 新增 `msg_free` / `msg_len` / `msg_get`（src/flexarr.c:23,27,37），
  所有读写都经接口，调用方不直接碰 `body`。
- 头文件 include/flexarr.h：布局图、分界、遍历规则写在结构体上方注释。
- 调用方 tests/test_flexarr.c 全部改走新接口（仓库内无其他调用方，
  `grep -rn "msg_" src include tests` 已确认）。

## 验收结果（四份分开测）

| 验收 | 测试 | 结果 |
|------|------|------|
| 全区间越界检查（n=1..300） | tests/test_flexarr_bounds.c，MODE=asan | PASS，ASan+UBSan 零报告 |
| 元素个数遍历比对（头写坏不连带） | tests/test_flexarr_count.c | PASS |
| 单次分配分位数（P99 ≤ 90ns） | tests/test_flexarr_perf.c，MODE=plain | PASS，P99≈14ns |
| 读写点改造清单 | 本文档 | 见上表 |

注：性能门槛针对生产分配器（plain 模式）；ASan 的检测分配器不在性能
验收范围内，perf 测试在 asan 构建下自动跳过。拆开分配的方案未采用，
因此"分配次数翻倍后的锁竞争"不适用——一起分配下分配次数不变。

## 复现

```
make MODE=plain build/plain/test_flexarr_bounds && ./build/plain/test_flexarr_bounds
make MODE=asan  build/asan/test_flexarr_bounds  && ./build/asan/test_flexarr_bounds
make MODE=plain build/plain/test_flexarr_count  && ./build/plain/test_flexarr_count
make MODE=plain build/plain/test_flexarr_perf   && ./build/plain/test_flexarr_perf
```
