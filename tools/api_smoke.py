#!/usr/bin/env python3
"""rowserver 接口冒烟与断言：健康、统计、列表、POST /api/format 新语义、
前端页面可访问。供 scripts/e2e_smoke.sh 调用。用法: api_smoke.py [base_url]"""
import json
import sys
import urllib.request
import urllib.error

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:18080"
failures = []


def call(method, path, body=None):
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(BASE + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            raw = r.read().decode("utf-8")
            return r.status, raw
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def check(name, cond, detail=""):
    print(f"SMOKE {'OK  ' if cond else 'FAIL'} {name} {detail}")
    if not cond:
        failures.append(name)


# 1. 健康检查
st, raw = call("GET", "/healthz")
check("healthz 200", st == 200 and json.loads(raw).get("ok") is True, raw)

# 2. 统计（流水线已写入 1710 行）
st, raw = call("GET", "/api/stats")
stats = json.loads(raw)
check("stats ok", st == 200 and stats.get("ok") is True, raw)
check("stats total>=1710", stats.get("total", 0) >= 1710, f"total={stats.get('total')}")
check("stats truncated=78 (2 cycles x 9 sites corpus)", stats.get("truncated") == 78,
      f"truncated={stats.get('truncated')}")

# 3. 列表
st, raw = call("GET", "/api/rows?limit=5")
rows = json.loads(raw)
check("rows list ok", st == 200 and rows.get("ok") is True and len(rows.get("rows", [])) == 5,
      f"returned={rows.get('returned')} raw={raw[:120]}")
if rows.get("rows"):
    sample = rows["rows"][0]
    check("row carries actual length field", isinstance(sample.get("line_len"), int)
          and sample["line_len"] <= sample["cap"] - 1,
          f"line_len={sample.get('line_len')} cap={sample.get('cap')}")
else:
    check("row carries actual length field", False, "no rows in response")

# 4. POST 原始复现：cap=8，必须返回 n=7、truncated、前缀 42,a_re
st, raw = call("POST", "/api/format", {
    "id": 42, "name": "a_reasonably_long_name_for_testing",
    "score": 3.14159, "cap": 8, "site": "api_manual"})
j = json.loads(raw)
check("POST canonical cap=8 http 200", st == 200 and j.get("ok") is True, raw)
check("POST canonical n=7", j.get("n") == 7, f"n={j.get('n')}")
check("POST canonical truncated=true", j.get("truncated") is True)
check("POST canonical line prefix", j.get("line") == "42,a_re", f"line={j.get('line')!r}")
check("POST returns latency ns", isinstance(j.get("latency_ns"), int) and j["latency_ns"] >= 0)
check("POST assigned row id", isinstance(j.get("row_id"), int) and j["row_id"] > 0)

# 5. POST 超长名 + 小容量：400 字符名 cap=64 -> n=63，输出为参照前缀
long_name = "Z" * 400
st, raw = call("POST", "/api/format",
               {"id": 2026, "name": long_name, "score": 87.654, "cap": 64,
                "site": "metric_tag"})
j = json.loads(raw)
ref_prefix = ("2026," + "Z" * 400 + ",87.654")[:63]
check("POST long cap=64 n=63", j.get("n") == 63, f"n={j.get('n')}")
check("POST long trunc flag", j.get("truncated") is True)
check("POST long exact prefix", j.get("line") == ref_prefix,
      f"line[:40]={j.get('line','')[:40]!r}")

# 6. POST 短记录：完整、与旧格式逐字节一致
st, raw = call("POST", "/api/format",
               {"id": 7, "name": "alice", "score": 12.5, "cap": 256, "site": "api_manual"})
j = json.loads(raw)
check("POST short full n=14", j.get("n") == 14 and j.get("truncated") is False, raw)
check("POST short byte-exact", j.get("line") == "7,alice,12.500", f"line={j.get('line')!r}")

# 7. 非法 cap -> 400
st, raw = call("POST", "/api/format", {"id": 1, "name": "x", "score": 1, "cap": 0})
check("POST cap=0 rejected 400", st == 400 and json.loads(raw).get("ok") is False, raw)

# 8. 新 POST 已落库并可在列表中查到（前端按接口显示每次长度）
st, raw = call("GET", "/api/rows?limit=10")
top = json.loads(raw)["rows"]
check("newest row is the short POST", top[0]["line"] == "7,alice,12.500"
      and top[0]["line_len"] == 14, f"top={top[0].get('line')!r}")
canon_rows = [r for r in top if r.get("cap") == 8 and r.get("line_len") == 7]
check("canonical cap=8 row persisted with n=7", bool(canon_rows),
      f"cap8 rows={[(r['id'], r['line_len']) for r in top if r.get('cap') == 8]}")
st, raw = call("GET", "/api/stats")
stj = json.loads(raw)
check("stats reflect 3 POSTs (total=1713, truncated=80)",
      stj["total"] == 1713 and stj["truncated"] == 80, raw)

# 9. 前端页面
st, html = call("GET", "/")
check("index.html served", st == 200 and "<title>sprintf2" in html and "/api/rows" in html,
      f"http={st} bytes={len(html)}")

print(f"SMOKE_RESULT {'PASS' if not failures else 'FAIL'} failures={failures}")
sys.exit(1 if failures else 0)
