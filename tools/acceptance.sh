#!/usr/bin/env bash
# 完整验收：构建 -> 关键单测 -> 全量 40+ 测试（防挂死）-> 四份数据分开测量
# -> HTTP/前端/DB/日志端到端 -> 汇总报告。
# 用法：bash tools/acceptance.sh [plain|asan|tsan]
set -euo pipefail
cd "$(dirname "$0")/.."

MODE=${1:-${MODE:-plain}}
export MODE
mkdir -p artifacts/measure

echo "########## 1/6 构建 (MODE=$MODE) ##########"
make MODE="$MODE" all

echo "########## 2/6 关键测试（退出码即判据） ##########"
for t in test_lockorder test_cfgchange test_cfgapi; do
  echo "----- $t -----"
  timeout 120 "./build/${MODE}/$t"
done

echo "########## 3/6 全量测试 make run（300s 挂死守卫） ##########"
# 注意：本仓库是 buglab，其余 39 个模块是故意保留的运行时缺陷演示
# （除零/野指针/栈破坏等，会以 134/136/139 等信号退出，属预期）。
# 本工作单的硬性回归判据是：整套 make run 不得挂死，且锁模块与新增
# 配置变更测试全部 exit=0。
set +e
timeout 300 make MODE="$MODE" run > artifacts/measure/full_run.log 2>&1
RUN_RC=$?
set -e
echo "make run wrapper rc=$RUN_RC (124=超时挂死)"
if [ "$RUN_RC" -eq 124 ]; then
  echo "FAIL: 全量测试在 300s 内未跑完（疑似锁死回归）"
  tail -30 artifacts/measure/full_run.log
  exit 1
fi

# 抽取某个测试段的退出码（日志形如：== build/plain/test_xxx ... exit=N）
section_exit() {
  local bin="$1"
  awk -v target="== ${bin}" '
    $0 ~ target { insec=1; next }
    insec && /^== / { exit }
    insec && /^exit=/ { print substr($0,6); exit }
  ' artifacts/measure/full_run.log
}

for t in test_lockorder test_cfgchange test_cfgapi test_cfgbench; do
  ec=$(section_exit "build/${MODE}/${t}")
  echo "full-run ${t}: exit=${ec:-MISSING}"
  if [ "${ec:-}" != "0" ]; then
    echo "FAIL: ${t} 在 make run 中未成功退出"
    awk -v t="== build/${MODE}/${t}" '$0~t{f=1} f{print} f&&/^exit=/{exit}' artifacts/measure/full_run.log | tail -20
    exit 1
  fi
done

echo "--- 其余 39 个缺陷演示模块的退出码分布（预期含信号崩溃，不判失败）---"
grep -E "^exit=" artifacts/measure/full_run.log | sort | uniq -c | sort -rn || true

echo "########## 4/6 四份验收数据分开测量 ##########"
bash tools/measure.sh

echo "########## 5/6 HTTP + 前端 + 数据库 + 变更日志 E2E ##########"
MODE="$MODE" bash tools/http_e2e.sh

echo "########## 6/6 汇总 ##########"
python3 tools/report.py

echo
echo "验收完成。证据目录: artifacts/measure/（SUMMARY.md 为总览）"
