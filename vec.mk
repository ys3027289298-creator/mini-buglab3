# 动态数组重做的四件套验收构建（不影响原 Makefile 的全量实验构建）
CC ?= gcc
SHELL := /bin/bash
CFLAGS := -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra \
          -Iinclude -Itests -g -O2
BUILD := build/vec
ART   := artifacts/results

# 故障注入 / 缓存跟踪只编进 reallocptr 这一个目标
RPTR_FI   := $(BUILD)/reallocptr_fi.o     # -DVEC_FAULT_INJECTION
RPTR_CT   := $(BUILD)/reallocptr_ct.o     # -DVEC_CACHE_TRACE
RPTR_PLAIN:= $(BUILD)/reallocptr.o

DB ?= artifacts/vec.db

TESTS := $(BUILD)/test_vec_readback \
         $(BUILD)/test_vec_allocfail \
         $(BUILD)/test_vec_cache \
         $(BUILD)/test_vec_perf \
         $(BUILD)/test_vec_stress

.PHONY: all test clean dirs

all: $(TESTS)

dirs:
	mkdir -p $(BUILD) $(ART)

$(RPTR_PLAIN): src/reallocptr.c include/reallocptr.h | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(RPTR_FI): src/reallocptr.c include/reallocptr.h | dirs
	$(CC) $(CFLAGS) -DVEC_FAULT_INJECTION -c $< -o $@

$(RPTR_CT): src/reallocptr.c include/reallocptr.h | dirs
	$(CC) $(CFLAGS) -DVEC_CACHE_TRACE -c $< -o $@

$(BUILD)/test_vec_readback: tests/test_vec_readback.c $(RPTR_PLAIN) | dirs
	$(CC) $(CFLAGS) $^ -o $@

$(BUILD)/test_vec_allocfail: tests/test_vec_allocfail.c $(RPTR_FI) | dirs
	$(CC) $(CFLAGS) -DVEC_FAULT_INJECTION $^ -o $@

$(BUILD)/test_vec_cache: tests/test_vec_cache.c $(RPTR_CT) | dirs
	$(CC) $(CFLAGS) -DVEC_CACHE_TRACE $^ -o $@

$(BUILD)/test_vec_perf: tests/test_vec_perf.c $(RPTR_PLAIN) | dirs
	$(CC) $(CFLAGS) $^ -o $@

$(BUILD)/test_vec_stress: tests/test_vec_stress.c $(RPTR_FI) | dirs
	$(CC) $(CFLAGS) -DVEC_FAULT_INJECTION $^ -o $@

# 跑四件套，四份结果分开落盘；set -o pipefail 保证 tee 不吞测试退出码
test: all | dirs
	@set -o pipefail; \
	 ./$(BUILD)/test_vec_readback  2>&1 | tee $(ART)/01_readback.log; \
	 ./$(BUILD)/test_vec_allocfail 2>&1 | tee $(ART)/02_allocfail.log; \
	 ./$(BUILD)/test_vec_cache     2>&1 | tee $(ART)/03_cache.log; \
	 ./$(BUILD)/test_vec_perf      2>&1 | tee $(ART)/04_perf.log; \
	 ./$(BUILD)/test_vec_stress    2>&1 | tee $(ART)/05_stress.log

# 压测单独入口，可重复多轮
stress: $(BUILD)/test_vec_stress | dirs
	./$(BUILD)/test_vec_stress 2>&1 | tee $(ART)/05_stress.log

# ---- 数据库：扩容次数落库 ----
$(BUILD)/vec_db_ingest: db/vec_db_ingest.c $(RPTR_PLAIN) | dirs
	$(CC) $(CFLAGS) $^ -lsqlite3 -o $@

# 建表 + 跑真实追加并把每次扩容写进扩容表
ingest: $(BUILD)/vec_db_ingest
	sqlite3 $(DB) < db/schema.sql
	./$(BUILD)/vec_db_ingest $(DB) 1 300000
	@echo "扩容表内容："
	@sqlite3 -header -column $(DB) "SELECT * FROM vec_growth ORDER BY grow_seq;"
	@echo "运行汇总："
	@sqlite3 -header -column $(DB) "SELECT * FROM vec_run;"

clean:
	rm -rf $(BUILD)
