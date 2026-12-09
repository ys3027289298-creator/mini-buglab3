CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -MMD
MODE ?= plain
ifeq ($(MODE),asan)
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
else ifeq ($(MODE),tsan)
SAN := -fsanitize=thread
else
SAN :=
endif
CFLAGS := $(BASE) $(SAN)
LDFLAGS := $(SAN)

SRCS := $(wildcard src/*.c)
OBJS := $(SRCS:src/%.c=build/$(MODE)/%.o)
TESTS := $(patsubst tests/test_%.c,build/$(MODE)/test_%,$(wildcard tests/test_*.c))

all: $(TESTS)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/%.o: src/%.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/test_%: tests/test_%.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -lpthread -o $@

run: all
	@for t in $(TESTS); do echo "== $$t"; ./$$t; echo "exit=$$?"; done

# ---- ptrmove：指针步数 × 元素宽度 偏移子系统 ----
PTRMOVE_LIB := build/libptrmove.so
BENCH_PTRMOVE := build/$(MODE)/bench_ptrmove

# -O2 纳秒闸门（验收 5：单次移动 <= 5ns）
bench-ptrmove: $(BENCH_PTRMOVE)
	./$(BENCH_PTRMOVE)

$(BENCH_PTRMOVE): tests/bench_ptrmove.c src/ptrmove.c include/ptrmove.h | build/$(MODE)
	$(CC) -O2 -DNDEBUG -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude \
		$< src/ptrmove.c -o $@

# 服务端 ctypes 加载的共享库（读路径偏移计算的唯一 C 实现）
libptrmove: $(PTRMOVE_LIB)

$(PTRMOVE_LIB): src/ptrmove.c include/ptrmove.h
	mkdir -p build
	$(CC) -O2 -fPIC -shared -DNDEBUG -D_POSIX_C_SOURCE=200809L -std=c11 \
		-Wall -Wextra -Iinclude src/ptrmove.c -o $@

# 服务端 + SQLite 偏移表 + 前端 + 端到端验收
e2e-ptrmove: libptrmove
	python3 server/e2e_check.py

# 把一批真实读取写进持久化的偏移表 server/data/ptrmove.db（前端按接口显示）
ingest-ptrmove: libptrmove
	mkdir -p server/data
	python3 server/ingest_demo.py --db server/data/ptrmove.db
	@python3 -c "import sqlite3; c=sqlite3.connect('server/data/ptrmove.db'); \
		print('offset_records rows =', c.execute('SELECT COUNT(*) FROM offset_records').fetchone()[0]); \
		print('datasets rows       =', c.execute('SELECT COUNT(*) FROM datasets').fetchone()[0])"

# 一键八条验收（ASan 全量断言 + O2 纳秒闸门 + 服务端 E2E）
verify-ptrmove:
	bash scripts/verify_ptrmove.sh

server-ptrmove: libptrmove
	python3 server/server.py --host 127.0.0.1 --port $${PORT:-18091} \
		--db server/data/ptrmove.db --lib $(PTRMOVE_LIB) --web server/web

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

.PHONY: all run clean bench-ptrmove libptrmove e2e-ptrmove ingest-ptrmove verify-ptrmove server-ptrmove
