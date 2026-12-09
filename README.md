# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run
make MODE=asan  run
make MODE=tsan  run
```

帧头网络序编解码（endian）的重做与四份验收（全值域往返、两平台字节比对、
协议表核对、延迟分位数）见 `verify/`，运行 `./verify/run.sh`，数据落到
`artifacts/verify/`。
