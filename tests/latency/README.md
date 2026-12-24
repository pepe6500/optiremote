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
| `--sweep=<ms>` | 호스트에서 접속 화면으로 가는 지연을 0과 이 값 사이에서 천천히 오르내린다. 모니터 한 주기(75Hz면 13.3)를 주면 한 PC에서 재도 두 화면의 주기가 묶이지 않는다. 인코딩처럼 한 주기보다 작은 차이를 견줄 때 쓴다. `--relay`와 함께 쓴다 |
| `--hz=<Hz>` | 주 모니터의 주기가 이와 다르면 재지 않고 멈춘다 |
| `--maxcpu` | 시작 전 CPU 사용률이 이보다 높으면 기다린다(기본 40) |
| `--dda=DISPLAY2` | 호스트 모니터의 실제 합성 시각을 데스크톱 복제로 함께 잰다 |
| `--viewer=DISPLAY1 --viewerat=<x,y>` | 재는 동안만 접속 화면을 이 모니터에 전체 화면으로 띄우고 실제 합성 시각을 잰다 |
| `--inject=<파일>` | 접속 화면에 실험 코드를 끼운다 |

DDA를 켜면 GPU 부담이 늘어 인코딩이 느려진다. 기준값은 DDA 없이 잰다.

`batch.sh`는 여러 조건을 차례로 돌린다. `encbench/`는 Media Foundation과 NVENC 직접 호출을 같은 그림으로 비교한다. 창도 입력도 없다.

```sh
powershell -File encbench/build.ps1 -Source <소스> -Build <build.ps1의 Cache> -Out out/encbench
out/encbench/encbench.exe enc=product pattern=scroll              # 시간. enc=mf와 번갈아 여러 번 잰다
out/encbench/encbench.exe enc=product interval=200-400 frames=90 skip=40   # 드문드문 보낼 때
py encbench/quality.py out/encbench/encbench.exe out/q configs="mf;product"  # PSNR/SSIM. ffmpeg가 필요하다
```

`enc=product`는 제품의 직접 호출 인코더, `enc=nv`는 설정을 바꿔 보는 시험 코드다. 인자는 `encbench.cpp` 위쪽에 적혀 있다.
같은 설정도 GPU 클럭에 따라 네 배까지 달라진다. 인코더가 할 일이 줄면 드라이버가 클럭도 낮추므로 시간만 보고 비교하지 않는다.
`gpu=1 load=product bg=4`로 클럭과 전력을 함께 적고, 시작 전 값이 이미 높으면(P8이 아니면) 다른 프로그램이 클럭을 잡고 있는 것이니 버린다.
`input=1`은 원격 입력이 있을 때처럼 제품의 클럭 유지(`GpuBoost`)를 켠다.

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

`--codec=h265|h264`, `--mode`, `--relay`, `--jitter`, `--loss`, `--sweep`, `--rounds`, `--seconds`, `--maxcpu`는 위와 같다. `--at=<x,y,너비,높이>`는 보는 창의 자리다.
시험 창의 막대와 움직이는 무늬(왼쪽 위 1000x650쯤)를 가리지 않게 둔다. `--lock=<파일>`을 주면 그 파일이 있는 동안 기다리고 재는 동안 만들어 둔다.

한 PC에서 재면 호스트의 캡처와 접속기의 표시가 같은 모니터 주기에 묶여, 접속기가 표시를 기다리는 시간이 늘 같은 값으로 나온다.
크롬과 견줄 때는 양쪽 모두 `--relay=2 --sweep=13.3`을 준다. `analyze_viewer.py`는 도착 시점이 한 주기에 고르게 퍼졌는지(쏠림),
두 쪽의 끝점이 실제 화면 주기에 맞는지 함께 적고, 넣은 지연이나 호스트 빌드가 서로 다르면 견주지 않는다.
CPU 사용률이 40%를 넘은 회차는 뺀다.

두 쪽이 스스로 알려 주는 표시 시각은 한 주기 어긋나 있다. DXGI의 시각은 화면에 실제로 나오는 주기이고, 크롬의 `expectedDisplayTime`은
그 한 주기 앞, 데스크톱이 합성되는 때다. 같은 자로 견주려면 보는 창을 다른 모니터에 전체 화면으로 띄우고 그 모니터의 합성 시각을 함께 잰다.

```sh
node run-viewer.mjs ... --relay=2 --sweep=13.3 --dda=DISPLAY2 --fps=75 --at=<그 모니터의 x,y,너비,높이>
node run.mjs ... --relay=2 --sweep=13.3 --viewer=DISPLAY2 --viewerat=<그 모니터의 x,y(배율로 나눈 값)>
```

접속기의 `composed` 개수도 본다. 0이면 우리 버퍼가 바로 화면에 나온 것(오버레이)이고, 아니면 데스크톱 합성을 거쳐 한 주기가 더 붙은 것이다.
같은 PC라도 그때 떠 있는 다른 창에 따라 달라지므로 두 상태의 값을 섞지 않는다. 합성 상태로 주 모니터에 띄우면 접속기의 표시가
호스트의 캡처를 깨워 정지 화면 시험도 움직이는 것처럼 되므로, 정지 화면은 다른 모니터에 띄워 잰다.

`displaybench.exe`는 네트워크 없이 디코딩과 표시만 잰다. `hooktest.exe`는 직접 만든 키로 단축키 훅을 시험한다.

## 한계

- 표시 시각은 브라우저가 알려 주는 예상 표시 시각(`expectedDisplayTime`)이다. 모니터에서 빛이 나오는 시각은 잴 수 없다.
- 키 이벤트는 CDP로 넣으므로 접속하는 PC의 키보드, 드라이버, 운영체제가 쓰는 시간은 빠진다.
- 호스트와 접속기가 CPU와 GPU 하나를 나눠 쓴다.
