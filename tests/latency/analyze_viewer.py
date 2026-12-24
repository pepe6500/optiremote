"""run-viewer.mjs 결과를 단계별 지연으로 내고 run.mjs(크롬) 결과와 비교한다.
사용: py analyze_viewer.py <접속기.json>[,...] [<크롬.json>[,...]]"""
import json, os, random, statistics as st, sys

import analyze


def viewer_samples(path):
    d = json.load(open(path, encoding="utf-8"))
    trace = path[:-5] + ".trace.bin"
    rows = analyze.load_trace(trace) if os.path.exists(trace) else []  # 호스트 기록이 없으면 호스트 안의 단계만 빠진다
    encoded = {}
    for t, tag, rtp, *_ in rows:
        if tag in ("SUBMIT", "OUT", "SEND"):
            encoded.setdefault((tag, rtp), t)
            if tag == "SEND":
                encoded[("SENT", rtp)] = t
    samples, unseen = [], 0
    for r in d["rounds"]:
        frames = [f for f in r["frames"] if f[6]]
        for i, press in enumerate(r["presses"]):
            press /= 1000.0
            key = next((k for k in d["keys"] if 0 <= k["msg"] / 1000.0 - press < 200), None)
            if not key:
                unseen += 1
                continue
            painted = key["painted"] / 1000.0
            # 누른 번호가 처음 보인 프레임. 번호를 못 읽은 프레임이 바로 앞에 있으면 언제 처음 보였는지 모르므로 뺀다.
            near = [f for f in frames if 0 < f[6] / 1000.0 - painted < 1000]
            at = next((j for j, f in enumerate(near) if f[1] == key["n"]), None)
            if at is None or (at and near[at - 1][1] < 0):
                unseen += 1
                continue
            rtp, _, first, last, decoded, presented, displayed = near[at]
            s = {"key": press, "msg": key["msg"] / 1000.0, "painted": painted, "first": first / 1000.0, "last": last / 1000.0,
                 "decoded": decoded / 1000.0, "pres": presented / 1000.0, "exp": displayed / 1000.0}
            for tag in ("SUBMIT", "OUT", "SEND", "SENT"):
                if (tag, rtp) in encoded:
                    s[tag] = encoded[(tag, rtp)]
            samples.append(s)
    return d, samples, unseen


STAGES = [("입력 → 시험 창이 받음", "key", "msg"), ("시험 창: 그리기", "msg", "painted"), ("그림 → 인코더 제출", "painted", "SUBMIT"),
          ("인코딩", "SUBMIT", "OUT"), ("인코딩 끝 → 마지막 패킷 받음", "OUT", "last"), ("받음 → 표시 명령", "last", "pres"),
          ("표시 명령 → 화면 주기 시작", "pres", "exp"), ("합: 받음 → 화면 주기 시작", "last", "exp"), ("합: 입력 → 표시 명령", "key", "pres"), ("합: 입력 → 표시", "key", "exp")]


def main():
    ours, chrome = [], []
    for path in sys.argv[1].split(","):
        d, s, unseen = viewer_samples(path)
        ours += s
        print(f"## {d['label']} {d['codec']} {d['mode']}  표본 {len(s)}, 못 찾은 것 {unseen}")
        for r in d["rounds"]:
            shown = [f[6] for f in r["frames"] if f[6]]
            fps = (len(shown) - 1) / (shown[-1] - shown[0]) * 1e6 if len(shown) > 1 else 0
            unread = sum(1 for f in r["frames"] if f[1] < 0)
            print(f"  {r.get('ready')} 표시 {fps:.1f}fps 못 읽은 프레임 {unread}/{len(r['frames'])} CPU {r.get('cpuPct')}% GPU/인코더/디코더/클럭 {[round(st.mean(c)) for c in zip(*r['gpu'])]} {r.get('userBack') or ''} {r.get('error') or ''}")
            print("   ", r.get("stats"))
    print(f"  {'단계':<34}{'중앙값':>8}{'p95':>8}{'최소':>8}   n")
    for name, a, b in STAGES:
        v = [s[b] - s[a] for s in ours if a in s and b in s]
        if v:
            print(f"  {name:<34}{st.median(v):8.2f}{analyze.pct(v, .95):8.2f}{min(v):8.2f}{len(v):5}")
    if len(sys.argv) < 3:
        return
    for path in sys.argv[2].split(","):
        d, _, _, _, s = analyze.analyze(path)
        chrome += s
        print(f"## 크롬 {d['label']}  표본 {len(s)} CPU {[x['cpuPct'] for x in d['rounds']]}")
    for name, a, b, first in (("입력 → 표시", "key", "exp", "key"), ("받음 → 표시", "last", "exp", "recv")):
        mine, theirs = [s[b] - s[a] for s in ours], [s[b] - s[first] for s in chrome]
        diffs = sorted(st.median(random.choices(mine, k=len(mine))) - st.median(random.choices(theirs, k=len(theirs))) for _ in range(4000))
        print(f"{name}: 접속기 {st.median(mine):.1f}/{analyze.pct(mine, .95):.1f} (n={len(mine)}), 크롬 {st.median(theirs):.1f}/{analyze.pct(theirs, .95):.1f} (n={len(theirs)}), "
              f"차이 {st.median(mine) - st.median(theirs):+.1f} (95% {diffs[100]:+.1f}~{diffs[3899]:+.1f})")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
