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

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

# ---- alloc0 工单八条：共享库 / 纳秒基准 / 黑盒探针 / 一键验收 ----
OPT_FLAGS := -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -O2

build/liballoc0.so: src/alloc0.c include/alloc0.h | build/$(MODE)
	$(CC) $(OPT_FLAGS) -fPIC -shared $< -o $@ -lpthread

build/bench_alloc0: tests/bench_alloc0.c src/alloc0.c include/alloc0.h | build/$(MODE)
	$(CC) $(OPT_FLAGS) $< src/alloc0.c -o $@ -lpthread

build/probe_alloc0: tests/probe_alloc0.c src/alloc0.c include/alloc0.h | build/$(MODE)
	$(CC) $(OPT_FLAGS) $< src/alloc0.c -o $@ -lpthread

liballoc0: build/liballoc0.so
bench-alloc0: build/bench_alloc0
	./build/bench_alloc0
probe-alloc0: build/probe_alloc0

verify:
	bash verify/run.sh

.PHONY: all run clean liballoc0 bench-alloc0 probe-alloc0 verify
