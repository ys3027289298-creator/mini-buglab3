#!/usr/bin/env python3 -I
"""
在同一批「开始/结束时间点」上并排计算两种写法，证明缺陷只在运行时暴露：

  旧写法（缺陷）：
      ms   = (b_sec - a_sec) * 1000 + (b_nsec / 1e6 - a_nsec / 1e6)
      ns   = ms * 1e6
    两侧纳秒各自整除后再相减，同一秒内的 900 ms 被截成 0；
    有符号秒差配反向借位时，后一个时间点减前一个还会得到负值。

  新写法（timediff）：
      ns = (b_sec - a_sec) * 1e9 + (b_nsec - a_nsec)
    同秒直接得到纳秒差，跨秒由同一个数承担借位。

数据来源：requests 表里的 (start_sec, start_nsec, end_sec, end_nsec)。
--db 指定库；输出写到 stdout，由 timeout.mk 重定向到 artifacts/timediff/。
"""
import argparse
import sqlite3
import sys

NS = 1_000_000_000


def old_ns(ssec, sn, esec, en):
    ds = esec - ssec
    return (ds * 1000 + (en // 1_000_000) - (sn // 1_000_000)) * 1_000_000


def new_ns(ssec, sn, esec, en):
    return (esec - ssec) * NS + (en - sn)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--db", required=True)
    ap.add_argument("--limit-examples", type=int, default=12)
    ns = ap.parse_args(argv)

    con = sqlite3.connect(ns.db)
    rows = con.execute(
        "SELECT request_id, start_sec, start_nsec, end_sec, end_nsec,"
        " budget_ms, verdict FROM requests ORDER BY request_id").fetchall()
    con.close()

    zero_but_nonzero = 0
    negative_but_later = 0
    numerically_wrong = 0
    verdict_flipped = 0
    examples = []
    for rid, ssec, sn, esec, en, budget, verdict in rows:
        o = old_ns(ssec, sn, esec, en)
        n = new_ns(ssec, sn, esec, en)
        if o != n:
            numerically_wrong += 1
        if o == 0 and n != 0:
            zero_but_nonzero += 1
        if o < 0 and n > 0:
            negative_but_later += 1
        if (o > budget * 1_000_000) != (n > budget * 1_000_000):
            verdict_flipped += 1
        if o != n and len(examples) < ns.limit_examples:
            examples.append((rid, ssec, sn, esec, en, o, n, budget, verdict))

    print("同一批开始/结束时间点，旧写法 vs timediff")
    print(f"样本行数: {len(rows)}")
    print()
    print(f"  旧写法算出 0、真实间隔非零的行数 : {zero_but_nonzero}")
    print(f"  旧写法算出负值、后一个确实在后的行数: {negative_but_later}")
    print(f"  旧写法数值不正确（含截成 0/负数）  : {numerically_wrong}")
    print(f"  超时结论因旧写法而翻转的行数       : {verdict_flipped}")
    print()
    if examples:
        print("抽样（request_id, 开始, 结束, 旧写法 ns, 新写法 ns, 预算 ms, 旧结论）")
        for rid, ssec, sn, esec, en, o, n, budget, verdict in examples:
            print(f"  #{rid}  {ssec}.{sn:09d} -> {esec}.{en:09d}"
                  f"  old={o}  new={n}  budget={budget}ms  stored={verdict}")
    print()
    ok = zero_but_nonzero == 0 and negative_but_later == 0
    print("结论:", "PASS（旧写法在该数据上未复现缺陷）" if ok else "REPRODUCED（缺陷已复现）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
