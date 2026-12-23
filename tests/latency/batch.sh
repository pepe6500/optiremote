#!/bin/bash
# 기준값 묶음. 이미 있는 결과는 건너뛴다. 사용: bash batch.sh <목록 파일>
# 목록 한 줄: <이름> <base|cur> <run.mjs에 더 줄 인자...>
cd "$(dirname "$0")" || exit 1
while read -r name which rest; do
  case "$name" in ''|'#'*) continue;; esac
  [ -s "out/$name.json" ] && continue
  for try in 1 2 3; do
    # shellcheck disable=SC2086
    node run.mjs --host="out/build-$which/build-x64/Release/tailremote-http-test.exe" --web="out/src-$which/web" \
      --out="out/$name.json" --label="$name" --rounds=3 --seconds=16 --maxwait=3000 --maxcpu=40 $rest 2>&1 | sed "s/^/[$name] /"
    [ -s "out/$name.json" ] && break
    sleep 5
  done
done < "$1"
echo "묶음 끝"
