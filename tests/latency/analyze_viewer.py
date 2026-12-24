"""run-viewer.mjs 결과를 단계별 지연으로 내고 run.mjs(크롬) 결과와 비교한다.
사용: py analyze_viewer.py <접속기.json>[,...] [<크롬.json>[,...]]
중계기로 넣은 지연(--relay, --sweep)은 compare.py처럼 빼지 않는다. 양쪽에 똑같이 들어 있어야 하므로 조건이 다르면 견주지 않는다.
CPU 사용률이 40%를 넘거나 사용자가 돌아와 끊긴 회차는 빼고 적는다."""
import json, math, os, random, statistics as st, sys

import analyze

MAX_CPU = 40


def usable(r):
    if r.get("error"):
        return r["error"]
    if r.get("userBack"):
        return "사용자가 돌아옴"
    return f"CPU {r['cpuPct']}%" if (r.get("cpuPct") or 0) > MAX_CPU else None


def condition(d):
    return {k: d.get(k, 0) for k in ("mode", "relayOneWayMs", "jitterMs", "lossPct", "sweepMs")} | {"dda": bool((d.get("dda") or {}).get("viewer")), "host": d.get("host") or d.get("hostExe")}


def viewer_samples(path):
    d = json.load(open(path, encoding="utf-8"))
    trace = path[:-5] + ".trace.bin"
    rows = analyze.load_trace(trace) if os.path.exists(trace) else []  # 호스트 기록이 없으면 호스트 안의 단계만 빠진다
    encoded, composed = {}, []
    for t, tag, rtp, *_ in rows:
        if tag == "WGC":
            composed.append(rtp / 10000.0)
        if tag in ("SUBMIT", "OUT", "SEND"):
            encoded.setdefault((tag, rtp), t)
    samples, unseen, dropped, phases = [], 0, [], []
    for n, r in enumerate(d["rounds"], 1):
        if why := usable(r):
            dropped.append(f"{d['label']} {n}회차({why})")
            continue
        frames = [f for f in r["frames"] if f[6]]
        phases += [(f[6] - f[3]) / 1000.0 for f in frames]
        for press in r["presses"]:
            press /= 1000.0
            key = next((k for k in d["keys"] if 0 <= k["msg"] / 1000.0 - press < 200), None)
            if not key:
                unseen += 1
                continue
            painted = key["painted"] / 1000.0
            s = {"key": press, "msg": key["msg"] / 1000.0, "painted": painted}
            hit = next((v for v in (d.get("dda") or {}).get("viewer", []) if v["v"] == key["n"] and 0 < v["got"] - painted < 1600), None)
            if hit:
                s["viewer_pres"] = hit["pres"]
            # 누른 번호가 처음 보인 프레임. 번호를 못 읽은 프레임이 바로 앞에 있으면 언제 처음 보였는지 모르므로 뺀다.
            near = [f for f in frames if 0 < f[6] / 1000.0 - painted < 1000]
            at = next((j for j, f in enumerate(near) if f[1] == key["n"]), None)
            if at is None or (at and near[at - 1][1] < 0):
                unseen += 1
                if hit:
                    samples.append(s)  # DXGI가 표시 시각을 알려 주지 않았어도 DDA가 본 시각은 있다
                continue
            rtp, _, first, last, decoded, presented, displayed = near[at]
            s |= {"first": first / 1000.0, "last": last / 1000.0, "decoded": decoded / 1000.0, "pres": presented / 1000.0, "exp": displayed / 1000.0}
            for tag in ("SUBMIT", "OUT", "SEND"):
                if (tag, rtp) in encoded:
                    s[tag] = encoded[(tag, rtp)]
            samples.append(s)
    return d, samples, unseen, dropped, phases, composed


def chrome_samples(path):
    d, rows, _, _, s = analyze.analyze(path)
    dropped, ranges = [], []
    for n, r in enumerate(d["rounds"], 1):
        if why := usable(r):
            dropped.append(f"{d['label']} {n}회차({why})")
        else:
            ranges.append((r["startQpcMs"], r["endQpcMs"]))
    s = [x for x in s if any(a <= x["key"] <= b for a, b in ranges)]
    ok = [x for x in s if 0 <= x["exp"] - x["pres"] <= 100]  # compare.py와 같다: 브라우저 값이 잘못된 표본
    return d, ok, len(s) - len(ok), dropped, [r[2] / 10000.0 for r in rows if r[1] == "WGC"]


STAGES = [("입력 → 시험 창이 받음", "key", "msg"), ("시험 창: 그리기", "msg", "painted"), ("그림 → 인코더 제출", "painted", "SUBMIT"),
          ("인코딩", "SUBMIT", "OUT"), ("인코딩 끝 → 마지막 패킷 받음", "OUT", "last"), ("받음 → 표시 명령", "last", "pres"),
          ("표시 명령 → 화면 주기 시작", "pres", "exp"), ("합: 받음 → 화면 주기 시작", "last", "exp"), ("합: 입력 → 표시 명령", "key", "pres"), ("합: 입력 → 표시", "key", "exp")]


def spread(name, waits, period):
    """도착이 화면 주기의 어디에 떨어졌는지. 고르면 여섯 칸이 모두 17%쯤이고 쏠림이 0에 가깝다."""
    x = [w % period / period for w in waits]
    cells = [0] * 6
    for v in x:
        cells[min(5, int(v * 6))] += 1
    lean = math.hypot(sum(math.cos(2 * math.pi * v) for v in x), sum(math.sin(2 * math.pi * v) for v in x)) / len(x)
    print(f"  {name}: 한 주기를 여섯으로 나눈 비율 {' '.join(f'{c / len(x) * 100:.0f}%' for c in cells)}, 쏠림 {lean:.2f} (0 고름, 1 한곳), n={len(x)}")


def endpoint(name, ends, composed, period):
    """끝점이 실제 화면 주기의 어디에 있는지. WGC가 적은 시각은 주 모니터의 주기에 맞춰져 있어 두 결과를 잇는 기준이 된다."""
    composed = sorted(composed)
    x = []
    for e in ends:
        near = min(composed, key=lambda c: abs(c - e), default=None)
        if near is not None and abs(near - e) < 200:
            x.append((e - near + period / 2) % period - period / 2)
    if x:
        print(f"  {name}: 끝점 - 가장 가까운 캡처 주기 시각, 중앙값 {st.median(x):+.2f} ms (5%~95% {analyze.pct(x, .05):+.2f}~{analyze.pct(x, .95):+.2f})")


def main():
    ours, chrome, dropped, conditions, phases, composed, gaps = [], [], [], [], [], [], []
    for path in sys.argv[1].split(","):
        d, s, unseen, drop, phase, comp = viewer_samples(path)
        ours += s; dropped += drop; phases += phase; composed += comp
        conditions.append(condition(d))
        print(f"## {d['label']} {d['codec']} {d['mode']} 창 {','.join(d['at'])}  표본 {len(s)}, 못 찾은 것 {unseen}")
        for r in d["rounds"]:
            shown = [f[6] for f in r["frames"] if f[6]]
            gaps += [(b - a) / 1000.0 for a, b in zip(shown, shown[1:])]
            fps = (len(shown) - 1) / (shown[-1] - shown[0]) * 1e6 if len(shown) > 1 else 0
            unread = sum(1 for f in r["frames"] if f[1] < 0)
            gpu = [round(st.mean(c)) for c in zip(*[g for g in r["gpu"] if len(g) >= 4])]
            print(f"  {r.get('ready')} 표시 {fps:.1f}fps 못 읽은 프레임 {unread}/{len(r['frames'])} CPU {r.get('cpuPct')}% GPU/인코더/디코더/클럭 {gpu} {r.get('userBack') or ''} {r.get('error') or ''}")
            print("   ", r.get("stats"))
    if ours:
        print(f"  {'단계':<34}{'중앙값':>8}{'p95':>8}{'최소':>8}   n")
    for name, a, b in STAGES:
        v = [s[b] - s[a] for s in ours if a in s and b in s]
        if v:
            print(f"  {name:<34}{st.median(v):8.2f}{analyze.pct(v, .95):8.2f}{min(v):8.2f}{len(v):5}")
    bad = 0
    for path in sys.argv[2].split(",") if len(sys.argv) > 2 else []:
        d, s, wrong, drop, comp = chrome_samples(path)
        chrome += s; bad += wrong; dropped += drop
        conditions.append(condition(d))
        print(f"## 크롬 {d['label']}  표본 {len(s)} CPU {[x['cpuPct'] for x in d['rounds']]} 요청 {d['page'].get('offerFps')}")
        endpoint("크롬", [x["exp"] for x in s], comp, 1000 / d["display"]["hz"])
    print("조건", conditions[0], "| 뺀 회차:", ", ".join(dropped) or "없음", f"| 뺀 크롬 표본 {bad}")
    timed = [s for s in ours if "exp" in s]
    if timed and gaps:
        period = st.median(gaps)  # 모니터 주기만큼의 fps를 받으므로 표시 간격의 중앙값이 접속기 모니터의 한 주기다
        endpoint("접속기", [s["exp"] for s in timed], composed, period)
        spread("받음 → 화면 주기 시작, 모든 프레임", phases, period)
        spread("표시 명령 → 화면 주기 시작, 표본", [s["exp"] - s["pres"] for s in timed], period)
    if not ours or not chrome:
        return
    if timed and gaps:
        spread("크롬 받음 → 예상 표시, 표본", [s["exp"] - s["recv"] for s in chrome], period)
    if any(c != conditions[0] for c in conditions):
        sys.exit("조건이 서로 달라 견주지 않는다: " + str(conditions))
    rng = random.Random(1)
    for name, a, b, first in (("입력 → 표시", "key", "exp", "key"), ("받음 → 표시", "last", "exp", "recv"),
                              ("입력 → DDA가 본 합성", "key", "viewer_pres", "key"), ("표시(각자 알려 준 끝점) → DDA가 본 합성", "exp", "viewer_pres", "exp")):
        mine, theirs = [s[b] - s[a] for s in ours if a in s and b in s], [s[b] - s[first] for s in chrome if b in s]
        if not mine or not theirs:
            continue
        diffs = sorted(st.median(rng.choices(mine, k=len(mine))) - st.median(rng.choices(theirs, k=len(theirs))) for _ in range(4000))
        print(f"{name}: 접속기 {st.median(mine):.1f}/{analyze.pct(mine, .95):.1f} (n={len(mine)}), 크롬 {st.median(theirs):.1f}/{analyze.pct(theirs, .95):.1f} (n={len(theirs)}), "
              f"차이 {st.median(mine) - st.median(theirs):+.1f} (95% {diffs[100]:+.1f}~{diffs[3899]:+.1f})")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
