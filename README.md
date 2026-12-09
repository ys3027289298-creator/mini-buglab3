# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

## structcmp：结构体去重比较

`src/structcmp.c` 原先的 `person_eq` 直接比较两个结构体指针（`a == b`），
同内容的不同记录必然判不等。修复后按字段语义比较，且不再依赖对整个
结构体存储区的逐字节 memcmp：

- `person_eq`：`name` 按字符串内容、`age` 按标量比较；
- `sc_fields_eq`（`include/structcmp.h`）：运行时字段描述符引擎，
  只比较声明字段，填充字节从不读取；整数/指针按标量值、浮点按 C `==`
  （NaN≠NaN、-0==+0）、定长字节字段按内容比较；
- `SC_DEFINE_EQ/SC_CMP/SC_CMP_BYTES`：为固定结构体生成 `static inline`
  直列比较函数，无描述符开销，是 1..39 字段档满足 40ns/次的高速路径。

验收程序 `tests/test_structcmp.c` 由 `tools/gen_structcmp_test.py`
生成（已提交生成结果，构建时无需 Python），覆盖任务书全部八条标准：

```
make MODE=plain build/plain/test_structcmp
./build/plain/test_structcmp            # 退出码 0 且末行 STRUCTCMP ALL CHECKS PASSED
make MODE=asan build/asan/test_structcmp && ./build/asan/test_structcmp
```

关键证据行：`criterion4 ... worst_best_ns=... limit_ns=40`、
`criterion5 random_pairs=1000000 ... block_agree_*=1000000/1000000`、
`criterion6 field_count_tiers=39`、`criterion7 size_tiers=29 (... 32B to 64MiB ...)`、
`criterion8 float fields ...`、`dedup_path ... removed=4623`。
