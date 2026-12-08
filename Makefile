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
# 动态数组四件套（test_vec_*）需要故障注入/缓存跟踪专用编译选项，
# 由 vec.mk 单独构建，不进这个全量实验目标。
ALL_TEST_SRC := $(wildcard tests/test_*.c)
TEST_SRC := $(filter-out tests/test_vec_%.c,$(ALL_TEST_SRC))
TESTS := $(patsubst tests/test_%.c,build/$(MODE)/test_%,$(TEST_SRC))

all: $(TESTS)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/%.o: src/%.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/test_%: tests/test_%.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -lpthread -o $@

run: all
	@for t in $(TESTS); do echo "== $$t"; ./$$t; echo "exit=$$?"; done

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

.PHONY: all run clean
