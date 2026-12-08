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
LDLIBS := -lpthread -lsqlite3

SRCS := $(wildcard src/*.c)
OBJS := $(SRCS:src/%.c=build/$(MODE)/%.o)
TESTS := $(patsubst tests/test_%.c,build/$(MODE)/test_%,$(wildcard tests/test_*.c))
SERVER_BIN := build/$(MODE)/cfgserver

all: $(TESTS) $(SERVER_BIN)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/%.o: src/%.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/test_%: tests/test_%.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) $(LDLIBS) -o $@

# 配置变更 HTTP 服务入口（server/ 下的 main，不参与 src 通配）
$(SERVER_BIN): server/cfgserver.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) $(LDLIBS) -o $@

server: $(SERVER_BIN)

run: all
	@for t in $(TESTS); do echo "== $$t"; ./$$t; echo "exit=$$?"; done

# 带超时与失败即停的全量检查（验收脚本使用）
check: all
	@for t in $(TESTS); do echo "== $$t"; timeout 90 ./$$t || { echo "FAIL $$t"; exit 1; }; done

# 四份验收数据分开测量，输出到 artifacts/measure/
measure: $(SERVER_BIN)
	MODE=$(MODE) bash tools/measure.sh

# 完整验收：构建 + 单测 + 四份数据 + HTTP/前端端到端
accept: all
	bash tools/acceptance.sh

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

.PHONY: all run check measure accept server clean
