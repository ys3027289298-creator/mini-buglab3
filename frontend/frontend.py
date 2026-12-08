#!/usr/bin/env python3
"""
前端客户端：配置/回显信号频率，落库由服务端写 signal 库的 freq_config 表。
仅用标准库；以 python3 -I 运行，规避当前目录的同名模块注入。
用法:
  frontend.py set  <base_url> <freq_hz>
  frontend.py get  <base_url>
  frontend.py status <base_url>
  frontend.py pause <base_url> [seconds]
"""
import json
import sys
import urllib.request
import urllib.error


def request(url, data=None):
    body = None
    headers = {"Content-Type": "application/json"}
    if data is not None:
        body = json.dumps(data).encode()
    req = urllib.request.Request(url, data=body, headers=headers,
                                 method="POST" if data is not None else "GET")
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            return resp.status, json.loads(resp.read().decode())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode())


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    cmd, base = sys.argv[1], sys.argv[2].rstrip("/")

    if cmd == "set":
        freq = int(sys.argv[3])
        code, payload = request(base + "/freq", {"freq_hz": freq})
        print(f"POST /freq -> {code}")
        print(json.dumps(payload, indent=2))
        if code != 200 or payload.get("echo") is not True:
            return 1
        # 回显校验：再 GET 一次，确认服务端生效值与配置一致
        _, got = request(base + "/freq")
        print("回显校验 GET /freq =", got)
        if got.get("freq_hz") != freq:
            print("FAIL: 回显频率与配置不一致", file=sys.stderr)
            return 1
        print("OK: 频率已回显并由服务端持久化到 freq_config 表")
    elif cmd == "get":
        code, payload = request(base + "/freq")
        print(code, json.dumps(payload))
    elif cmd == "status":
        code, payload = request(base + "/status")
        print(code, json.dumps(payload, indent=2))
    elif cmd == "pause":
        secs = int(sys.argv[3]) if len(sys.argv) > 3 else 2
        code, payload = request(base + f"/fault/drain_pause?secs={secs}")
        print(code, json.dumps(payload))
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
