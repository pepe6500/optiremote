# OptiRemote: 비밀번호가 하는 일

- 비밀번호는 저장하지 않습니다. 무작위 솔트를 넣은 PBKDF2-HMAC-SHA256(60만 회) 결과만 설정 파일에 남습니다.
- 맞게 입력한 기기에는 256비트 로그인 쿠키를 줍니다. 그 기기의 Tailscale 주소에서만 통하고, 12시간 쓰지 않거나 7일이 지나거나 호스트를 다시 시작하면 끝납니다.
- 1분에 5번 틀리면 그 기기는 최대 1분 동안 시도할 수 없습니다.
- 비밀번호를 바꾸거나 지우면 접속 중인 화면을 모두 끊습니다. 바꾸는 일은 그 컴퓨터에서만 할 수 있습니다.
- 비밀번호 없이 응답하는 호출은 세 가지입니다. 기기 찾기(`/api/device`: 컴퓨터 이름, 종류, LAN 주소), 누가 조종 중인지 확인(`/api/control-state`), 절전 해제 중계(`/api/wake`). 화면, 입력, 클립보드, 파일에는 닿지 않습니다.
- 막지 못하는 것: 그 컴퓨터에 이미 로그인한 사람, 비밀번호를 아는 사람, 접속해 둔 채 자리를 비운 기기.

# OptiRemote: 인터넷 주소로 접속할 때 (Windows)

기본은 꺼져 있고, 12자 이상의 원격 비밀번호를 확인해야 켤 수 있습니다. 켜면 공유기를 거쳐 이 PC의 HTTPS 서버가 인터넷에 열립니다. 영상은 중계 서버 없이 이 PC에서 바로 갑니다.

- 6글자 접속 코드와 그 쿠키는 통하지 않습니다. 원격 비밀번호로만 로그인합니다.
- 로그인 전에는 로그인 화면을 이루는 파일과 로그인 요청에만 응답합니다. 컴퓨터 이름, 버전, 기기 찾기, 절전 해제는 알려 주지 않습니다. 비밀번호와 이 기능의 설정은 로그인한 뒤에도 이 주소로는 바꿀 수 없습니다. 이 판정은 `windows/host/internet/InternetGate.cpp`의 `Gate::judge` 한 곳에서 합니다.
- `Host`가 정한 주소와 정확히 같아야 하고, 무언가를 바꾸는 요청은 `Origin`도 같아야 합니다. `X-Forwarded-For`나 Tailscale 헤더는 보지 않습니다.
- 틀린 비밀번호는 한 주소에서 1분에 5번, 10분에 10번까지, 모든 주소를 합쳐 10분에 30번까지입니다. 합친 제한은 최근 7일 안에 로그인한 주소, 이미 로그인한 접속, Tailscale과 LAN에는 걸리지 않습니다.
- 로그인 쿠키는 이 주소로만 통하고 `HttpOnly`, `Secure`, `SameSite=Strict`입니다. 휴대폰은 주소가 자주 바뀌므로 IP 주소에 묶지 않습니다. 12시간 쓰지 않거나 7일이 지나거나 호스트를 다시 시작하거나 비밀번호를 바꾸면 끝납니다.
- 암호화는 윈도우의 TLS(Schannel) 1.2와 1.3만 씁니다. 헤더 16KB, 로그인 전 본문 4KB, 협상과 헤더 각각 10초, 동시 연결 전체 96개와 주소마다 24개로 제한합니다.
- 인증서의 개인 키와 Let's Encrypt 계정 키는 윈도우 키 저장소에서 만들고 꺼낼 수 없게 합니다. DNS 토큰은 호스트가 도는 계정만 풀 수 있게 암호화(DPAPI)해 설정 파일에 둡니다. 창에는 토큰이 있는지만 알려 줍니다.
- 방화벽 규칙은 켰을 때만 만들고 끄면 지웁니다.
- 접속하는 곳: 고른 DNS 제공자(DuckDNS 또는 Cloudflare), Let's Encrypt, 주소를 확인할 DNS 서버. 발급한 인증서의 도메인 이름은 누구나 볼 수 있는 [공개 기록](https://certificate.transparency.dev/)에 남으므로, 주소를 숨기는 것은 보호가 되지 않습니다.
- 막지 못하는 것: 비밀번호를 아는 사람, 로그인한 기기를 훔친 사람, 윈도우 TLS나 이 HTTP 서버에서 아직 알려지지 않은 취약점, 회선을 꽉 채우는 공격.

# OptiRemote: 업데이트를 확인하는 방법 (Windows)

윈도우 호스트와 접속 프로그램은 새 버전을 찾으려고 `https://github.com/pepe6500/optiremote/releases/latest/download/`에 접속합니다. 호스트는 켠 직후와 6시간마다, 그리고 누군가 접속할 때 마지막 확인에서 30분이 지났으면 확인합니다. 접속 프로그램은 접속 창이 떠 있을 때 확인합니다. 깃허브에는 다른 다운로드와 마찬가지로 IP 주소와 프로그램 이름(`OptiRemote-Updater`)이 보입니다. 그 밖의 정보는 보내지 않습니다. 리눅스와 맥 호스트는 확인하지 않습니다.

1. `update.json`과 `update.json.sig`를 받아, 받은 바이트 그대로 서명(ECDSA P-256, SHA-256)을 확인합니다. 공개 키는 프로그램 안에 있습니다. 서명이 맞기 전에는 내용을 읽지 않습니다.
2. 지금보다 높은 버전만 받아들입니다.
3. 파일 주소는 이 저장소의 `releases/download/` 아래여야 합니다. HTTPS만 쓰고, HTTP로 넘기는 응답은 따라가지 않습니다.
4. 크기와 SHA-256이 서명된 값과 같아야 합니다. 확인한 파일은 설치가 끝날 때까지 열어 두어 다른 프로그램이 바꾸지 못하게 합니다.
5. 하나라도 어긋나면 아무것도 바꾸지 않고 알립니다.

- 호스트가 SYSTEM이나 관리자 권한으로 돌 때는 SYSTEM과 관리자만 쓸 수 있는 폴더에 받아서 실행합니다. 설치 파일도 같은 조건의 폴더에 압축을 풉니다.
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
