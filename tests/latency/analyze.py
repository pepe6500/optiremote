"""run.mjs 결과와 호스트 기록을 이어 단계별 지연을 낸다. 사용: py analyze.py <결과.json> [...]"""
import bisect, json, statistics as st, struct, sys

TAG = {1: "RX", 2: "DC", 3: "INJ0", 4: "INJ1", 5: "ARR", 6: "WGC", 7: "CV0", 8: "CV1", 9: "FRAME", 10: "CREDIT",
       11: "SUBMIT", 12: "OUT", 13: "PK0", 14: "PK1", 15: "SEND", 16: "PACED", 17: "GATE0", 18: "GATE1"}


def pct(v, p):
    v = sorted(v)
    k = (len(v) - 1) * p
    lo = int(k)
    hi = min(lo + 1, len(v) - 1)
    return v[lo] + (v[hi] - v[lo]) * (k - lo)


def load_trace(path):
    raw = open(path, "rb").read()
    freq, n = struct.unpack_from("<QQ", raw, 0)
    rows = []
    for q, a, b, cyc, tag, tid in struct.iter_unpack("<QQQQII", raw[16:16 + n * 40]):
        if tag:
            rows.append((q / freq * 1000.0, TAG.get(tag, tag), a, b, cyc, tid))
    rows.sort(key=lambda r: r[0])
    return rows


def analyze(path):
    d = json.load(open(path, encoding="utf-8"))
    rows = load_trace(d["tracePath"])
    by = {}
    for r in rows:
        by.setdefault(r[1], []).append(r)
    times = {k: [r[0] for r in v] for k, v in by.items()}

    def after(tag, t, pred=None):
        v = by.get(tag, [])
        i = bisect.bisect_left(times.get(tag, []), t)
        while i < len(v):
            if pred is None or pred(v[i]):
                return v[i]
            i += 1
        return None

    def before(tag, t):
        i = bisect.bisect_right(times.get(tag, []), t) - 1
        return by[tag][i] if i >= 0 else None

    off = d["clock"]["offset"]
    page = d["page"]
    frames = page["frames"]
    keylog = {}
    for k in d["keyLog"]:
        keylog.setdefault(k["counter"], []).append(k)
    samples = []
    for f in page["found"]:
        fr = frames[f["i"]]
        t_pres, t_exp = fr["pres"] + off, fr["exp"] + off
        ks = [k for k in keylog.get(f["counter"], []) if 0 < t_pres - k["painted"] < 1600]
        if not ks:
            continue
        k = ks[-1]
        inj0 = before("INJ0", k["msg"])
        if not inj0 or k["msg"] - inj0[0] > 60:
            continue
        dc = before("DC", inj0[0]); rx = before("RX", inj0[0])
        sends = [s + off for s in page["sends"] if s + off <= rx[0] + 0.5]
        stamps = [x["stamp"] + off for x in page["keys"] if x["now"] + off <= rx[0] + 0.5]
        if not sends or not stamps:
            continue
        rtp = fr["rtp"]
        frame = after("FRAME", k["painted"] - 40, lambda r: r[2] == rtp)
        if not frame:
            continue
        s = {"key": stamps[-1], "send": sends[-1], "rx": rx[0], "inj": inj0[0], "msg": k["msg"], "painted": k["painted"]}
        wgc = before("WGC", frame[0])
        s["compose"] = wgc[2] / 10000.0  # WGC가 적은 시각. 실제로는 다음 vsync(로컬 모니터에 보일 시각)에 가깝다.
        s["wgc"] = wgc[0]
        arrived = before("ARR", wgc[0])
        s["arr"] = arrived[0] if arrived else wgc[0]
        s["frame"] = frame[0]
        s["submit"] = after("SUBMIT", frame[0], lambda r: r[2] == rtp)[0]
        out = after("OUT", frame[0], lambda r: r[2] == rtp)
        pk1 = after("PK1", frame[0], lambda r: r[2] == rtp)
        s["out"], s["pk1"] = out[0], pk1[0]
        snd = [r for r in by["SEND"][bisect.bisect_left(times["SEND"], out[0]):][:4000] if r[2] == rtp]
        s["send0"], s["send1"], s["packets"], s["bytes"] = snd[0][0], snd[-1][0], len(snd), sum(r[3] & 0xffff for r in snd)
        s["recv"] = (fr["recv"] or 0) + off
        s["proc"] = (fr["proc"] or 0) * 1000.0
        s["pres"], s["exp"], s["cb"] = t_pres, t_exp, fr["cb"] + off
        s["changed_key"] = frame[3]
        s["skipped"] = sum(1 for r in by["WGC"][bisect.bisect_left(times["WGC"], k["painted"]):bisect.bisect_left(times["WGC"], wgc[0])])
        g = before("GATE0", wgc[0]); g1 = before("GATE1", wgc[0])
        s["gate"] = max(0.0, (g1[0] if g1 else 0) - max(s["arr"], g[0])) if g and g1 and g1[0] > s["arr"] else 0.0
        for who in ("host", "viewer"):
            hit = [v for v in d.get("dda", {}).get(who, []) if v["v"] == f["counter"] and 0 < v["got"] - k["painted"] < 1600]
            if hit:
                s[who + "_pres"], s[who + "_got"] = hit[0]["pres"], hit[0]["got"]
        samples.append(s)
    return d, rows, by, times, samples


STAGES = [
    ("1 뷰어: 키 이벤트 → 데이터 채널 send", "key", "send"),
    ("2 전송: send → 호스트 UDP 수신", "send", "rx"),
    ("3 호스트: 수신 → SendInput 직전", "rx", "inj"),
    ("4 윈도우: SendInput → 창이 메시지 받음", "inj", "msg"),
    ("5 시험 창: 그리기", "msg", "painted"),
    ("6 DWM 합성과 캡처 전달: 그림 → WGC 콜백", "painted", "arr"),
    ("7 호스트: 콜백 → 프레임 꺼냄(간격 대기 포함)", "arr", "wgc"),
    ("8 색 변환 명령 + 인코더 제출", "wgc", "submit"),
    ("9 인코딩(GPU 색 변환 포함)", "submit", "out"),
    ("10 패킷화", "out", "pk1"),
    ("11 첫 패킷 → 마지막 패킷 송신", "send0", "send1"),
    ("12 마지막 송신 → 브라우저 프레임 수신", "send1", "recv"),
    ("13 수신 → 표시 제출(지터 버퍼+디코딩+대기)", "recv", "pres"),
    ("14 표시 제출 → 예상 표시 시각(vsync)", "pres", "exp"),
    ("합: 입력 → 표시 제출", "key", "pres"),
    ("합: 입력 → 예상 표시", "key", "exp"),
    ("참고: 캡처(콜백) → 로컬 모니터 표시(WGC 시각)", "arr", "compose"),
    ("참고: 로컬 모니터 표시 → 원격 예상 표시", "compose", "exp"),
    ("합: 캡처(콜백) → 표시 제출", "arr", "pres"),
    ("합: 캡처(콜백) → 예상 표시", "arr", "exp"),
]


def main():
    for path in sys.argv[1:]:
        d, rows, by, times, S = analyze(path)
        r = d["rounds"]
        print(f"\n## {d['label']}  표본 {len(S)}  CPU {[x['cpuPct'] for x in r]}  놓침 {sum(x['missed'] for x in r)}/{sum(x['sent'] for x in r)}")
        s1 = r[-1]["stats1"]
        v = s1["video"]
        print(f"  코덱 {s1['codec']['mime']} {s1['codec'].get('fmtp','')} 디코더 {v.get('decoderImplementation','(브라우저가 알려 주지 않음)')} {v['frameWidth']}x{v['frameHeight']} RTT {s1.get('rttMs')} jbTarget {s1['jitterBufferTarget']}")
        a, b = r[0]["stats0"]["video"], v
        n = max(1, b["framesDecoded"] - a["framesDecoded"])
        e = max(1, b["jitterBufferEmittedCount"] - a["jitterBufferEmittedCount"])
        print(f"  평균: 디코딩 {(b['totalDecodeTime']-a['totalDecodeTime'])/n*1000:.2f} ms  지터 버퍼 {(b['jitterBufferDelay']-a['jitterBufferDelay'])/e*1000:.2f} ms  프레임 {n}  드롭 {b['framesDropped']-a['framesDropped']}")
        g = [row for x in r for row in x.get("gpu", []) if len(row) >= 3]
        if g:
            print("  GPU/인코더/디코더 평균 사용률 " + " / ".join(f"{sum(c)/len(c):.0f}%" for c in list(zip(*g))[:3]))
        print(f"  시계 맞춤 왕복 {d['clock']['rtt']:.2f} ms, NavigationStart 차이 {d['clock']['navigationStartMs']-d['clock']['offset']:.3f} ms, 픽셀 읽기 중앙값 {st.median(d['page']['readMs']):.2f} ms")
        if not S:
            continue
        print(f"  {'단계':<44}{'중앙값':>8}{'p95':>8}{'최소':>8}")
        for name, x, y in STAGES:
            vals = [s[y] - s[x] for s in S]
            print(f"  {name:<44}{st.median(vals):8.2f}{pct(vals, .95):8.2f}{min(vals):8.2f}")
        for name, x, y in (("DDA 호스트: 그림 → DWM 합성 제출", "painted", "host_pres"), ("DDA 호스트: 그림 → DDA로 받음", "painted", "host_got"),
                           ("DDA 호스트: WGC 콜백 → DDA로 받음(음수면 DDA가 빠름)", "arr", "host_got"),
                           ("DDA 보는 쪽: 표시 제출 → DWM 합성 제출", "pres", "viewer_pres"), ("DDA 보는 쪽: 예상 표시 → DWM 합성 제출", "exp", "viewer_pres"),
                           ("DDA 보는 쪽 합: 입력 → 보는 모니터 DWM 합성 제출", "key", "viewer_pres")):
            vals = [s[y] - s[x] for s in S if y in s]
            if vals:
                print(f"  {name:<44}{st.median(vals):8.2f}{pct(vals, .95):8.2f}{min(vals):8.2f}  n={len(vals)}")
        for name, key in (("디코더 처리(processingDuration)", "proc"), ("간격 맞추기에 막힌 시간", "gate"), ("프레임 바이트", "bytes"), ("패킷 수", "packets"), ("변화 전에 지나간 캡처 수", "skipped")):
            vals = [s[key] for s in S]
            print(f"  {name:<44}{st.median(vals):8.2f}{pct(vals, .95):8.2f}{min(vals):8.2f}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
