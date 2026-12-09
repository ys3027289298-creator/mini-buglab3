-- 请求耗时表：每笔请求一行，前端按接口逐笔显示
--   elapsed_ns 由 timediff 算出（后一个时间点减前一个），恒非负
--   verdict 是请求结束时按预算判定的结论
CREATE TABLE IF NOT EXISTS requests (
    request_id   INTEGER PRIMARY KEY,
    start_sec    INTEGER NOT NULL,   -- 开始时间点（自纪元整秒）
    start_nsec   INTEGER NOT NULL,   -- 开始时间点（秒内纳秒，0..999999999）
    end_sec      INTEGER NOT NULL,
    end_nsec     INTEGER NOT NULL,
    elapsed_ns   INTEGER NOT NULL,   -- end - start，纳秒；必须非负
    budget_ms    INTEGER NOT NULL,
    verdict      TEXT    NOT NULL,   -- within | exceeded | invalid
    created_at   TEXT    NOT NULL DEFAULT (datetime('now'))
);

-- 预算档位：超时路径按档比较，前端据此显示每档还剩多少
CREATE TABLE IF NOT EXISTS budgets (
    budget_ms    INTEGER PRIMARY KEY,
    label        TEXT NOT NULL
);

-- 批量汇总（定时任务写入）：每批一行，按批统计
CREATE TABLE IF NOT EXISTS request_stats (
    batch_id      INTEGER PRIMARY KEY AUTOINCREMENT,
    batch_start   TEXT NOT NULL,
    batch_end     TEXT NOT NULL,
    n_requests    INTEGER NOT NULL,
    n_exceeded    INTEGER NOT NULL,
    n_invalid     INTEGER NOT NULL,
    elapsed_min_ns INTEGER,
    elapsed_max_ns INTEGER,
    elapsed_p50_ns INTEGER,
    elapsed_p99_ns INTEGER,
    created_at    TEXT NOT NULL DEFAULT (datetime('now'))
);

CREATE INDEX IF NOT EXISTS requests_created_at ON requests(created_at);

INSERT OR IGNORE INTO budgets(budget_ms, label) VALUES
    (1, '1 ms'), (10, '10 ms'), (50, '50 ms'), (1000, '1 s');
