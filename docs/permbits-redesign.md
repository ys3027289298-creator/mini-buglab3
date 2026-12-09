# permbits 权限位：缺陷根因与重做说明

对应模块：`include/permbits.h`、`src/permbits.c`、`tests/test_permbits.c`。
验收入口：`acceptance/run_acceptance.sh`；服务端链路：`server/permserver.c`、
`server/permdb.c`、`web/index.html`；接口冒烟：`acceptance/perm_e2e.py`。

## 1. 旧实现为什么会出现"只读能写、可写不能写"

基线 `src/permbits.c` 的全部逻辑只有两个 `open(2)`：

```c
int make_private(const char *path) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 1100);
    ...
}
int make_public(const char *path) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 644);
    ...
}
```

缺陷分三层：

1. **常量层：八进制写成了十进制。** `1100` 被编译器当成十进制一千一百，
   转成 mode 是 `0o2114`（属主 `--x` + 组 `r-x` + sticky/其他位混入）；
   `644` 是 `0o1204`。请求 0600 / 0644 的文件实际落盘 02114 / 01204，
   "设了只读照样能写"首先来自这里：属主写位在 `0o2114` 里确实是开的。
2. **判定层：看的不是写位。** 旧判定把"能读"等价成"能写"：
   `writable(bits) = bits & 4`。于是 bits=4（只读）返回"可写"，
   bits=2（可写）返回"只读"，bits=6（读写都设）恰好返回正确——这正是
   "0..7 逐位试只有几个组合行为对得上"的来源（8 档里只对 4 档）。
3. **越界层：没有值域检查。** bits≥8 的值照样按读位给结论，一天几十次
   误判、一次 `EINVAL` 都没有；上层拿这个判定决定拦不拦，自然拦不住。

`acceptance/perm_legacy_probe.c` 用同样的两组常量与同一个错判定复现了
这三层：8 档中 `right=4 wrong=4`，越界 248 档 `silent_accepts=248 errors=0`，
只读位 4 被旧判定报成 `writable=1`。

## 2. 重做后的结构

### 2.1 位语义只有一份定义

```
bit 2  1  0
    r  w  x
```

`PERM_READ=4 / PERM_WRITE=2 / PERM_EXEC=1`，合法 0..7。写权限唯一由
`PERM_WRITE` 决定：

```c
static inline int perm_valid(unsigned bits)   { return bits <= PERM_RWX; }
static inline int perm_can_write(unsigned bits) {
    return perm_valid(bits) && (bits & PERM_WRITE) != 0u;
}
static inline int perm_is_readonly(unsigned bits) { return !perm_can_write(bits); }
```

三个性质直接由实现保证，而不是靠调用方自觉：

- **只读与可写严格互补**：`perm_is_readonly(b) == !perm_can_write(b)`，
  不可能出现"既非只读也不可写"或"既只读又可写"。
- **越界一律拒绝**：`bits>7` 时 `perm_valid` 为假，判定返回 0（不可写），
  落盘/改位返回 `-1/EINVAL`。不会把 16 掩成 0、也不会把高位污染进相邻
  语义。
- **判定成本与值无关**：一次无符号比较 + 一次与，`static inline`，
  没有内存访问、没有系统调用、没有锁。延迟验收按批处理测量并扣掉基准
  循环开销。

### 2.2 磁盘 mode 只有两个方向的映射

```c
perm_to_mode(bits)   = (bits & 7) << 6      /* 0..0700，只映射属主三位 */
perm_from_mode(mode) = (mode >> 6) & 7
```

两个函数互为逆，`contract` 对 0..7 逐档断言 `perm_from_mode(perm_to_mode(b)) == b`，
并确认组/其他位（`|03077`）不会混进模型。`open(2)` 的 mode 会被 umask 削减，
所以创建后立即 `fchmod` 精确落位——`make_private` 得 0600、`make_public`
得 0644，不再受进程 umask 影响。

### 2.3 权限门：改动立刻生效且不重开文件

内核只在 `open(2)` 时检查一次权限；文件以"可写"打开后再 `chmod 0400`，
已开描述符照样能写。所以"改成只读之后下一次写必须被拒"不能只依赖内核，
必须在每次写之前做应用层裁决。`perm_gate_t` 就是这个门：

```c
typedef struct perm_gate {
    int             fd;      /* 常开描述符，只打开一次 */
    _Atomic unsigned bits;   /* 最新权限位，原子发布 */
    void           *lock;    /* 串行化 fchmod 与写 */
    char            path[PERM_PATH_MAX];
} perm_gate_t;
```

- `perm_gate_set`：在锁内对同一个 `fd` 做 `fchmod`，成功后
  `atomic_store(release)` 发布新位。没有重开、没有换描述符。
- `perm_gate_write`：锁内 `atomic_load(acquire)` 读最新位，位里没有
  `PERM_WRITE` 就返回 `-1/EACCES`，一次都不调用 `write(2)`。判定位与写入
  在同一临界区，`perm_gate_set` 无法插在两者中间。
- 因为判定用的是内存中的权威位，即使路径被删、文件被替换，门的行为仍然
  以最近一次 `perm_gate_set` 为准；fd 编号在整个生命周期里不变（验收断言
  1000 轮切换后 `perm_gate_fd` 仍是同一个值）。

并发下同样成立：4 个写线程与 10 万次改位交错，每次写的结果只能是"成功"
或 `EACCES`，磁盘文件大小恰好等于成功写次数——没有任何一次写越过门。

## 3. 八条要求与证据

所有数字由 `acceptance/run_acceptance.sh` 在本机实测，原始日志在
`acceptance/reports/`，关键指标在 `reports/key-metrics.txt`，结论在
`reports/verdict.txt`。

| 要求 | 验证方式 | 结果 |
|---|---|---|
| 设了只读 → 写拒绝 | `contract` 四条语义 + `live` 真实写入 | PASS |
| 设了可写 → 写成功 | 同上 | PASS |
| 两种都设 → 写成功 | `contract` bits=6 真实落盘写入 | PASS |
| 两种都不设 → 写拒绝 | `contract` bits=0 | PASS |
| 0..7 每档满足前四条 | `contract` 逐档创建 + 读回 mode + 门写入 | 8/8 PASS |
| 一百万个随机权限值与行为一致 | `random`：100 万次随机改位 + 真实写，逐值对账 | mismatches=0 |
| 判定只读 ≤ 5ns | `latency`：串行依赖链 + 等量基准差，七轮取最好 | 见 metrics |
| 改动立刻生效、不重开 | `live`（1000 轮）+ `stress`（4 线程/10 万次） | PASS |

延迟口径：5ns 是 `perm_is_readonly` / `perm_can_write` 这一层纯位判定的
预算，不含 `fchmod(2)`、`write(2)` 或 HTTP。`latency` 用两版除一行外完全
相同的串行依赖循环（判定版把返回值喂进依赖链，基准版消费等量随机数），
差值即判定成本；每轮同时公布"整条循环摊销"与"扣基准后的净成本"。ASan
构建只卡正确性不卡阈值。

## 4. 服务端形态

题目要求"权限位在服务端的文件路径上用，权限记录落数据库的权限表，前端
按接口显示每个文件的权限"。`server/permserver.c` 把核心库接成完整服务：

- **权限位在真实路径上**：每个文件 `<PERM_DATA>/files/<name>`，创建与改位
  都 `fchmod` 到磁盘，`GET /api/files` 返回的 `bits`/`mode`/`rwx` 与
  磁盘逐次核对一致。
- **权限记录落数据库**：SQLite `permissions.db` 的 `file_permissions` 表
  （`path UNIQUE`、`bits CHECK 0..7`、创建/更新时间、写接受/拒绝计数）。
  改位先过门再更新表；接口直接查表，不是旁路配置。
- **前端按接口显示**：`web/index.html` + `web/app.js` 每秒轮询
  `GET /api/files`，逐文件显示 id、路径、位、`rwx`、磁盘 mode、可写/只读
  徽标与写入统计；可改位、可写、可删。
- **重启恢复**：`perm_e2e.py` 用同一数据目录重启服务，断言原 id、原路径、
  原 bits 从 `file_permissions` 恢复，磁盘 mode 同步，只读仍拒绝写。
- **接口**：`GET /api/health`、`GET/POST /api/files`、
  `POST /api/files/<id>/bits`、`POST/GET /api/files/<id>/write`、
  `GET /api/decide?bits=`、`DELETE /api/files/<id>`、`GET /`。

## 5. 取舍与边界

- 位模型只跟踪属主三位（题目只讨论只读/可写/两者/两者都不设）。`0644` 的
  组与其他位由 `make_public` 保留在磁盘上，但 `perm_to_mode` 不把组/其他
  位参与判定；`perm_from_mode` 对应地只取属主三位。
- `perm_gate_init` 需要读写打开（`O_RDWR`）才能在同一 fd 上反复 `fchmod`。
  若目标文件当前位不允许属主打开（bits=0 或只读的既有文件），先临时
  chmod 成 0600 打开，init 结束前 fchmod 回目标位，最终状态与请求一致。
- 服务端 HTTP 是单进程多线程、无外部框架，只依赖 libc + pthread +
  libsqlite3；权限表的并发访问由 `permdb` 的互斥锁串行化。
