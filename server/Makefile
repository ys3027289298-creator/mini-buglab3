# server/Makefile —— 权限位服务端（依赖 libsqlite3）
CC ?= gcc
CFLAGS ?= -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -g \
          -I../include -I.
LDFLAGS ?= -lpthread -lsqlite3

BUILD := build
SERVER := $(BUILD)/permserver

.PHONY: all clean run

all: $(SERVER)

$(BUILD):
	mkdir -p $(BUILD)

$(SERVER): permserver.c permdb.c permdb.h ../src/permbits.c ../include/permbits.h | $(BUILD)
	$(CC) $(CFLAGS) permserver.c permdb.c ../src/permbits.c $(LDFLAGS) -o $@

# 从仓库根目录运行：make -C server run，数据默认落在 server/data
run: $(SERVER)
	PERM_DATA=./data PERM_WEB_DIR=../web $(SERVER)

clean:
	rm -rf $(BUILD) data
