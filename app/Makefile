# app/Makefile —— callbackdel 服务端（无外部依赖）
CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -O2 -g -I../include
LDFLAGS ?= -lpthread

BUILD := build
SERVER := $(BUILD)/cbserver

.PHONY: all clean run

all: $(SERVER)

$(BUILD):
	mkdir -p $(BUILD)

$(SERVER): cbserver.c ../src/callbackdel.c ../include/callbackdel.h | $(BUILD)
	$(CC) $(CFLAGS) cbserver.c ../src/callbackdel.c $(LDFLAGS) -o $@

# 从仓库根目录运行：make -C app run，数据默认落在 ./data（即 app/data）
run: $(SERVER)
	CB_DATA=./data CB_WEB_DIR=../web $(SERVER)

clean:
	rm -rf $(BUILD) data
