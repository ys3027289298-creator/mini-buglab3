# 时间相减重做的独立验收构建（不影响主 Makefile 的全量实验构建）
#
# 数据分开落盘到 artifacts/timediff/：
#   01_correctness.txt    方向/同秒/跨秒/相等/跨度矩阵/超时路径（计时预算反向剔除）
#   02_random.txt         100 万随机对的方向与逐值比对
#   03_latency.txt        单次相减的耗时分位数（-O2，预算 10 ns）
#   04_service.txt        服务端超时路径：同秒/跨秒/真实时钟，逐条断言
#   05_cross_platform.txt x86_64-LE vs s390x-BE vs i386 逐字节比对
#   00_repro.txt          旧写法与 timediff 在同一批时间点上的并排复现
# artifacts/timeout.db    请求耗时表 + 按批汇总，前端接口读它
# artifacts/timediff/service.db  验收 4 的库（每次从 schema 新建）

CC      ?= gcc
SHELL   := /bin/bash
BASE    := -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude
OPT     := -O2
BUILD   := build/timediff
ART     := artifacts/timediff
DB      ?= artifacts/timeout.db
# 验收 4 与复现写独立库，不动 artifacts/timeout.db
SERVICE_DB ?= artifacts/timediff/service.db
REPRO_DB   ?= verify/repro_old.db

QEMU_S390X ?= /tmp/tools/qroot/usr/bin/qemu-s390x-static
QEMU_I386  ?= /tmp/tools/qroot/usr/bin/qemu-i386-static
LLD_PATH   ?= /tmp/tools/lroot/usr/lib/llvm-18/bin/ld.lld
CLANG_RES  := $(shell clang --print-resource-dir 2>/dev/null)
BE_CFLAGS  := --target=s390x-linux-gnu -DTD_FREESTANDING -fno-builtin -ffreestanding \
              -nostdlib -nostdinc --sysroot=/nonexistent -isystem $(CLANG_RES)/include \
              -static --ld-path=$(LLD_PATH) $(OPT) -std=c11 -Wall -Wextra -Iinclude
I386_CFLAGS:= --target=i386-linux-gnu -DTD_FREESTANDING -fno-builtin -ffreestanding \
              -nostdlib -nostdinc --sysroot=/nonexistent -isystem $(CLANG_RES)/include \
              -static --ld-path=$(LLD_PATH) -fno-pic $(OPT) -std=c11 -Wall -Wextra -Iinclude

TD_SRC  := src/timediff.c
TO_SRC  := src/timeout.c

.PHONY: all dirs accept correctness random latency service cross ingest clean clean-art

all: accept

dirs:
	@mkdir -p $(BUILD) $(ART) $(dir $(DB))

# ---------- 复现：旧写法 vs timediff（用 git 里旧实现生成的样本库） ----------
repro: dirs
	@python3 -I verify/compare_old_method.py --db $(REPRO_DB) > $(ART)/00_repro.txt
	@cat $(ART)/00_repro.txt
	@grep -q 'REPRODUCED' $(ART)/00_repro.txt

# ---------- 验收 1：正确性（方向/同秒/跨秒/相等/跨度矩阵/超时路径） ----------
correctness: dirs
	$(CC) $(BASE) $(OPT) tests/test_timediff.c $(TO_SRC) $(TD_SRC) -o $(BUILD)/test_timediff
	@./$(BUILD)/test_timediff > $(ART)/01_correctness.txt 2>&1; rc=$$?; \
	  cat $(ART)/01_correctness.txt; \
	  if [ $$rc -ne 0 ]; then echo "01_correctness: FAIL"; exit 1; fi

# ---------- 验收 2：随机对 ----------
random: dirs
	$(CC) $(BASE) $(OPT) tests/test_timediff.c $(TO_SRC) $(TD_SRC) -o $(BUILD)/test_timediff
	@./$(BUILD)/test_timediff | grep -E 'random|direction' > $(ART)/02_random.txt; \
	  cat $(ART)/02_random.txt; \
	  if ! grep -q 'FAIL' $(ART)/02_random.txt; then :; else exit 1; fi

# ---------- 验收 3：单次耗时 ----------
latency: dirs
	$(CC) $(BASE) $(OPT) -DTIMEDIFF_OPT_BENCH tests/test_timediff.c $(TO_SRC) $(TD_SRC) \
	    -o $(BUILD)/test_timediff_bench
	@./$(BUILD)/test_timediff_bench | grep latency | tee $(ART)/03_latency.txt; \
	  if grep -q 'FAIL' $(ART)/03_latency.txt; then exit 1; fi

# ---------- 验收 4：服务端超时路径 ----------
service: dirs
	@rm -f $(SERVICE_DB)
	@sqlite3 $(SERVICE_DB) < db/schema.sql
	$(CC) $(BASE) $(OPT) server/request_log.c $(TO_SRC) $(TD_SRC) -lsqlite3 \
	    -o $(BUILD)/request_log
	@echo "== 同一秒内（旧算法截成 0 的场景）" > $(ART)/04_service.txt
	@echo "  库: $(SERVICE_DB)（每次从 schema 新建）" >> $(ART)/04_service.txt
	@./$(BUILD)/request_log $(SERVICE_DB) same 2000 >/dev/null 2>&1 || { echo "same: FAIL"; exit 1; }
	@echo "  same 2000 笔: PASS" >> $(ART)/04_service.txt
	@echo "== 跨一秒" >> $(ART)/04_service.txt
	@./$(BUILD)/request_log $(SERVICE_DB) cross 2000 >/dev/null 2>&1 || { echo "cross: FAIL"; exit 1; }
	@echo "  cross 2000 笔: PASS" >> $(ART)/04_service.txt
	@echo "== 真实时钟（CLOCK_MONOTONIC）" >> $(ART)/04_service.txt
	@./$(BUILD)/request_log $(SERVICE_DB) hires 2000 >/dev/null 2>&1 || { echo "hires: FAIL"; exit 1; }
	@echo "  hires 2000 笔: PASS" >> $(ART)/04_service.txt
	@sqlite3 $(SERVICE_DB) \
	  "SELECT '  elapsed_ns=0 的行数: ' || COUNT(*) FROM requests WHERE elapsed_ns=0;" \
	  >> $(ART)/04_service.txt
	@sqlite3 $(SERVICE_DB) \
	  "SELECT '  elapsed_ns<0 的行数: ' || COUNT(*) FROM requests WHERE elapsed_ns<0;" \
	  >> $(ART)/04_service.txt
	@sqlite3 $(SERVICE_DB) \
	  "SELECT '  落库值与开始/结束时间点不一致的行数: ' || COUNT(*) FROM requests \
	   WHERE elapsed_ns != (end_sec-start_sec)*1000000000 + (end_nsec-start_nsec);" \
	  >> $(ART)/04_service.txt
	@cat $(ART)/04_service.txt
	@n=$$(sqlite3 $(SERVICE_DB) "SELECT COUNT(*) FROM requests WHERE elapsed_ns<0 \
	   OR elapsed_ns=0 OR elapsed_ns != (end_sec-start_sec)*1000000000 + (end_nsec-start_nsec) \
	   OR (verdict='exceeded') != (elapsed_ns > budget_ms*1000000);"); \
	  if [ "$$n" != "0" ]; then echo "service: $$n 行不满足断言 FAIL"; exit 1; fi

# ---------- 验收 5：跨平台逐字节一致 ----------
cross: dirs
	$(CC) $(BASE) $(OPT) verify/emit.c $(TD_SRC) -o $(BUILD)/emit_x86
	@./$(BUILD)/emit_x86 200000 > $(BUILD)/x86_64_le_o2.csv 2>/dev/null
	@if [ -x "$(QEMU_S390X)" ] && [ -x "$(LLD_PATH)" ] && [ -n "$(CLANG_RES)" ]; then \
	  clang $(BE_CFLAGS) verify/emit.c verify/free_syscalls.c verify/free_builtins.c \
	      $(TD_SRC) -o $(BUILD)/emit_s390x 2>/dev/null && \
	  $(QEMU_S390X) $(BUILD)/emit_s390x > $(BUILD)/s390x_be.csv; \
	else echo "缺少 qemu-s390x/lld，跳过" > $(BUILD)/s390x_be.csv; fi
	@if [ -x "$(QEMU_I386)" ] && [ -x "$(LLD_PATH)" ] && [ -n "$(CLANG_RES)" ]; then \
	  clang $(I386_CFLAGS) verify/emit.c verify/free_syscalls.c verify/free_builtins.c \
	      $(TD_SRC) -o $(BUILD)/emit_i386 2>/dev/null && \
	  $(QEMU_I386) $(BUILD)/emit_i386 > $(BUILD)/i386_le.csv; \
	else echo "缺少 qemu-i386/lld，跳过" > $(BUILD)/i386_le.csv; fi
	@$(CC) $(BASE) -O0 verify/emit.c $(TD_SRC) -o $(BUILD)/emit_x86_o0
	@./$(BUILD)/emit_x86_o0 200000 > $(BUILD)/x86_64_le_o0.csv 2>/dev/null
	@$(CC) $(BASE) -O3 verify/emit.c $(TD_SRC) -o $(BUILD)/emit_x86_o3
	@./$(BUILD)/emit_x86_o3 200000 > $(BUILD)/x86_64_le_o3.csv 2>/dev/null
	@{ echo "验收5 同一对时间点在不同平台上相减"; \
	  echo "取样: 200000 对, 四分之一同秒, 每行 a_sec,a_nsec,b_sec,b_nsec,diff_ns,dur_sec,dur_nsec"; \
	  echo "平台A: x86_64 little-endian, gcc -O0/-O2/-O3"; \
	  echo "平台B: s390x big-endian, clang 64-bit, freestanding, qemu-s390x"; \
	  echo "平台C: i386 32-bit little-endian, clang freestanding, qemu-i386"; \
	  echo; \
	  sha256sum $(BUILD)/x86_64_le_o0.csv $(BUILD)/x86_64_le_o2.csv \
	            $(BUILD)/x86_64_le_o3.csv $(BUILD)/s390x_be.csv $(BUILD)/i386_le.csv \
	    | sed "s|$(BUILD)/||"; \
	  echo; \
	  ref=$(BUILD)/x86_64_le_o2.csv; ok=1; \
	  for f in $(BUILD)/x86_64_le_o0.csv $(BUILD)/x86_64_le_o3.csv \
	           $(BUILD)/s390x_be.csv $(BUILD)/i386_le.csv; do \
	    if [ ! -s $$f ]; then echo "  $$f: 缺失/为空 (跳过)"; ok=0; continue; fi; \
	    if cmp -s $$ref $$f; then echo "  $$f: 逐字节相同"; else echo "  $$f: 存在差异"; ok=0; fi; \
	  done; \
	  echo; [ $$ok -eq 1 ] && echo "结论: PASS" || echo "结论: FAIL"; } \
	  > $(ART)/05_cross_platform.txt
	@cat $(ART)/05_cross_platform.txt
	@grep -q '结论: PASS' $(ART)/05_cross_platform.txt

# ---------- 五份一起跑 ----------
accept: dirs repro correctness random latency service cross
	@echo
	@echo "验收结果已写入 $(ART)/ ; 数据库 $(DB)"

# ---------- 生成数据 + 按批汇总 ----------
ingest: dirs
	@if [ -f "$(DB)" ] && [ "$${WIPE:-0}" != "1" ]; then \
	   echo "ingest: $(DB) 已存在，未清空。要重建演示数据请用 WIPE=1。" >&2; exit 1; \
	 fi
	@sqlite3 $(DB) < db/schema.sql
	# 演示数据每次从空表重建，批次划分才可复现（显式 WIPE=1）
	@sqlite3 $(DB) "DELETE FROM requests; DELETE FROM request_stats;"
	@$(CC) $(BASE) $(OPT) server/request_log.c $(TO_SRC) $(TD_SRC) -lsqlite3 \
	    -o $(BUILD)/request_log
	@./$(BUILD)/request_log $(DB) all 2000 > /dev/null
	@python3 -I server/aggregate.py --db $(DB)
	@sqlite3 -header -column $(DB) \
	  "SELECT COUNT(*) AS n, SUM(verdict='exceeded') AS exceeded, \
	   SUM(verdict='invalid') AS invalid, MIN(elapsed_ns) AS min_ns, \
	   MAX(elapsed_ns) AS max_ns FROM requests;"
	@sqlite3 -header -column $(DB) \
	  "SELECT batch_start,batch_end,n_requests,n_exceeded,elapsed_p50_ns, \
	   elapsed_p99_ns FROM request_stats ORDER BY batch_id;"

clean:
	rm -rf $(BUILD)

clean-art:
	rm -rf $(ART) $(DB)
