CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -Ibench -g -MMD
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

bench: build/$(MODE)/bench_export

build/$(MODE)/legacy_shortio.o: bench/legacy_shortio.c | build/$(MODE)
	$(CC) $(BASE) $(SAN) -c $< -o $@

build/$(MODE)/bench_export: bench/bench_export.c $(OBJS) build/$(MODE)/legacy_shortio.o | build/$(MODE)
	$(CC) $(CFLAGS) $^ $(LDFLAGS) -o $@

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/%.o: src/%.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/test_%: tests/test_%.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -lpthread -o $@

run: all
	@for t in $(TESTS); do echo "== $$t"; ./$$t; echo "exit=$$?"; done

accept: all bench
	./tools/accept_report.sh $(MODE)

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

.PHONY: all run clean
