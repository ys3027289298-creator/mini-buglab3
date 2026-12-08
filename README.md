# mini-buglab3

系统与存储方向，缺陷只在运行时暴露。

```
make MODE=plain run      # 全部模块
make MODE=asan  run
make MODE=tsan  run

make accept              # shortio 四份验收（见 tools/accept_report.sh）
```
