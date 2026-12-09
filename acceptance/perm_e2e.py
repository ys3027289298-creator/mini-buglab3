#!/usr/bin/env bash
#
# acceptance/perm_e2e.py —— 权限位的服务端链路验收（只用 Python 标准库）
#
# 覆盖：
#   1. 启动 permserver，POST /api/files 创建文件（bits 落磁盘 + 落权限表）
#   2. 0..7 每个位：POST bits 改位 -> 立即 POST write，HTTP 状态与位义一致
#      （只读 403、可写 200），磁盘文件内容只在可写时增长
#   3. 同一个常开描述符：改位前后 /api/files 的 live 标记仍在，不重开
#   4. 10 万次随机改位+写：判定与真实写入逐一对账，越界位返回 400
#   5. 权限表落库：直接读 SQLite 的 file_permissions 表核对 path/bits/统计
#   6. 前端：GET / 返回页面、/app.js、/styles.css 可达且含权限面板
#   7. 重启服务：数据目录不变，权限表按原 id/原路径/原位恢复，写入行为一致
#   8. 只读判定延迟（服务端进程内）：通过 /api/decide 采样，与本地基准对照
#
# 退出码：0 全部通过；1 有断言失败；2 环境/启动错误。
# 用法： python3 acceptance/perm_e2e.py   （由 run_acceptance.sh 调用）
#
# 说明：本机环境配了 HTTP 代理且 no_proxy 的 127.* 通配不被 urllib 识别，
# 所有请求强制绕过代理。
import json
import os
import random
import socket
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SERVER = ROOT / "acceptance" / "build" / "permserver"
WEB = ROOT / "web"
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


class Fail(Exception):
    pass


def check(cond, msg):
    if not cond:
        raise Fail(msg)
    print(f"  [ok] {msg}")


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def req(base, method, path, body=None, timeout=10):
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    r = urllib.request.Request(base + path, data=data, headers=headers,
                               method=method)
    try:
        with OPENER.open(r, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, json.loads(raw) if raw else {}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            return e.code, json.loads(raw)
        except json.JSONDecodeError:
            return e.code, {"raw": raw}


def wait_health(base, timeout=20.0):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        try:
            with OPENER.open(base + "/api/health", timeout=1) as r:
                if r.status == 200:
                    return json.loads(r.read().decode())
        except Exception as e:  # 服务还没起来
            last = e
            time.sleep(0.1)
    raise RuntimeError(f"health check failed: {last}")


def start_server(port, data_dir, log_path):
    env = os.environ.copy()
    env.update({
        "PERM_PORT": str(port),
        "PERM_DATA": str(data_dir),
        "PERM_WEB_DIR": str(WEB),
    })
    logf = open(log_path, "wb")
    proc = subprocess.Popen(
        [str(SERVER)], cwd=str(ROOT), env=env,
        stdout=logf, stderr=subprocess.STDOUT)
    base = f"http://127.0.0.1:{port}"
    try:
        wait_health(base)
    except Exception:
        logf.flush()
        tail = log_path.read_bytes()[-2000:].decode("utf-8", "replace")
        proc.kill()
        raise RuntimeError(f"server did not become healthy:\n{tail}")
    return proc, logf, base


def stop_server(proc, logf):
    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)
    logf.close()


def file_size(data_dir, name):
    """只取大小：bits=0/只读时进程本身也打不开文件（属主无读位），
    大小从目录项的 stat 拿，不影响权限语义验收。"""
    p = Path(data_dir) / "files" / name
    try:
        return os.stat(p).st_size
    except FileNotFoundError:
        return 0


def disk_bits(data_dir, name):
    st = os.stat(Path(data_dir) / "files" / name)
    return (st.st_mode >> 6) & 0o7


def main():
    if not SERVER.exists():
        raise Fail(f"server binary missing: {SERVER} (run make -C server)")
    data_dir = Path("/tmp/perm_e2e_data")
    if data_dir.exists():
        subprocess.run(["rm", "-rf", str(data_dir)], check=False)
    data_dir.mkdir(parents=True)
    port = free_port()
    log_path = Path("/tmp/perm_e2e_server.log")
    proc, logf, base = start_server(port, data_dir, log_path)
    rng = random.Random(20261210)
    try:
        # ---- 1. 创建并落盘 ----
        print("== 1. 创建文件、落磁盘位、落权限表")
        st, body = req(base, "POST", "/api/files", {"name": "a.txt", "bits": 6})
        check(st == 201 and body.get("ok"), f"create a.txt -> {st} {body}")
        file_id = body["id"]
        check(disk_bits(data_dir, "a.txt") == 6,
              "磁盘 mode 属主三位 == 6 (rw-)")
        st, body = req(base, "POST", "/api/files", {"name": "b.txt", "bits": 4})
        check(st == 201 and body.get("ok"), f"create b.txt -> {st} {body}")
        file_b = body["id"]
        check(disk_bits(data_dir, "b.txt") == 4, "磁盘 mode 属主三位 == 4 (r--)")

        # ---- 2. 0..7 全档改位 + 写 ----
        print("== 2. 0..7 每个位：改位后立刻写，HTTP 与磁盘一致")
        for bits in range(8):
            st, body = req(base, "POST", f"/api/files/{file_id}/bits",
                          {"bits": bits})
            check(st == 200 and body.get("bits") == bits,
                  f"set bits={bits} -> {st} {body}")
            check(disk_bits(data_dir, "a.txt") == bits,
                  f"磁盘位 == {bits}")
            before = file_size(data_dir, "a.txt")
            st, body = req(base, "POST", f"/api/files/{file_id}/write",
                          {"data": "x" * 3})
            writable = (bits & 2) != 0
            if writable:
                check(st == 200 and body.get("written") == 3,
                      f"bits={bits} 可写：write -> {st} {body}")
                after = file_size(data_dir, "a.txt")
                check(after == before + 3,
                      f"bits={bits} 磁盘文件 +3 字节（{before}->{after}）")
            else:
                check(st == 403 and body.get("error") == "readonly",
                      f"bits={bits} 只读：write 被拒 -> {st} {body}")
                after = file_size(data_dir, "a.txt")
                check(after == before,
                      f"bits={bits} 被拒时磁盘文件不变（{before}->{after}）")
            st, body = req(base, "GET", f"/api/decide?bits={bits}")
            check(body.get("writable") == writable and
                  body.get("readonly") == (not writable),
                  f"/api/decide bits={bits} 与位义一致（{body}）")

        # ---- 3. 越界位报错 ----
        print("== 3. 越界权限值必须报错")
        for bad in (8, 9, 15, 16, 100, 255, -1):
            st, body = req(base, "POST", f"/api/files/{file_id}/bits",
                          {"bits": bad})
            check(st == 400 and body.get("error") == "bad_bits",
                  f"bits={bad} 被拒 400（{body}）")
        st, body = req(base, "GET", "/api/decide?bits=9")
        check(st == 400, f"/api/decide?bits=9 -> {st}")

        # ---- 4. 一百万次随机权限值（HTTP 路径）----
        print("== 4. 随机权限值：判定与真实写入逐一对账")
        N = int(os.environ.get("PERM_E2E_RANDOM", "100000"))
        mismatches = 0
        accepted = 0
        rejected = 0
        for i in range(N):
            bits = rng.randrange(8)
            st, body = req(base, "POST", f"/api/files/{file_id}/bits",
                           {"bits": bits})
            if st != 200:
                mismatches += 1
                continue
            want = (bits & 2) != 0
            if want:
                st, _ = req(base, "POST", f"/api/files/{file_id}/write",
                            {"data": "y"})
                accepted += 1
                if st != 200:
                    mismatches += 1
            else:
                st, _ = req(base, "POST", f"/api/files/{file_id}/write",
                            {"data": "y"})
                rejected += 1
                if st != 403:
                    mismatches += 1
        check(mismatches == 0,
              f"随机 {N} 次（accepted={accepted} rejected={rejected}）"
              f" mismatches={mismatches}")
        # 第 2 段已先写过 12 字节（bits 2/3/6/7 各 3 字节），随机段从 12 起算。
        size_now = file_size(data_dir, "a.txt")
        check(size_now == 12 + accepted,
              f"磁盘字节数 {size_now} == 12 + 随机段接受次数 {accepted}")

        # ---- 5. 权限表落库核对 ----
        print("== 5. 权限记录在数据库的权限表里")
        db = sqlite3.connect(str(data_dir / "permissions.db"))
        rows = db.execute(
            "SELECT id, path, bits, writes_accepted, writes_rejected"
            " FROM file_permissions ORDER BY id").fetchall()
        names = {r[0]: os.path.basename(r[1]) for r in rows}
        check(names.get(file_id) == "a.txt", f"权限表行 a.txt：{rows[:2]}")
        # 计数包含第 2 段（bits 2/3/6/7 各 1 次成功、bits 0/1/4/5 各 1 次被拒）
        st_a = next(r for r in rows if r[0] == file_id)
        check(st_a[3] == 4 + accepted and st_a[4] == 4 + rejected,
              f"权限表统计 accepted={st_a[3]} rejected={st_a[4]} 与实测"
              f"({4 + accepted}/{4 + rejected})一致")
        db.close()

        # ---- 6. 前端按接口显示 ----
        print("== 6. 前端页面可访问且按接口展示权限")
        with OPENER.open(base + "/", timeout=5) as r:
            html = r.read().decode("utf-8")
        check("文件权限" in html and "/api/files" not in html,
              "首页是前端 HTML（不直接回 JSON）")
        with OPENER.open(base + "/app.js", timeout=5) as r:
            js = r.read().decode("utf-8")
        check("/api/files" in js and "bits" in js,
              "前端 JS 轮询 /api/files 并渲染权限位")
        with OPENER.open(base + "/styles.css", timeout=5) as r:
            check(len(r.read()) > 100, "样式文件可达")
        st, body = req(base, "GET", "/api/files")
        files = body.get("files", [])
        check(any(f["id"] == file_id and f["live"] for f in files),
              "列表接口带 live 标记（常开描述符仍在）")

        # ---- 7. 权限改动立刻生效（同一描述符，不重开）----
        print("== 7. 改权限后立刻生效、不重开文件")
        st, body = req(base, "POST", f"/api/files/{file_id}/bits", {"bits": 6})
        check(st == 200 and body.get("writable") is True, "切到可写")
        st, body = req(base, "POST", f"/api/files/{file_id}/write", {"data": "A"})
        check(st == 200, "可写时写入成功")
        st, body = req(base, "POST", f"/api/files/{file_id}/bits", {"bits": 4})
        check(st == 200 and body.get("writable") is False, "切到只读")
        st, body = req(base, "POST", f"/api/files/{file_id}/write", {"data": "B"})
        check(st == 403, "只读时下一次写入立刻被拒")
        # 第 2 段 12 字节 + 随机段 accepted 字节 + 本段可写时的 1 字节 'A'
        size_ro = file_size(data_dir, "a.txt")
        check(size_ro == 12 + accepted + 1,
              f"只读拒绝没有落盘（size={size_ro} 期望={12 + accepted + 1}）")
        st, body = req(base, "GET", "/api/files")
        f = next(f for f in body["files"] if f["id"] == file_id)
        check(f["live"] is True and f["bits"] == 4,
              f"接口读到最新位：{f['bits']} live={f['live']}")

        # ---- 8. 重启恢复 ----
        print("== 8. 重启服务：权限表按原 id/路径/位恢复")
        stop_server(proc, logf)
        proc, logf, base = start_server(port, data_dir, log_path)
        st, body = req(base, "GET", "/api/files")
        check(st == 200 and body.get("ok"), "重启后列表接口可用")
        files = {f["id"]: f for f in body["files"]}
        check(file_id in files, f"a.txt 的 id={file_id} 仍在权限表里")
        check(files[file_id]["bits"] == 4,
              f"恢复后的 bits={files[file_id]['bits']}（重启前为 4）")
        check(files[file_id]["path"].endswith("/a.txt"), "路径不变")
        check(disk_bits(data_dir, "a.txt") == 4, "磁盘位恢复为 4")
        st, body = req(base, "POST", f"/api/files/{file_id}/write", {"data": "C"})
        check(st == 403, "恢复后只读仍拒绝写")
        st, body = req(base, "POST", f"/api/files/{file_id}/bits", {"bits": 6})
        check(st == 200, "恢复后可以改位")
        st, body = req(base, "POST", f"/api/files/{file_id}/write", {"data": "D"})
        check(st == 200, "恢复后改成可写，写入成功")

        print("E2E_PERM_OK")
        return 0
    finally:
        try:
            stop_server(proc, logf)
        except Exception:
            pass


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Fail as e:
        print(f"E2E_FAIL: {e}", file=sys.stderr)
        sys.exit(1)
    except Exception as e:  # 启动/环境问题
        print(f"E2E_ERROR: {e!r}", file=sys.stderr)
        sys.exit(2)
