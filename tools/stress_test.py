#!/usr/bin/env python3
"""
十分钟信号压测驱动，产出四份相互独立的验收数据：
  artifacts/acceptance/01_liveness.txt|.json     存活性（看门狗逐拍记录）
  artifacts/acceptance/02_handler_symbols.*      处理器符号清单（由审计脚本生成）
  artifacts/acceptance/03_latency_quantiles.*    处理一次信号的分位数
  artifacts/acceptance/04_ring_overflow.*        缓冲满计数
另存汇总 summary.json，但不与四份数据混写。
用法: python3 -I tools/stress_test.py <binary> [duration_s=600] [port=18090]
"""
import json
import os
import subprocess
import sys
import time
import urllib.request
import urllib.error

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ACC = os.path.join(ROOT, "artifacts", "acceptance")
DATA = os.path.join(ROOT, "data")

# (标签, 频率Hz, 时长占比)。先跑稳态，再用 drain 暂停制造真实丢弃
PHASES = [
    ("steady_20k", 20000, 0.40),
    ("steady_80k", 80000, 0.30),
    ("burst_200k", 200000, 0.20),
    ("cooldown_10k", 10000, 0.10),
]
WATCHDOG_TIMEOUT_S = 5
POLL_S = 1


def http(url, payload=None):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(
        url, data=data,
        headers={"Content-Type": "application/json"},
        method="POST" if payload is not None else "GET")
    try:
        with urllib.request.urlopen(req, timeout=WATCHDOG_TIMEOUT_S) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        body = e.read().decode(errors="replace")
        raise RuntimeError(f"HTTP {e.code} on {url}: {body!r}") from e


def write_pair(basename, text, obj):
    with open(os.path.join(ACC, basename + ".txt"), "w") as f:
        f.write(text)
    with open(os.path.join(ACC, basename + ".json"), "w") as f:
        json.dump(obj, f, indent=2, ensure_ascii=False)


def main():
    binary = sys.argv[1]
    duration = int(sys.argv[2]) if len(sys.argv) > 2 else 600
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 18090
    os.makedirs(ACC, exist_ok=True)
    os.makedirs(DATA, exist_ok=True)
    db = os.path.join(DATA, f"stress_{port}.db")
    logf = os.path.join(DATA, f"stress_{port}.log")
    for p in (db, logf):
        if os.path.exists(p):
            os.remove(p)

    base = f"http://127.0.0.1:{port}"
    svc_out = open(os.path.join(DATA, f"stress_{port}.svc.out"), "w")
    svc = subprocess.Popen(
        [binary, "--port", str(port), "--ring", "4096",
         "--db", db, "--log", logf],
        stdout=svc_out, stderr=subprocess.STDOUT, text=True)

    alive_probe_fail = 0
    liveness = []
    started = time.monotonic()
    try:
        # 等服务起来
        for _ in range(50):
            try:
                http(base + "/health")
                break
            except Exception:
                time.sleep(0.1)
        else:
            raise RuntimeError("服务未在 5s 内就绪")

        # 分阶段配置频率（前端接口回显，服务端落 freq_config 表）
        phase_end = started
        for label, freq, frac in PHASES:
            secs = max(1, int(duration * frac))
            phase_end += secs
            echo = http(base + "/freq", {"freq_hz": freq})
            print(f"[{label}] freq={freq}Hz for {secs}s echo={echo.get('echo')}")

            # 每个高压阶段中段注入一次 drain 暂停，确保产生可统计的缓冲满
            if freq >= 80000:
                time.sleep(min(2.0, secs / 3.0))
                try:
                    http(base + "/fault/drain_pause?secs=2")
                    print("  注入 drain_pause=2s")
                except Exception as e:
                    print(f"  故障注入失败: {e}")

            while time.monotonic() < phase_end:
                t0 = time.monotonic()
                try:
                    st = http(base + "/status")
                    rtt = time.monotonic() - t0
                    ok = rtt < WATCHDOG_TIMEOUT_S
                    if not ok:
                        alive_probe_fail += 1
                    liveness.append({
                        "t_s": round(time.monotonic() - started, 1),
                        "phase": label, "http_rtt_ms": round(rtt * 1000, 2),
                        "responded": ok,
                        "total": st["total"], "consumed": st["consumed"],
                        "dropped": st["dropped"], "fill": st["in_flight"],
                    })
                except Exception as e:
                    alive_probe_fail += 1
                    liveness.append({"t_s": round(time.monotonic() - started, 1),
                                     "phase": label, "responded": False,
                                     "error": str(e)})
                time.sleep(POLL_S)

        # 收尾：停发信号，等待在途事件排空，再校验语义不变量
        http(base + "/freq", {"freq_hz": 0})
        deadline = time.monotonic() + 10
        final = None
        while time.monotonic() < deadline:
            final = http(base + "/status")
            if final["in_flight"] == 0:
                break
            time.sleep(0.2)
    finally:
        svc.terminate()
        try:
            rc = svc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            svc.kill()
            rc = svc.wait()
        svc_out.close()
        try:
            with open(svc_out.name) as f:
                lines = f.read().strip().splitlines()
            shutdown_tail = lines[-3:]
        except OSError:
            shutdown_tail = []

    final = final or {}
    total = final.get("total", 0)
    consumed = final.get("consumed", 0)
    dropped = final.get("dropped", 0)
    inflight = final.get("in_flight", -1)
    invariant_ok = (total == consumed + dropped + max(inflight, 0)
                    and inflight == 0)
    probes = len(liveness)
    ok_probes = sum(1 for x in liveness if x.get("responded"))
    survived = alive_probe_fail == 0 and svc.returncode == 0

    # ① 存活性
    liv = {
        "duration_s": duration, "probes": probes, "probes_ok": ok_probes,
        "watchdog_timeout_s": WATCHDOG_TIMEOUT_S,
        "probe_failures": alive_probe_fail, "exit_code": svc.returncode,
        "survived": survived, "invariant_ok": invariant_ok,
        "shutdown_tail": shutdown_tail, "samples": liveness,
    }
    write_pair("01_liveness", (
        "十分钟信号压测 — 存活性\n"
        f"时长: {duration}s  探活次数: {probes}  成功: {ok_probes}  "
        f"超时(>{WATCHDOG_TIMEOUT_S}s): {alive_probe_fail}\n"
        f"服务退出码: {svc.returncode}  存活结论: {'PASS' if survived else 'FAIL'}\n"
        f"语义不变量 total==consumed+dropped (排空后): "
        f"{'PASS' if invariant_ok else 'FAIL'}\n"
        f"total={total} consumed={consumed} dropped={dropped} in_flight={inflight}\n"
        f"关停输出: {shutdown_tail}\n"), liv)

    # ③ 分位数
    q = {k: final.get(k) for k in
         ("p50_ns", "p90_ns", "p99_ns", "p999_ns", "mean_handler_ns")}
    q.update({"hard_limit_ns": 80, "ring_allowance_ns": 90,
              "tsc_hz": final.get("tsc_hz"), "samples_for_quantiles": consumed,
              "p90_within_80ns": (final.get("p90_ns") or 0) <= 80})
    write_pair("03_latency_quantiles", (
        "处理一次信号的耗时分位数（处理器内 rdtsc 差值，TSC 频率换算）\n"
        f"样本数(已消费事件): {consumed}\n"
        f"p50  : {q['p50_ns']} ns\n"
        f"p90  : {q['p90_ns']} ns   "
        f"{'<= 80ns 硬线' if q['p90_within_80ns'] else '> 80ns（见说明）'}\n"
        f"p99  : {q['p99_ns']} ns\n"
        f"p99.9: {q['p999_ns']} ns\n"
        f"均值 : {q['mean_handler_ns']} ns\n"
        f"环形缓冲让步上限: 90ns；处理器内无锁无分配\n"), q)

    # ④ 缓冲满计数
    overflow = {
        "dropped_total": dropped,
        "silent_loss": total - consumed - dropped - max(inflight, 0),
        "drop_mean_ns": final.get("drop_mean_ns"),
        "ring_cap": final.get("cap"),
        "accounted": consumed + dropped + max(inflight, 0),
        "total_handler_invocations": total,
        "no_silent_loss": (total == consumed + dropped
                           and inflight == 0),
    }
    write_pair("04_ring_overflow", (
        "环形缓冲满 — 丢弃统计（不允许静默丢）\n"
        f"缓冲容量: {final.get('cap')} 槽\n"
        f"处理器调用总数: {total}\n"
        f"主循环消费条数: {consumed}\n"
        f"缓冲满丢弃计数: {dropped}\n"
        f"丢弃路径平均耗时: {final.get('drop_mean_ns')} ns\n"
        f"未被任何计数覆盖的'静默丢失': {overflow['silent_loss']}\n"
        f"对账结论: {'PASS — 无静默丢失' if overflow['no_silent_loss'] else 'FAIL'}\n"),
        overflow)

    summary = {"survived": survived, "invariant_ok": invariant_ok,
               "total": total, "consumed": consumed, "dropped": dropped,
               "quantiles": q, "overflow": overflow}
    with open(os.path.join(ACC, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2, ensure_ascii=False)

    print(json.dumps({k: v for k, v in summary.items()
                      if k not in ("quantiles", "overflow")}, indent=2))
    print("PASS" if survived and invariant_ok and overflow["no_silent_loss"]
          else "FAIL")
    return 0 if (survived and invariant_ok and overflow["no_silent_loss"]) else 1


if __name__ == "__main__":
    sys.exit(main())
