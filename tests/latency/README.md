# 지연 측정 도구

같은 PC 안에서 입력부터 표시까지의 시간을 단계별로 잰다. 모든 시각은 QPC 하나로 맞춘다.
제품 코드는 고치지 않는다. 호스트 쪽 시각은 `measure.patch`를 적용해 따로 만든 빌드에서만 나온다.

## 재는 길

1. 크롬의 접속 화면(`web/` 그대로)에 CDP로 F20 키 이벤트를 넣는다.
2. 데이터 채널로 호스트에 가고, 호스트가 `SendInput`으로 F20을 넣는다.
3. 앞에 있는 시험 창이 색 막대로 된 번호를 바꿔 그린다.
4. 호스트가 캡처, 인코딩, 전송하고 크롬이 표시한다. 크롬 쪽은 막대 10점만 읽어 그 번호가 든 프레임을 찾는다.
5. 호스트 기록과 브라우저의 `requestVideoFrameCallback` 값을 RTP 시각으로 잇는다.

F20은 보통 프로그램이 쓰지 않는 키라 잘못 가도 글자가 들어가지 않는다.

## 지키는 것

- 호스트는 `tailremote-http-test.exe`다. HTTP는 127.0.0.1에만 열고 설정, 방화벽, Tailscale을 건드리지 않는다.
  `measure.patch`가 WebRTC UDP 소켓도 127.0.0.1에만 묶는다(원래 제품은 모든 주소에 묶는다).
- 마지막 입력 후 45초가 지나야 시작하고 한 번에 18초를 넘기지 않는다.
- 키를 넣기 직전마다 앞 창을 확인한다. 앞 창, 마우스 위치, 다른 입력이 바뀌면 바로 멈춘다.
- 화면 그림과 입력 값은 저장하지 않는다. 클립보드 읽기와 쓰기는 막는다.
- 크롬은 임시 프로필로 띄우고 창을 모니터 밖에 둔다. 띄운 프로세스만 끝낸다.

## 쓰는 법

```sh
# 1. 잴 소스에 패치를 적용해 빌드한다. 빌드가 도는 동안에는 재지 않는다.
git archive <커밋> | tar -x -C out/src-cur
(cd out/src-cur && GIT_CEILING_DIRECTORIES="$PWD/.." git apply ../../measure.patch)
powershell -File out/src-cur/windows/build.ps1 -Architecture x64 -Version 2.4.0 -Cache out/build-cur -HttpTests
# 2. 시험 창과 중계기를 빌드한다.
dotnet build target -c Release -o out/target
# 3. 잰다.
node run.mjs --host=out/build-cur/build-x64/Release/tailremote-http-test.exe --web=out/src-cur/web --out=out/a.json
py analyze.py out/a.json
```

| 인자 | 뜻 |
|---|---|
| `--codec=auto\|H264\|H265` | 접속 화면의 코덱 설정 |
| `--mode=static\|motion` | static은 막대만 바뀐다. motion은 960x540 무늬가 매 vsync마다 움직인다 |
| `--relay=<ms>` | 127.0.0.1 중계기로 한쪽마다 이만큼 늦춘다(왕복은 두 배) |
| `--jitter=<ms>`, `--loss=<%>` | 중계기에 지연 흔들림(평균값)과 영상 쪽 패킷 손실을 더한다. `--relay`와 함께 쓴다 |
| `--rounds`, `--seconds` | 횟수와 한 번의 길이(최대 18초) |
| `--hz=<Hz>` | 주 모니터의 주기가 이와 다르면 재지 않고 멈춘다 |
| `--maxcpu` | 시작 전 CPU 사용률이 이보다 높으면 기다린다(기본 40) |
| `--dda=DISPLAY2` | 호스트 모니터의 실제 합성 시각을 데스크톱 복제로 함께 잰다 |
| `--viewer=DISPLAY1 --viewerat=<x,y>` | 재는 동안만 접속 화면을 이 모니터에 전체 화면으로 띄우고 실제 합성 시각을 잰다 |
| `--inject=<파일>` | 접속 화면에 실험 코드를 끼운다 |

DDA를 켜면 GPU 부담이 늘어 인코딩이 느려진다. 기준값은 DDA 없이 잰다.

`batch.sh`는 여러 조건을 차례로 돌린다. `encbench/`는 Media Foundation과 NVENC 직접 호출을 같은 그림으로 비교한다
(`nvEncodeAPI.h`는 FFmpeg/nv-codec-headers의 MIT 라이선스 파일이며 저장소에 넣지 않는다).

## 윈도우 전용 접속 프로그램

`run-viewer.mjs`는 크롬 대신 `viewer/`의 디코딩과 표시 코드를 쓰는 `viewerbench.exe`로 같은 시험을 한다.
시험 창, 호스트, F20, 안전 규칙은 같다. 호스트의 LAN 모드 서버를 127.0.0.1에 열고 6자리 코드로 로그인한다.
표시 시각은 DXGI가 알려 주는, 그 프레임이 나온 화면 주기의 시작이다. 보는 창은 주 모니터에 띄우고 캡처에서 뺀다.

```sh
powershell -File ../../windows/build.ps1 -Architecture x64 -Version 2.4.0 -Cache out/build-viewer -HttpTests -UnitTests
cmake -DOPTIREMOTE_VIEWER_BENCH=ON out/build-viewer/build-x64
cmake --build out/build-viewer/build-x64 --config Release --target viewerbench displaybench hooktest
node run-viewer.mjs --host=out/build-cur/build-x64/Release/tailremote-http-test.exe --web=out/src-cur/web \
  --viewer=out/build-viewer/build-x64/viewer/Release/viewerbench.exe --out=out/v.json
py analyze_viewer.py out/v.json out/a.json
```

`--codec=h265|h264`, `--mode`, `--rounds`, `--seconds`, `--maxcpu`는 위와 같다. `--at=<x,y,너비,높이>`는 보는 창의 자리다.
시험 창의 막대와 움직이는 무늬(왼쪽 위 1000x650쯤)를 가리지 않게 둔다. `--lock=<파일>`을 주면 그 파일이 있는 동안 기다리고 재는 동안 만들어 둔다.

`displaybench.exe`는 네트워크 없이 디코딩과 표시만 잰다. `hooktest.exe`는 직접 만든 키로 단축키 훅을 시험한다.

## 한계

- 표시 시각은 브라우저가 알려 주는 예상 표시 시각(`expectedDisplayTime`)이다. 모니터에서 빛이 나오는 시각은 잴 수 없다.
- 키 이벤트는 CDP로 넣으므로 접속하는 PC의 키보드, 드라이버, 운영체제가 쓰는 시간은 빠진다.
- 호스트와 접속기가 CPU와 GPU 하나를 나눠 쓴다.
