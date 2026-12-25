# OptiRemote: 비밀번호가 하는 일

- 비밀번호는 저장하지 않습니다. 무작위 솔트를 넣은 PBKDF2-HMAC-SHA256(60만 회) 결과만 설정 파일에 남습니다.
- 맞게 입력한 기기에는 256비트 로그인 쿠키를 줍니다. 그 기기의 Tailscale 주소에서만 통하고, 12시간 쓰지 않거나 7일이 지나거나 호스트를 다시 시작하면 끝납니다.
- 1분에 5번 틀리면 그 기기는 최대 1분 동안 시도할 수 없습니다.
- 비밀번호를 바꾸거나 지우면 접속 중인 화면을 모두 끊습니다. 바꾸는 일은 그 컴퓨터에서만 할 수 있습니다.
- 비밀번호 없이 응답하는 호출은 세 가지입니다. 기기 찾기(`/api/device`: 컴퓨터 이름, 종류, LAN 주소), 누가 조종 중인지 확인(`/api/control-state`), 절전 해제 중계(`/api/wake`). 화면, 입력, 클립보드, 파일에는 닿지 않습니다.
- 막지 못하는 것: 그 컴퓨터에 이미 로그인한 사람, 비밀번호를 아는 사람, 접속해 둔 채 자리를 비운 기기.

# OptiRemote: 인터넷 주소로 접속할 때 (Windows)

기본은 꺼져 있고, 12자 이상이고 추측하기 어려운 원격 비밀번호를 확인해야 켤 수 있습니다(흔한 말, 이름, 생일 같은 날짜, 연속된 글자, 반복이 대부분이거나 주소의 이름이 들어 있으면 거절). 켜면 공유기를 거쳐 이 PC의 HTTPS 서버가 인터넷에 열립니다. 영상은 중계 서버 없이 이 PC에서 바로 갑니다.

- 6글자 접속 코드와 그 쿠키는 통하지 않습니다. 원격 비밀번호로만 로그인합니다.
- 로그인 전에는 로그인 화면을 이루는 파일, 로그인 요청, 임시 공유의 손님이 쓰는 세 호출(`/api/share/request`, `/api/share/guest`, `/api/share/leave`)에만 응답합니다. 컴퓨터 이름, 버전, 기기 찾기, 절전 해제는 알려 주지 않습니다. 비밀번호와 이 기능의 설정은 로그인한 뒤에도 이 주소로는 바꿀 수 없습니다. 이 판정은 `windows/host/internet/InternetGate.cpp`의 `Gate::judge` 한 곳에서 하고, 열어 줄 것을 적은 목록에 없으면 모두 거절합니다. 프로그램에 있는 모든 경로를 돌며 목록과 비교하는 시험(`test_internet_guest`)이 있습니다.
- `Host`가 정한 주소와 정확히 같아야 하고, 무언가를 바꾸는 요청은 `Origin`도 같아야 합니다. `X-Forwarded-For`나 Tailscale 헤더는 보지 않습니다.
- 틀린 비밀번호는 한 주소에서 1분에 5번, 10분에 10번까지, 모든 주소를 합쳐 10분에 30번까지입니다. 30번을 넘으면 최근 10분에 틀린 적이 없는 주소만 한 번씩, 합쳐 150번까지 받습니다. 주소를 아무리 많이 써도 하루 21,600번(1년에 약 2^23번)이 끝입니다. 이미 로그인한 접속, Tailscale, LAN은 이 제한과 관계없습니다.
- 로그인에 성공한 기기에는 표시 쿠키(256비트 난수, 180일, 32대까지, 해시만 저장)를 줍니다. 이 표시로는 아무것도 할 수 없고 비밀번호가 똑같이 필요합니다. 시도 횟수를 주소가 아니라 그 기기 몫으로 셀 뿐이라, 남이 많이 틀려도 그 횟수 때문에 주인의 기기가 막히지는 않습니다. 그 몫에도 같은 1분 5번, 10분 10번 제한이 있습니다. 비밀번호나 도메인을 바꾸면 모두 없앱니다.
- 로그인 쿠키는 이 주소로만 통하고 `HttpOnly`, `Secure`, `SameSite=Strict`입니다. 휴대폰은 주소가 자주 바뀌므로 IP 주소에 묶지 않습니다. 12시간 쓰지 않거나 7일이 지나거나 호스트를 다시 시작하거나 비밀번호를 바꾸거나 창에서 **모두 로그아웃**을 누르면 끝나고, 그 로그인으로 열어 둔 화면도 닫힙니다. 화면이 열려 있는 동안은 쓰는 중으로 봅니다. 쿠키는 포트를 가리지 않으므로 이 도메인 이름은 OptiRemote에만 써야 합니다.
- 암호화는 윈도우의 TLS(Schannel) 1.2와 1.3만 씁니다. 1.2에서는 ECDHE와 AES-GCM만 받고, RSA 키 교환과 CBC는 받지 않습니다.
- 헤더 16KB와 64줄, 쿼리 64개, 로그인 전 본문 4KB, 협상과 헤더 각각 10초로 제한합니다. 동시 연결은 전체 96개, 주소마다 24개입니다. 로그인한 적 없는 연결은 합쳐 64개, 주소마다 12개까지이고, 30초나 요청 100개가 지나면 끊고, 자리가 차면 가장 오래된 것부터 끊습니다. 새 연결은 10초에 주소마다 40개, 로그인한 적 없는 주소를 합쳐 200개까지 받습니다. 조용하던 주소의 처음 8개는 200개를 넘어도 합쳐 2,000개가 될 때까지 받습니다. 최근 7일 안에 로그인해 쓴 주소는 따로 셉니다.
- 영상용 UDP 포트는 세션이 열려 있는 동안만 열립니다. 그동안에는 누구나 그 포트로 패킷을 보낼 수 있습니다. 세션마다 새로 만드는 ICE 비밀번호로 STUN 인증을 통과한 상대가 아니면 DTLS까지 가지 않고 버립니다. 한 번에 읽는 패킷 수를 제한해, 쏟아지는 패킷 때문에 영상 송신이 밀리지 않게 합니다.
- 인증서의 개인 키와 Let's Encrypt 계정 키는 윈도우 키 저장소에서 만들고 꺼낼 수 없게 합니다. DNS 토큰은 호스트가 도는 계정만 풀 수 있게 암호화(DPAPI)해 설정 파일에 둡니다. 창에는 토큰이 있는지만 알려 줍니다.
- 방화벽 규칙은 켰을 때만 만들고 끄면 지웁니다. 끄기만 하면 도메인, 암호화한 토큰, 인증서와 개인 키, 기기 표시는 다시 켤 때 쓰려고 남깁니다. 프로그램을 제거하거나 서비스(원격 잠금 해제)를 없애면 이것들과 윈도우에 넣은 중간 인증서를 지웁니다. 중간 인증서는 우리가 넣었다는 표시가 있는 것만 지웁니다. DNS 레코드는 남습니다.
- 접속하는 곳: 고른 DNS 제공자(DuckDNS 또는 Cloudflare), Let's Encrypt, 주소를 확인할 DNS 서버. 발급한 인증서의 도메인 이름은 누구나 볼 수 있는 [공개 기록](https://certificate.transparency.dev/)에 남으므로, 주소를 숨기는 것은 보호가 되지 않습니다.
- 막지 못하는 것: 비밀번호를 아는 사람, 로그인한 기기를 훔친 사람, 윈도우 TLS나 이 HTTP 서버에서 아직 알려지지 않은 취약점, 회선을 꽉 채우는 공격, 주소를 많이 동원해 새 접속을 막는 공격. 주소 수십 개로 새 연결을 쏟아부으면 로그인하기 전의 연결이 자리를 빼앗겨 로그인이 늦거나 실패할 수 있고, 10초에 2,000개(주소 250개쯤)를 넘기면 최근 7일 안에 로그인해 쓴 적이 없는 주소의 새 연결은 받지 못합니다. 전에 로그인한 기기도 그런 주소에서 오면 마찬가지입니다. 틀린 비밀번호를 주소 120개 넘게 나눠 보내면 로그인한 적 없는 기기의 로그인을 계속 막을 수 있습니다. 이미 접속한 화면은 끊지 않습니다. 공유기가 모든 접속을 주소 하나로 보여 주면 적은 주소로도 로그인한 적 없는 기기를 막거나 새 연결을 늦출 수 있습니다.

# OptiRemote: 임시 공유의 손님 (Windows)

- 손님은 숫자 12자리 코드(5분, 한 번)를 내고, PC 앞의 주인이 승인 창에서 **허용**을 눌러야 들어옵니다. 코드는 링크의 `#` 뒤에만 있어 서버나 메신저의 미리 보기로 보내지지 않습니다. 코드와 공유 상태는 메모리에만 있어 호스트를 다시 시작하면 끝납니다.
- 승인된 손님은 정해진 목록(`windows/host/share/GuestPolicy.h`)에 있는 것만 할 수 있습니다. 화면, 소리, 마우스와 키보드입니다. 파일, 클립보드, 설정, 해상도는 없습니다. 같은 브라우저에 주인의 로그인이 있어도 공유하는 동안에는 손님의 권한만 줍니다.
- 손님의 표는 256비트 난수이고 공유하는 동안만 통합니다. 인터넷 주소로 준 쿠키에는 `Secure`를 붙입니다. 표는 IP 주소에 묶지 않습니다.
- 틀린 코드는 한 주소에서 1분에 5번까지입니다. 집 안에서 온 것은 모두 합쳐 1분에 60번, 인터넷에서 온 것은 따로 세어 1분에 10,000번까지입니다. 인터넷 쪽의 합계를 크게 둔 것은 누군가 틀린 코드를 계속 넣어 진짜 손님을 막지 못하게 하려는 것입니다. 이 합계를 채우려면 1분마다 주소가 2,000개쯤 필요하고, 그동안에는 진짜 손님의 코드도 받지 못합니다. 끝까지 채워도 코드 하나가 사는 5분 동안 맞힐 확률은 천만 분의 1보다 작고, 맞혀도 주인이 허용해야 들어옵니다.
- 인터넷 주소에서 승인을 기다리는 손님은 낯선 연결과 똑같이 제한합니다. 승인된 손님의 연결은 공유하는 동안 낯선 연결로 세지 않고, 그 주소에서 오는 새 연결도 따로 셉니다. 영상은 같은 UDP 포트 네 개를 쓰고, 이 PC의 집 안 주소는 집 안에서 온 손님에게만 알려 줍니다.
- 손님이 PC의 마우스를 쥐고 있으므로, 공유하는 동안 이 PC의 설정 호출(원격 비밀번호, 인터넷 접속의 주소와 토큰, 모두 로그아웃, 직접 연결)은 창이 아니라 호스트가 거절합니다. 인터넷 접속이 꺼지거나 쓸 수 없게 되면 인터넷으로 온 손님도 바로 끊깁니다.
- 막지 못하는 것: 손님은 주인의 윈도우 사용자로 마우스와 키보드를 씁니다. 열려 있는 프로그램, 파일, 로그인된 사이트를 쓸 수 있고, 바꾸거나 설치한 것은 공유가 끝나도 남습니다. 이 PC의 브라우저가 이 PC의 인터넷 주소에 로그인해 있으면 그 로그인 쿠키를 꺼내 공유가 끝난 뒤에도 쓸 수 있습니다. 그랬다면 창에서 **모두 로그아웃**을 누르세요. 링크를 가로챈 사람이 먼저 요청하면 승인 창에는 그 사람이 적은 이름이 나옵니다.
- 서비스로 설치된 PC(원격 잠금 해제를 켠 PC)에서는 손님이 관리자 작업까지 할 수 있다고 보고 믿는 사람에게만 공유하세요. 관리자 권한 확인(UAC) 창은 손님에게 보이지 않지만, 작업 관리자처럼 묻지 않고 관리자 권한으로 열리는 프로그램이 있습니다. 그런 프로그램을 손님이 조종하지 못한다고 확인하지 않았습니다.
- 집 안 링크로 들어온 손님의 표(`tr_guest`)는 암호화하지 않은 HTTP로 오갑니다. 같은 네트워크에서 통신을 엿보는 사람은 그 표로 공유가 끝날 때까지 손님 행세를 할 수 있습니다.

# OptiRemote: LAN 모드의 접속 코드와 기기 열쇠 (Windows)

- 6글자 접속 코드는 새 기기 하나를 더하는 데 한 번만 쓰입니다. 쓰이면 바로 새 코드로 바뀌고, 두 기기가 같은 코드를 동시에 내도 하나만 됩니다. 링크를 여는 것만으로는 쓰이지 않습니다. 화면에 실제로 보이는 페이지가 코드를 보내야 쓰입니다.
- 인증한 기기에는 256비트 열쇠를 줍니다. PC에는 열쇠의 SHA-256, 기기 이름, 처음과 마지막 접속 시각만 남습니다. 열쇠는 LAN 모드에서만 통하고 1년 동안 쓰지 않으면 끝납니다.
- 인증한 기기는 20대까지 기억하고, 넘치면 가장 오래 쓰지 않은 것부터 지웁니다. PC의 OptiRemote 창에서 기기를 지우면 그 기기의 접속이 바로 끊깁니다. 이 목록은 그 PC에서만 다룰 수 있습니다.
- 코드나 열쇠를 1분에 5번 틀리면 그 주소는 최대 1분 동안 시도할 수 없습니다. 틀린 코드는 모든 주소를 합쳐 1분에 60번까지만 받고, 코드 하나에 300번 틀리면 새 코드로 바꿉니다. 주소를 많이 써도 시도할 수 있는 횟수는 늘지 않습니다. 이미 인증한 기기의 열쇠는 이 제한보다 먼저 확인하므로 남이 많이 틀려도 막히지 않습니다. 그동안 새 기기를 더하는 것은 기다려야 할 수 있습니다.
- LAN 모드의 동시 연결은 전체 96개, 주소마다 24개입니다. 한 주소가 연결을 붙잡고 있어도 다른 주소의 자리는 남습니다.
- 0.5.1까지는 모든 기기가 코드 자체를 열쇠로 썼습니다. 업데이트하면 그 코드는 이미 인증한 기기를 새 열쇠로 옮기는 데만 쓰이고(기기 목록에 한 번에 10대까지, 다른 기기를 밀어내지 않습니다. 자리가 없으면 열쇠 없이 그 코드로 계속 접속합니다), 30일이 지나거나 코드를 재설정하거나 모든 기기를 지우거나 임시 공유가 시작되면 없어집니다.
- 임시 공유 중에는 접속 코드가 아예 없어 새 기기를 더할 수 없습니다. 손님의 권한으로는 기기 열쇠를 받을 수 없습니다.
- 막지 못하는 것: LAN 모드는 암호화하지 않는 HTTP라서, 같은 네트워크에서 통신을 엿보는 사람은 코드와 열쇠, 임시 공유 손님의 표를 볼 수 있습니다. 믿을 수 있는 네트워크에서만 쓰세요. PC에서 자기 자신에게 LAN 모드로 로그인한 브라우저가 있으면 임시 공유의 손님이 그 열쇠를 꺼내 볼 수 있습니다. 그랬다면 기기 목록에서 지우세요.

# OptiRemote: 업데이트를 확인하는 방법 (Windows)

윈도우 호스트와 접속 프로그램은 새 버전을 찾으려고 `https://github.com/pepe6500/optiremote/releases/latest/download/`에 접속합니다. 호스트는 켠 직후와 6시간마다, 그리고 누군가 접속할 때 마지막 확인에서 30분이 지났으면 확인합니다. 접속 프로그램은 접속 창이 떠 있을 때 확인합니다. 깃허브에는 다른 다운로드와 마찬가지로 IP 주소와 프로그램 이름(`OptiRemote-Updater`)이 보입니다. 그 밖의 정보는 보내지 않습니다. 리눅스와 맥 호스트는 확인하지 않습니다.

1. `update.json`과 `update.json.sig`를 받아, 받은 바이트 그대로 서명(ECDSA P-256, SHA-256)을 확인합니다. 공개 키는 프로그램 안에 있습니다. 서명이 맞기 전에는 내용을 읽지 않습니다.
2. 지금보다 높은 버전만 받아들입니다.
3. 파일 주소는 이 저장소의 `releases/download/` 아래여야 합니다. HTTPS만 쓰고, HTTP로 넘기는 응답은 따라가지 않습니다.
4. 크기와 SHA-256이 서명된 값과 같아야 합니다. 확인한 파일은 설치가 끝날 때까지 열어 두어 다른 프로그램이 바꾸지 못하게 합니다.
5. 하나라도 어긋나면 아무것도 바꾸지 않고 알립니다.

- 호스트가 SYSTEM이나 관리자 권한으로 돌 때는 SYSTEM과 관리자만 쓸 수 있는 폴더에 받아서 실행합니다. 설치 파일도 같은 조건의 폴더에 압축을 풉니다.
- 접속 프로그램의 **관리자 권한으로 업데이트**는 누를 때만 윈도우 확인 창을 띄웁니다. 올라간 프로세스는 `--apply-update` 인자 하나만 받고 창 없이 자기 파일을 업데이트합니다. 경로, 주소, 버전, 받은 파일을 넘겨받지 않고 위의 확인을 처음부터 다시 하며, 결과는 종료 코드로만 돌려줍니다. 새 버전은 원래의 일반 권한 프로그램이 시작합니다. 일반 사용자가 exe나 그 폴더(상위 폴더 포함)를 바꿀 수 있는 곳, 네트워크·이동식 드라이브, 연결 폴더에서는 이 단추를 보이지 않습니다. 접속 프로그램의 DLL은 System32에서만 불러옵니다.
- 주소나 공개 키를 바꾸거나 검사를 끄는 설정, 명령, 환경 변수는 없습니다.
- 개인 키는 관리자의 컴퓨터에만 있습니다. 저장소, 깃허브 비밀값, CI에는 없습니다. 깃허브 계정이나 CI가 뚫려도 서명이 없는 파일은 설치되지 않습니다.
- 막지 못하는 것: 개인 키를 훔친 사람, 같은 윈도우 사용자로 이미 실행 중인 악성 프로그램, 새 버전이 나온 것을 숨기는 일. 처음에 직접 내려받는 파일은 이 방법으로 확인하지 않습니다.

아래는 원본 TailRemote의 보안 문서입니다. `updates.tailremote.com`에서 업데이트를 확인한다는 내용은 이 포크에 해당하지 않습니다. 취약점이 이 포크에서 더한 부분에 있다면 원작자가 아니라 이 저장소에 알려 주세요.

---

# Security Policy

## Security Model

TailRemote is designed around peer-to-peer, end-to-end encrypted remote access:

- **Tailscale mode (default)**: All signaling and media run directly over your private Tailscale WireGuard tailnet via Tailscale Serve HTTPS (`7443`) and WebRTC DTLS/SRTP, with no third-party relay servers and no TailRemote account.
- **Direct Mode (LAN / VPN)**: Serves the web UI, authentication, and signaling over plain HTTP (no built-in TLS) using a host-generated access token, per-IP rate limiting, and `HttpOnly`/`SameSite` session cookies, with WebRTC DTLS/SRTP for media and data. Because HTTP authentication and WebRTC signaling are unencrypted, an active or passive attacker on an untrusted LAN can intercept the access token or session cookie, or perform a man-in-the-middle attack on signaling SDP (including DTLS fingerprints). Use Direct Mode only on a trusted private LAN or inside an encrypted VPN/mesh tunnel, and never expose the Direct Mode port to the public internet or untrusted networks.
- **Privileged input (Remote Unlock)**: On macOS, uses a minimal local-only `SMAppService` LaunchDaemon that accepts input only from the authenticated local host process for the active console user. On Windows, runs via a `LocalSystem` Windows Service that launches the host in the active console session for Session 0, lock-screen capture, and SAS (`Ctrl+Alt+Del`) access, and requires a protected admin-only installation directory (such as the standard installer).

## Explicitly Out of Scope

The following are intentional design boundaries and are not treated as security vulnerabilities:

- **Tailnet peer trust**: In Tailscale mode, access control is delegated to Tailscale ACLs and node sharing. TailRemote is designed for unattended access and intentionally does not add per-session approval prompts or secondary account matching on top of Tailscale.
- **Direct Mode transport and short codes**: Direct Mode is for trusted LAN/VPN networks only (plain HTTP signaling with a 6-character code and per-source exponential backoff).
- **Authorized viewer actions**: Once a viewer is authorized to control the remote desktop, normal desktop actions (such as file uploads, clipboard sync, or triggering an official signed host update) are expected behavior, not privilege escalation.
- **Personal file transfers**: Files transferred between your own devices intentionally omit forced Mark-of-the-Web or quarantine attributes.
- **Update checks and unsigned test builds**: Periodic update checks contact `https://updates.tailremote.com/latest.json` (no analytics or user tracking). Self-built or unsigned development builds intentionally skip release signature pinning.
- **Unverified static/automated scans**: Reports must include a concrete, reproducible proof of concept against a running current release rather than unverified static-analysis or automated checklist output.

## Release Integrity & Privacy

- Official published releases on `github.com/LewisOrton/tailremote/releases` are built directly from public source on GitHub-hosted Actions runners and ship with SHA-256 checksums (`SHA256SUMS.txt`), GitHub build provenance attestations, and OS code signatures (Apple Developer ID signing and notarization on macOS; Authenticode EV on Windows when signing is configured; unsigned CI or fork builds are for testing only).
- TailRemote collects zero telemetry, analytics, or user data (aside from standard HTTPS requests to `https://updates.tailremote.com/latest.json` when checking for updates). All video, audio, and input stays peer-to-peer on your own network.

## Supported Versions

Security fixes are released for the latest version of TailRemote.

| Version | Supported |
| :--- | :--- |
| Latest release | Yes |
| Older releases | No (please update to the latest release) |

## Crash Dump & Diagnostic Privacy

- **Do not attach `.dmp` process/memory dumps or public cloud-drive dump links to public GitHub issues**, as memory dumps may contain private paths, clipboard contents, or session data.
- For public bug reports, share only redacted `tailremote status` output, `Copy for AI` diagnostics, or plain-text stack traces.
- If a raw crash dump is requested for investigation, send it privately to **`hello@lewiso.com`** (prefer minimal thread/stack minidumps over full memory dumps). Dumps are deleted immediately after investigation.

## Reporting a Vulnerability

**Please do not report security vulnerabilities through public GitHub issues.**

Instead, use **[GitHub Private Vulnerability Reporting (Security Advisories)](https://github.com/LewisOrton/tailremote/security/advisories/new)** to send a private report directly to Lewis Orton.

Please include:
- A clear description of the vulnerability and potential impact
- Steps to reproduce or a minimal proof of concept
- Affected platform (macOS, Windows, Linux / Omarchy, or Web viewer) and TailRemote version

I aim to acknowledge reports within 48 hours and coordinate a fix before public disclosure.

## Security Acknowledgments

Thanks to the following community members for responsibly reporting security improvements:

- **v2.3.0**: @ATTILA-KRB, @BenjaminJornet, @gavinmcfall, @imateusdev, @Laertees, @Liam-G, @sancri430-dev, @stilwellj1983, @sudoBrandino
