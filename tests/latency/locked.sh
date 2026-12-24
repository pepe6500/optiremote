#!/bin/bash
# 다른 작업의 빌드와 겹치지 않게 회차마다 잠금 파일을 잡고 잰다. 사용: bash locked.sh <목록 파일> <잠금 파일>
# 목록 한 줄: <이름> <빌드> <static|motion> [run.mjs에 더 줄 인자...]
cd "$(dirname "$0")" || exit 1
lock=$2
trap 'rm -f "$lock"' EXIT
# PC가 쉬고 있을 때만 잠금을 잡는다. 기다리는 동안 다른 작업의 빌드를 막지 않기 위해서다.
ready() {
  local idle cpu
  read -r idle cpu < <(powershell -NoProfile -ExecutionPolicy Bypass -File idle.ps1 | tr -d '\r')
  [ "${idle:-0}" -ge 45 ] && [ "${cpu:-100}" -le 40 ]
}
while read -r name which mode rest <&3; do
  for try in $(seq 1 40); do
    [ -s "out/$name.json" ] && break
    until ready; do sleep 20; done
    while [ -e "$lock" ]; do
      [ -n "$(find "$lock" -mmin +15 2>/dev/null)" ] && rm -f "$lock"
      sleep 5
    done
    echo "$name" > "$lock"
    # shellcheck disable=SC2086
    node run.mjs --host="out/build-$which/build-x64/Release/tailremote-http-test.exe" --web="out/src-$which/web" --out="out/$name.json" \
      --label="$name" --codec=auto --mode="$mode" --rounds=2 --seconds=16 --maxwait=100 --maxcpu=40 $rest < /dev/null 2>&1 | sed "s/^/[$name] /"
    rm -f "$lock"
    # 사용자가 PC를 써서 중간에 끊긴 회차는 버리고 다시 잰다.
    if [ -s "out/$name.json" ] && ! node -e 'const r = JSON.parse(require("fs").readFileSync(process.argv[1])).rounds; process.exit(r.length === 2 && r.every((x) => !x.userBack && x.sent >= 20) ? 0 : 1)' "out/$name.json"; then
      echo "[$name] 끊긴 회차라 다시 잰다"; rm -f "out/$name.json" "out/$name.trace.bin"
    fi
    sleep 20
  done
done 3< "$1"
echo "묶음 끝"
