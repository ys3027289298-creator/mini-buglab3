# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## stackret：返回局部数组地址的重做

### 缺陷

`make_buf` 原先返回函数内 64 字节栈数组的地址。函数返回后该栈帧归
别人所有；开启优化后返回值可能被直接算空，上层读第一个字节读到零
（或段错误）。不开优化和开优化行为不一致。

### 重做方案（二选一，已选定：调用方传缓冲）

| 方案 | 好处 | 代价 | 结论 |
|------|------|------|------|
| 调用方传缓冲 | 零分配，热路径无 malloc | 调用点要改 | **采用** |
| 堆分配 | 接口签名不动 | 8 万次/秒 => 每秒多 16 万次分配器调用，落在热路径 | 不采用 |

新接口（见 `include/stackret.h`）：

```c
/* 调用方拥有 out，缓冲存储期由调用方决定；函数不分配、不持有、不返回内部地址 */
size_t make_buf(char *out, size_t cap, int n);
int    use_buf(const char *b, int n);
```

生命周期约定（写在头文件注释里，具有约束力）：

- `out` 由调用方提供（栈数组或堆块均可），所有权始终在调用方；
- `make_buf` 内部零 `malloc/calloc/realloc`，因此没有需要被调方释放的
  内存，分配与释放在调用方处自行配对；
- 返回值是写入字节数（不再是指针），任何返回路径上都不存在指向本函数
  栈帧的指针，返回后 `out` 任何时刻都可读；
- 契约：`out != NULL && cap >= 1`，写 `min(n, cap-1)` 个内容字节并始终
  补 `'\0'`；`n < 0` 视同 0。

实现上用 26 字母常量表 + 定长 `memcpy` 拼装，不依赖编译器循环展开，
保证 `-O0` 与 `-O2` 下单次拼装耗时形态一致，P99 在 50ns 预算内。

### 构建：两档优化

```
make OPT=O0 ...   # 不带优化
make OPT=O2 ...   # 开优化（默认）
```

产物按 `build/<MODE>/<OPT>/` 分目录，两档互不覆盖。计时原语
`tests/ticks.c` 固定以 `-O2` 编译，排除测量代码自身的 O0 噪声。

### 四份验收（分开测、分开存）

| 检查 | 程序 | 内容 |
|------|------|------|
| 返回之后的存活性 | `test_stackret_liveness` | 深栈覆盖被调函数旧栈帧后，缓冲逐字节保持，200 轮 |
| 分配与释放配对 | `test_stackret_pairing` | 拦截 malloc/free：`make_buf` 零分配，调用方堆路径 1:1 配平 |
| 地址归属段 | `test_stackret_segment` | 解析 `/proc/self/maps`：栈缓冲在 `[stack]`、堆缓冲在 `[heap]`，绝不落在被调函数帧 |
| 单次拼装分位数 | `test_stackret_latency` | TSC 计时 20 万样本，输出 min/p50/p90/p99/p99.9/max，P99 <= 50ns |

另有 `test_stackret` 覆盖 8 个调用点形态（栈/堆/截断/零长/负值/
cap=1/缓冲复用/use_buf 拼装）。ASan 下配对测试因拦截器冲突自动跳过
（由 LSan 与堆用例覆盖），段测试兼容 ASan fake-stack。

### 服务端 -> 数据库 -> 前端链路 + 一轮压测

```
acceptance/run_stress.sh
```

脚本起标准库 HTTP 服务端（`acceptance/server.py`），`POST /run` 触发
`-O0` 与 `-O2` 各跑一次，结果逐行落 SQLite 响应表
（`artifacts/acceptance/stackret_accept.db` 的 `response_table`），
前端 `acceptance/frontend.py` 按接口取回：

```
GET /health                         健康检查
GET /runs                           历次压测
GET /results?run_id=&opt=&check=    按轮次/优化档/检查项取回
GET /consistency?run_id=            O0/O2 一致性（不同就露）
```

一致性判定比较 verdict、退出码与功能判定行；延迟的 O0/O2 数值差属
代码生成差异，仅作信息项，以「两档都在 50ns 预算内且 verdict 相同」
为准。
