"""움직이는 화면이 얼마나 고르게 나오는지 잰다. 사용: py smooth.py <결과.json> [...]
표시 간격은 브라우저가 알려 준 예상 표시 시각의 차이다. 모니터 한 주기의 1.5배를 넘으면 한 번 끊긴 것으로 센다."""
import json, statistics as st, sys
from analyze import analyze, pct

for path in sys.argv[1:]:
    d, rows, by, times, s = analyze(path)
    period = 1000 / (d.get("display", {}).get("hz") or 60)
    name = d["label"]
    tot = {"frames": 0, "drop": 0, "freeze": 0, "lost": 0, "nack": 0, "sec": 0}
    jit = []
    for r in d["rounds"]:
        a, b = r["stats0"]["video"], r["stats1"]["video"]
        for k, f in (("frames", "framesDecoded"), ("drop", "framesDropped"), ("freeze", "freezeCount"), ("lost", "packetsLost"), ("nack", "nackCount")):
            tot[k] += (b.get(f) or 0) - (a.get(f) or 0)
        jit += [x["jitter"] * 1000 for x in (a, b) if x.get("jitter") is not None]
        tot["sec"] += (r["endQpcMs"] - r["startQpcMs"]) / 1000
    exp = [f["exp"] for f in d["page"]["frames"]]
    gap = [b - a for a, b in zip(exp, exp[1:]) if 0 < b - a < 500]
    ok = [x for x in s if 0 <= x["exp"] - x["pres"] <= 100]
    lat = [x["exp"] - x["key"] for x in ok]
    wait = [x["pres"] - x["recv"] for x in ok]
    print(f"{name:10} 버퍼목표 {d['rounds'][-1]['stats1'].get('jitterBufferTarget')} 브라우저 jitter {st.median(jit) if jit else float('nan'):.1f} ms | "
          f"입력→표시 {st.median(lat):.1f}/{pct(lat, .95):.1f} 버퍼 대기 {st.median(wait):.1f} | "
          f"표시 간격 중앙값 {st.median(gap):.1f} p95 {pct(gap, .95):.1f} p99 {pct(gap, .99):.1f} | "
          f"건너뜀 {sum(g > period * 1.5 for g in gap) / len(gap) * 100:.1f}% 100ms 넘게 멈춤 {sum(g > 100 for g in gap)} | "
          f"프레임 {tot['frames']} 드롭 {tot['drop']} 멈춤 {tot['freeze']} 손실 {tot['lost']} 재요청 {tot['nack']}")
