/*
 * hdr8_server.c —— 场景闭环的服务端一侧。
 *
 * 服务端把业务记录的 version/type 用修复后的 hdr8_pack 拼成帧头字节，
 * 结果写入真正的数据库协议表（SQLite 库文件 protocol.db，表 protocol_frame），
 * 同时导出 protocol_table.csv 与 protocol_table.sql 以便审阅。
 *
 * 超宽记录在服务端即被拒绝：不产生帧字节、不写入协议表，只记拒绝日志。
 * 写入后逐行从库里读回帧字节并用 hdr8_unpack 解出 version/type，
 * 与服务端输入比对，验证“拼装 -> 落库 -> 读回”整条链路一致。
 *
 * 用法：hdr8_server <artifacts_dir>
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <sqlite3.h>

#include "bitfield.h"

typedef struct {
    unsigned long id;
    const char *name;
    unsigned ver;
    unsigned type;
} proto_record_t;

static const proto_record_t RECORDS[] = {
    { 1, "login",       1,  1 },
    { 2, "heartbeat",   2,  3 },
    { 3, "frame-data",  3,  9 },
    { 4, "ack",         4,  2 },
    { 5, "telemetry",   7, 11 },
    { 6, "config",     12,  5 },
    { 7, "reserved",    0,  0 },
    { 8, "max-field",  15, 15 },
    /* 故意的超宽脏数据：服务端必须拒绝，不能落表 */
    { 9, "bad-version", 16,  0 },
    { 10, "bad-type",    0, 256 },
};

static void die(const char *what, sqlite3 *db, int rc) {
    fprintf(stderr, "hdr8_server: %s failed (rc=%d): %s\n",
            what, rc, db ? sqlite3_errmsg(db) : "");
    if (db) {
        sqlite3_close(db);
    }
    exit(2);
}

int main(int argc, char **argv) {
    const char *dir = (argc > 1) ? argv[1] : "artifacts";
    char csv_path[1024], sql_path[1024], db_path[1024];
    snprintf(csv_path, sizeof(csv_path), "%s/protocol_table.csv", dir);
    snprintf(sql_path, sizeof(sql_path), "%s/protocol_table.sql", dir);
    snprintf(db_path, sizeof(db_path), "%s/protocol.db", dir);

    FILE *csv = fopen(csv_path, "w");
    FILE *sql = fopen(sql_path, "w");
    if (!csv || !sql) {
        fprintf(stderr, "hdr8_server: cannot open text outputs in %s\n", dir);
        return 2;
    }

    fprintf(csv, "record_id,record_name,version,type,frame_byte_hex,"
                 "pack_status,accepted\n");
    fprintf(sql,
            "-- 数据库协议表（由 acceptance/hdr8_server.c 生成）\n"
            "CREATE TABLE IF NOT EXISTS protocol_frame (\n"
            "    record_id    INTEGER PRIMARY KEY,\n"
            "    record_name  TEXT NOT NULL,\n"
            "    version      INTEGER NOT NULL CHECK (version BETWEEN 0 AND 15),\n"
            "    type         INTEGER NOT NULL CHECK (type    BETWEEN 0 AND 15),\n"
            "    frame_header BLOB NOT NULL CHECK (length(frame_header) = 1),\n"
            "    frame_byte   INTEGER NOT NULL CHECK (frame_byte BETWEEN 0 AND 255)\n"
            ");\n\n");

    /* 真正的数据库：每次重建，避免历史行干扰比对 */
    remove(db_path);
    sqlite3 *db = NULL;
    int rc = sqlite3_open(db_path, &db);
    if (rc != SQLITE_OK) {
        die("sqlite3_open", db, rc);
    }
    const char *ddl =
        "CREATE TABLE protocol_frame ("
        " record_id INTEGER PRIMARY KEY,"
        " record_name TEXT NOT NULL,"
        " version INTEGER NOT NULL CHECK (version BETWEEN 0 AND 15),"
        " type INTEGER NOT NULL CHECK (type BETWEEN 0 AND 15),"
        " frame_header BLOB NOT NULL CHECK (length(frame_header) = 1),"
        " frame_byte INTEGER NOT NULL CHECK (frame_byte BETWEEN 0 AND 255)"
        ");";
    rc = sqlite3_exec(db, ddl, NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        die("CREATE TABLE protocol_frame", db, rc);
    }

    int accepted = 0, rejected = 0;
    for (size_t i = 0; i < sizeof(RECORDS) / sizeof(RECORDS[0]); ++i) {
        const proto_record_t *r = &RECORDS[i];
        uint8_t byte = 0;
        hdr8_status_t st = hdr8_pack(r->ver, r->type, &byte);
        if (st == HDR8_OK) {
            sqlite3_stmt *ins = NULL;
            rc = sqlite3_prepare_v2(db,
                "INSERT INTO protocol_frame "
                "(record_id,record_name,version,type,frame_header,frame_byte) "
                "VALUES (?,?,?,?,?,?)",
                -1, &ins, NULL);
            if (rc != SQLITE_OK) {
                die("prepare INSERT", db, rc);
            }
            sqlite3_bind_int64(ins, 1, (sqlite3_int64)r->id);
            sqlite3_bind_text(ins, 2, r->name, -1, SQLITE_STATIC);
            sqlite3_bind_int(ins, 3, (int)r->ver);
            sqlite3_bind_int(ins, 4, (int)r->type);
            sqlite3_bind_blob(ins, 5, &byte, 1, SQLITE_STATIC);
            sqlite3_bind_int(ins, 6, (int)byte);
            rc = sqlite3_step(ins);
            sqlite3_finalize(ins);
            if (rc != SQLITE_DONE) {
                die("INSERT protocol_frame", db, rc);
            }

            fprintf(csv, "%lu,%s,%u,%u,0x%02X,%d,1\n",
                    r->id, r->name, r->ver, r->type, (unsigned)byte, (int)st);
            fprintf(sql,
                    "INSERT INTO protocol_frame (record_id,record_name,"
                    "version,type,frame_header,frame_byte) VALUES "
                    "(%lu,'%s',%u,%u,X'%02X',%u);\n",
                    r->id, r->name, r->ver, r->type,
                    (unsigned)byte, (unsigned)byte);
            ++accepted;
            printf("server: id=%lu %-12s ver=%u type=%u -> frame=0x%02X\n",
                   r->id, r->name, r->ver, r->type, (unsigned)byte);
        } else {
            fprintf(csv, "%lu,%s,%u,%u,-,%d,0\n",
                    r->id, r->name, r->ver, r->type, (int)st);
            ++rejected;
            printf("server: REJECT id=%lu %-12s ver=%u type=%u "
                   "status=%d (not written to protocol table)\n",
                   r->id, r->name, r->ver, r->type, (int)st);
        }
    }

    /* 落库后逐行读回：验证 拼装 -> 数据库 -> 读回拆解 一致 */
    int readback_checked = 0, readback_ok = 0;
    sqlite3_stmt *sel = NULL;
    rc = sqlite3_prepare_v2(db,
        "SELECT record_id,version,type,frame_header FROM protocol_frame "
        "ORDER BY record_id", -1, &sel, NULL);
    if (rc != SQLITE_OK) {
        die("prepare SELECT readback", db, rc);
    }
    while ((rc = sqlite3_step(sel)) == SQLITE_ROW) {
        unsigned long id = (unsigned long)sqlite3_column_int64(sel, 0);
        unsigned want_ver = (unsigned)sqlite3_column_int(sel, 1);
        unsigned want_type = (unsigned)sqlite3_column_int(sel, 2);
        const void *blob = sqlite3_column_blob(sel, 3);
        int nblob = sqlite3_column_bytes(sel, 3);
        unsigned got_ver = 0xFFFFu, got_type = 0xFFFFu;
        uint8_t b = 0;
        if (blob && nblob == 1) {
            b = *(const uint8_t *)blob;
            hdr8_status_t us = hdr8_unpack(b, &got_ver, &got_type);
            ++readback_checked;
            if (us == HDR8_OK && got_ver == want_ver && got_type == want_type) {
                ++readback_ok;
            } else {
                fprintf(stderr, "server: readback MISMATCH id=%lu "
                        "stored 0x%02X -> ver=%u type=%u, expected %u/%u\n",
                        id, (unsigned)b, got_ver, got_type, want_ver, want_type);
            }
        } else {
            fprintf(stderr, "server: readback bad blob id=%lu\n", id);
            ++readback_checked;
        }
    }
    if (rc != SQLITE_DONE) {
        die("SELECT readback step", db, rc);
    }
    sqlite3_finalize(sel);

    sqlite3_close(db);
    fclose(csv);
    fclose(sql);

    printf("server: protocol table -> %s (db) / %s (csv) / %s (sql) "
           "(accepted=%d rejected=%d)\n", db_path, csv_path, sql_path,
           accepted, rejected);
    printf("server: readback 拼装->数据库->拆解 verified %d/%d rows\n",
           readback_ok, readback_checked);

    if (readback_ok != readback_checked || readback_checked != accepted) {
        fprintf(stderr, "server: readback verification FAILED\n");
        return 1;
    }
    /* 有脏数据被拒是预期行为，返回 0 */
    return 0;
}
