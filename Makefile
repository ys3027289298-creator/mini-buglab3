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

SQLITE_CFLAGS := $(shell pkg-config --cflags sqlite3 2>/dev/null)
SQLITE_LIBS   := $(shell pkg-config --libs sqlite3 2>/dev/null)

SRCS := $(wildcard src/*.c)
OBJS := $(SRCS:src/%.c=build/$(MODE)/%.o)
TESTS := $(patsubst tests/test_%.c,build/$(MODE)/test_%,$(wildcard tests/test_*.c))

all: $(TESTS)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/%.o: src/%.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

# 处理器热路径单独 -O2：80ns 硬线下 -O0 的栈冗余不可接受；
# 对外符号由 noinline 保留，不影响审计与测试链接。
build/$(MODE)/sigring.o: src/sigring.c | build/$(MODE)
	$(CC) $(BASE) $(SAN) -O2 -fno-ipa-cp-clone -c $< -o $@

build/$(MODE)/sigctx.o: src/sigctx.c | build/$(MODE)
	$(CC) $(BASE) $(SAN) -O2 -fno-ipa-cp-clone -c $< -o $@

build/$(MODE)/test_%: tests/test_%.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -lpthread -o $@

# 信号服务：主循环 + HTTP + sqlite，仅 plain/asan 下构建
build/$(MODE)/sigservice: service/sigservice.c build/$(MODE)/sigring.o build/$(MODE)/sigctx.o | build/$(MODE)
	$(CC) $(CFLAGS) $(SQLITE_CFLAGS) $< build/$(MODE)/sigring.o build/$(MODE)/sigctx.o $(LDFLAGS) $(SQLITE_LIBS) -lpthread -o $@

service: build/$(MODE)/sigservice

run: all
	@for t in $(TESTS); do echo "== $$t"; ./$$t; echo "exit=$$?"; done

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

.PHONY: all run clean service
