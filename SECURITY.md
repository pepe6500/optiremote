# OptiRemote: 비밀번호가 하는 일

- 비밀번호는 저장하지 않습니다. 무작위 솔트를 넣은 PBKDF2-HMAC-SHA256(60만 회) 결과만 설정 파일에 남습니다.
- 맞게 입력한 기기에는 256비트 로그인 쿠키를 줍니다. 그 기기의 Tailscale 주소에서만 통하고, 12시간 쓰지 않거나 7일이 지나거나 호스트를 다시 시작하면 끝납니다.
- 1분에 5번 틀리면 그 기기는 최대 1분 동안 시도할 수 없습니다.
- 비밀번호를 바꾸거나 지우면 접속 중인 화면을 모두 끊습니다. 바꾸는 일은 그 컴퓨터에서만 할 수 있습니다.
- 비밀번호 없이 응답하는 호출은 세 가지입니다. 기기 찾기(`/api/device`: 컴퓨터 이름, 종류, LAN 주소), 누가 조종 중인지 확인(`/api/control-state`), 절전 해제 중계(`/api/wake`). 화면, 입력, 클립보드, 파일에는 닿지 않습니다.
- 막지 못하는 것: 그 컴퓨터에 이미 로그인한 사람, 비밀번호를 아는 사람, 접속해 둔 채 자리를 비운 기기.

# OptiRemote: LAN 모드의 접속 코드와 기기 열쇠 (Windows)

- 6글자 접속 코드는 새 기기 하나를 더하는 데 한 번만 쓰입니다. 쓰이면 바로 새 코드로 바뀌고, 두 기기가 같은 코드를 동시에 내도 하나만 됩니다. 링크를 여는 것만으로는 쓰이지 않습니다. 화면에 실제로 보이는 페이지가 코드를 보내야 쓰입니다.
- 인증한 기기에는 256비트 열쇠를 줍니다. PC에는 열쇠의 SHA-256, 기기 이름, 처음과 마지막 접속 시각만 남습니다. 열쇠는 LAN 모드에서만 통하고 1년 동안 쓰지 않으면 끝납니다.
- 인증한 기기는 20대까지 기억하고, 넘치면 가장 오래 쓰지 않은 것부터 지웁니다. PC의 OptiRemote 창에서 기기를 지우면 그 기기의 접속이 바로 끊깁니다. 이 목록은 그 PC에서만 다룰 수 있습니다.
- 코드나 열쇠를 1분에 5번 틀리면 그 주소는 최대 1분 동안 시도할 수 없습니다.
- 0.5.1까지는 모든 기기가 코드 자체를 열쇠로 썼습니다. 업데이트하면 그 코드는 이미 인증한 기기를 새 열쇠로 옮기는 데만 쓰이고, 30일이 지나거나 코드를 재설정하거나 모든 기기를 지우거나 임시 공유가 시작되면 없어집니다.
- 임시 공유 중에는 접속 코드가 아예 없어 새 기기를 더할 수 없습니다. 손님의 권한으로는 기기 열쇠를 받을 수 없습니다.
- 막지 못하는 것: LAN 모드는 암호화하지 않는 HTTP라서, 같은 네트워크에서 통신을 엿보는 사람은 코드와 열쇠를 볼 수 있습니다. 믿을 수 있는 네트워크에서만 쓰세요. PC에서 자기 자신에게 LAN 모드로 로그인한 브라우저가 있으면 임시 공유의 손님이 그 열쇠를 꺼내 볼 수 있습니다. 그랬다면 기기 목록에서 지우세요.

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
