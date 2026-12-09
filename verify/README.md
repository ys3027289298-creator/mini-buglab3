# 帧头四字节网络序编解码验收

## 缺陷与修法

旧 `put_be32` 用 `memcpy` 直接拷整数内存布局：小端机器写出小端，而 `get_be32`
按大端手工拼，读写规则相反。修法是读写统一为同一套手工移位规则，不引用整数
的内存布局，因此与机器字节序无关。编译器会把这套移位识别成字节交换指令：

- x86_64：`bswap %esi; mov %esi,(%rdi)`
- s390x（大端）：单条原生 `st %r3,0(%r2)`

即一处可移植逻辑，两个架构上都是单条存储级别的指令。

## 四份验收（数据分开记录到 artifacts/verify/）

| 文件 | 内容 | 通过标准 |
| --- | --- | --- |
| `01_roundtrip.txt` | 全值域 2^32 个值，编码对独立整除/取模参考实现逐字节比对 + 往返 + 反向还原 | 三类错误均为 0 |
| `02_cross_platform.txt` + `02_bytes_*.bin` | 同一程序在 x86_64(小端) 与 s390x(大端, qemu) 各编码 20131086 个值，原始字节流 sha256 与 cmp | 两流逐字节相同 |
| `03_protocol.txt` | 14 行协议表 + 32 个单 bit 定位 + 字节序方向，核对 `[b0 b1 b2 b3]` 为 MSB→LSB | 全部 0 错误 |
| `04_latency.txt` | 1000 万次真实 `put_be32` 的 P50/P90/P95/P99/P99.9，RDTSCP 逐次 + 壁钟批量两路互证 | P99 ≤ 15 ns 且错误 0 |

`05_rootcause_demo.txt` 是旧实现的根因演示，不参与验收判定。

## 运行

```bash
./verify/run.sh
```

大端一侧需要免 root 准备的 qemu 与 lld（脚本默认路径在 /tmp/tools，可用环境
变量 `QEMU_S390X` / `LLD_PATH` 覆盖）：

```bash
apt download qemu-user-static lld-18
dpkg-deb -x qemu-user-static_*.deb qroot
dpkg-deb -x lld-18_*.deb lroot
export QEMU_S390X=$PWD/qroot/usr/bin/qemu-s390x-static
export LLD_PATH=$PWD/lroot/usr/lib/llvm-18/bin/ld.lld
```

缺少大端工具链时验收 2 会标记跳过，其余三项照常执行。
