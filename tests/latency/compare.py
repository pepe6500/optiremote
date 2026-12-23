"""여러 결과를 묶어 마크다운 표로 견준다. 사용: py compare.py 이름=a.json,b.json 이름=c.json ...
예상 표시 시각이 표시 제출보다 빠르거나 100 ms 넘게 늦은 표본은 브라우저 값이 잘못된 것이라 빼고 개수를 적는다."""
import random, statistics as st, sys
from analyze import STAGES, analyze, pct

GHZ = 3.6  # Ryzen 5 3500X 기준 클럭(TSC). 스레드 사이클을 ms로 바꿀 때만 쓴다.
CPU = [("수신 → SendInput 직전", "RX", "INJ0"), ("SendInput", "INJ0", "INJ1"), ("색 변환 명령", "CV0", "CV1"),
       ("변환 → 프레임 준비", "CV1", "FRAME"), ("프레임 준비 → 인코더 제출", "FRAME", "SUBMIT"), ("패킷화", "PK0", "PK1")]


def boot(a, b, n=2000):
    """두 표본 중앙값 차이의 95% 구간(부트스트랩)."""
    rng = random.Random(1)
    d = sorted(st.median(rng.choices(b, k=len(b))) - st.median(rng.choices(a, k=len(a))) for _ in range(n))
    return d[int(n * .025)], d[int(n * .975)]


def main():
    groups = []
    for arg in sys.argv[1:]:
        name, files = arg.split("=", 1)
        S, bad, sent, missed, cpu, gpu, cyc = [], 0, 0, 0, [], [], {}
        for f in files.split(","):
            d, rows, by, times, s = analyze(f)
            ok = [x for x in s if 0 <= x["exp"] - x["pres"] <= 100]
            bad += len(s) - len(ok); S += ok
            for r in d["rounds"]:
                sent += r["sent"]; missed += r["missed"]; cpu.append(r["cpuPct"]); gpu += [g for g in r.get("gpu", []) if len(g) >= 5]
            last = {}
            for t, tag, a, b, c, tid in rows:
                for n, x, y in CPU:
                    p = last.get((tid, x))
                    if tag == y and p and t - p[0] < 50:
                        cyc.setdefault(n, []).append(((c - p[1]) / GHZ / 1e6, t - p[0]))
                last[(tid, tag)] = (t, c)
        groups.append((name, S, cyc))
        extra = f", GPU 클럭 중앙값 {st.median(g[3] for g in gpu):.0f} MHz, 전력 {st.median(g[4] for g in gpu):.0f} W, 인코더 사용률 {st.mean(g[1] for g in gpu):.0f}%" if gpu else ""
        print(f"- {name}: 표본 {len(S)}(뺀 것 {bad}, 보낸 것 {sent}, 놓침 {missed}), CPU {min(cpu)}~{max(cpu)}%{extra}")
    print("\n| 단계 (ms, 중앙값 / p95) | " + " | ".join(g[0] for g in groups) + " |\n|---|" + "---|" * len(groups))
    for name, x, y in STAGES:
        print(f"| {name} | " + " | ".join(f"{st.median(v):.2f} / {pct(v, .95):.2f}" for v in ([s[y] - s[x] for s in g[1]] for g in groups)) + " |")
    print("| 간격 맞추기에 막힌 시간(7에 포함) | " + " | ".join(f"{st.median(v):.2f} / {pct(v, .95):.2f}" for v in ([s["gate"] for s in g[1]] for g in groups)) + " |")
    print("| 평균: 입력 → 예상 표시 | " + " | ".join(f"{st.mean(s['exp'] - s['key'] for s in g[1]):.2f}" for g in groups) + " |")
    print("| 프레임 바이트 중앙값 | " + " | ".join(f"{st.median(s['bytes'] for s in g[1]):.0f}" for g in groups) + " |")
    base = [s["exp"] - s["key"] for s in groups[0][1]]
    for g in groups[1:]:
        v = [s["exp"] - s["key"] for s in g[1]]
        lo, hi = boot(base, v)
        print(f"\n{groups[0][0]} 대비 {g[0]}: 입력 → 예상 표시 중앙값 차이 {st.median(v) - st.median(base):+.2f} ms (95% 구간 {lo:+.2f} ~ {hi:+.2f})")
    print("\n| CPU 계산 (중앙값 ms, 스레드 사이클 / 흐른 시간) | " + " | ".join(g[0] for g in groups) + " |\n|---|" + "---|" * len(groups))
    for n, _, _ in CPU:
        print(f"| {n} | " + " | ".join(f"{st.median(c for c, _ in g[2][n]):.3f} / {st.median(w for _, w in g[2][n]):.3f}" if n in g[2] else "-" for g in groups) + " |")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
