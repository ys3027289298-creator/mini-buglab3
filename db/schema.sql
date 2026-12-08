-- 动态数组重做：扩容表（每次 realloc 搬家一行）
CREATE TABLE IF NOT EXISTS vec_growth (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id          INTEGER NOT NULL,          -- 同一轮压测/验收的编号
    grow_seq        INTEGER NOT NULL,          -- 第几次扩容（从 1 开始）
    old_cap         INTEGER NOT NULL,          -- 搬家前容量
    new_cap         INTEGER NOT NULL,          -- 搬家后容量
    elements_at_move INTEGER NOT NULL,         -- 搬家发生时已有元素数
    created_at      TEXT NOT NULL DEFAULT (datetime('now'))
);

-- 每轮运行结束后的汇总（长度、容量、扩容次数、P99 等）
CREATE TABLE IF NOT EXISTS vec_run (
    run_id        INTEGER PRIMARY KEY,
    array_len     INTEGER NOT NULL,            -- 数组长度（前端按接口显示）
    array_cap     INTEGER NOT NULL,
    grow_count    INTEGER NOT NULL,            -- 扩容次数
    p99_ns        REAL,
    note          TEXT,
    created_at    TEXT NOT NULL DEFAULT (datetime('now'))
);
