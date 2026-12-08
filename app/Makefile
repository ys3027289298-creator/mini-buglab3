# 应用层：九个调用点流水线 + SQLite 日志 + HTTP/前端接口。
# 核心格式化实现复用 ../src/sprintf2.c（与验收套件同一份代码）。
CC ?= gcc
CFLAGS ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -O2 -I../include -I.
LDLIBS ?= -lsqlite3 -lpthread -lm

BUILD := build
BIN_PIPE := $(BUILD)/rowpipe
BIN_SRV  := $(BUILD)/rowserver

.PHONY: all clean run-pipe run-server

all: $(BIN_PIPE) $(BIN_SRV)

$(BUILD):
	mkdir -p $(BUILD)

$(BIN_PIPE): rowpipe.c rowlog.c rowlog.h ../src/sprintf2.c ../include/sprintf2.h | $(BUILD)
	$(CC) $(CFLAGS) rowpipe.c rowlog.c ../src/sprintf2.c $(LDLIBS) -o $@

$(BIN_SRV): rowserver.c rowlog.c rowlog.h ../src/sprintf2.c ../include/sprintf2.h | $(BUILD)
	$(CC) $(CFLAGS) rowserver.c rowlog.c ../src/sprintf2.c $(LDLIBS) -o $@

clean:
	rm -rf $(BUILD)
