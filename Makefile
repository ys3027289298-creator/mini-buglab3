CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -MMD
# OPT 控制优化档位：make OPT=O0 / make OPT=O2。两档产物互不覆盖，
# stackret 的验收要求“不开优化与开优化结果一致”，两档必须都能单独构建。
OPT ?= O2
MODE ?= plain
ifeq ($(MODE),asan)
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
else ifeq ($(MODE),tsan)
SAN := -fsanitize=thread
else
SAN :=
endif
CFLAGS := $(BASE) -$(OPT) $(SAN)
LDFLAGS := $(SAN)

SRCS := $(wildcard src/*.c)
OBJS := $(SRCS:src/%.c=build/$(MODE)/$(OPT)/%.o)
TESTS := $(patsubst tests/test_%.c,build/$(MODE)/$(OPT)/test_%,$(wildcard tests/test_*.c))

all: $(TESTS)

build/$(MODE)/$(OPT):
	mkdir -p build/$(MODE)/$(OPT)

build/$(MODE)/$(OPT)/%.o: src/%.c | build/$(MODE)/$(OPT)
	$(CC) $(CFLAGS) -c $< -o $@

# 计时原语固定 -O2：整体 -O0 构建时测量代码本身也不带 O0 噪声
build/$(MODE)/$(OPT)/ticks.o: tests/ticks.c tests/ticks.h | build/$(MODE)/$(OPT)
	$(CC) $(BASE) -O2 $(SAN) -c tests/ticks.c -o $@

# 配对检查要拦截 malloc/free，需要 libdl
build/$(MODE)/$(OPT)/test_stackret_pairing: tests/test_stackret_pairing.c $(OBJS) | build/$(MODE)/$(OPT)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -ldl -lpthread -o $@

# 分位数测试额外链接固定 -O2 的计时原语
build/$(MODE)/$(OPT)/test_stackret_latency: tests/test_stackret_latency.c $(OBJS) build/$(MODE)/$(OPT)/ticks.o | build/$(MODE)/$(OPT)
	$(CC) $(CFLAGS) $< $(OBJS) build/$(MODE)/$(OPT)/ticks.o $(LDFLAGS) -lpthread -o $@

build/$(MODE)/$(OPT)/test_%: tests/test_%.c $(OBJS) | build/$(MODE)/$(OPT)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -lpthread -o $@

run: all
	@for t in $(TESTS); do echo "== $$t"; ./$$t; echo "exit=$$?"; done

clean:
	rm -rf build

-include $(wildcard build/*/*/*.d)

.PHONY: all run clean
