# OptiRemote

[TailRemote](https://github.com/LewisOrton/tailremote) v2.4.0을 고친 포크입니다. 공식 TailRemote가 아니며, 원작자 Lewis Orton이 보증하거나 관여하지 않습니다.

비밀번호를 더했습니다. Tailscale로 들어오는 기기는 비밀번호를 입력해야 화면을 볼 수 있습니다. 비밀번호를 정하기 전에는 아무도 접속할 수 없습니다.

화면 전송, 소리, 파일 전송 같은 나머지 기능은 모두 TailRemote가 만든 것입니다.

## 지원하는 컴퓨터

| 접속당하는 컴퓨터 | 상태 |
| :--- | :--- |
| Windows 10 / 11 (x64) | 지원 |
| Linux (Wayland) | 지원 |
| macOS | **지원하지 않음.** 비밀번호 확인을 넣지 않았습니다. 맥에는 비밀번호가 있는 다른 포크 [CokacRemote](https://github.com/kstost/cokactail)가 있습니다. |

접속하는 쪽은 Tailscale과 브라우저만 있으면 됩니다.

## 사용법

1. 두 기기에 [Tailscale](https://tailscale.com/download)을 설치하고 같은 계정으로 로그인합니다.
2. Tailscale 관리 화면의 [DNS](https://login.tailscale.com/admin/dns)에서 **MagicDNS**와 **HTTPS Certificates**를 켭니다.
3. 접속당할 컴퓨터에 OptiRemote를 설치하고, 터미널에서 비밀번호를 정합니다.

   ```powershell
   tailremote password
   ```

4. 다른 기기의 브라우저에서 `https://<컴퓨터 이름>.<tailnet>.ts.net:7443`을 열고 비밀번호를 입력합니다.

```sh
tailremote password           # 비밀번호를 정하거나 바꾸기 (접속 중이던 기기는 모두 끊깁니다)
tailremote password --clear   # 비밀번호 지우기 (다시 정할 때까지 접속 불가)
tailremote status             # 비밀번호가 정해졌는지, 주소가 무엇인지 확인
```

## 단축키 보내기

크롬이나 엣지로 접속해 위쪽 막대의 **전체 화면** 버튼을 누르면, 누른 단축키가 내 컴퓨터가 아니라 원격 컴퓨터에서 동작합니다. 창 상태에서는 브라우저와 내 컴퓨터가 일부 단축키를 먼저 가져갑니다.

| 원격 윈도우에 보낼 키 | 윈도우에서 접속할 때 | 맥에서 접속할 때 |
| :--- | :--- | :--- |
| `Alt+Tab`, `Alt+Esc`, `Alt+F4` | 그대로 | `Option`을 `Alt`로 누름 |
| `Ctrl+Esc`, `Ctrl+Shift+Esc`, `Ctrl+T` | 그대로 | `Control`로 누름 |
| `Win`, `Win+D`, `Win+E` | 그대로 | `Command`를 `Win`으로 누름 |
| `Win+Tab` | 그대로 | 보낼 수 없음 (맥이 `Command+Tab`을 먼저 씀) |
| `Ctrl+Alt+Del` | `Ctrl+Alt+End` | `Control+Option+End` |

- `Ctrl+Alt+Del`은 원격 컴퓨터에서 원격 잠금 해제를 켰을 때만 동작합니다.
- 전체 화면을 끝내려면 `Esc`를 길게 누릅니다. 짧게 누르면 원격 컴퓨터로 갑니다.
- `Alt+Space`는 크롬이 먼저 쓰기 때문에 보낼 수 없습니다.
- 사파리와 파이어폭스는 `Alt+Tab`과 `Win`을 보내지 못합니다.

전체 화면에서 키를 보내는 기능은 원본 TailRemote의 것입니다. OptiRemote는 F11이나 맥의 초록 버튼으로 화면을 채웠을 때도 이 버튼이 사라지지 않게 고쳤습니다.

## 빌드 (Windows)

이 저장소를 GitHub에서 포크한 뒤 **Actions → Build Windows (Unsigned) → Run workflow**를 실행하면 설치 파일이 만들어집니다. 직접 빌드하려면 CMake 3.24 이상과 Visual Studio 2022 Build Tools가 필요합니다.

```powershell
.\windows\build.ps1 -Architecture x64
```

서명하지 않은 파일이라 실행할 때 SmartScreen 경고가 나옵니다.

## 알아둘 점

- 자동 업데이트를 껐습니다. 공식 업데이트가 설치되면 비밀번호 기능이 사라지기 때문입니다. 새 버전은 이 저장소에서 직접 받아야 합니다.
- 설치 경로와 명령 이름은 아직 `TailRemote`, `tailremote`입니다. 공식 버전과 함께 설치할 수 없습니다.
- TailRemote의 전용 앱(iPad, Android, Steam)은 비밀번호 단계를 모르므로 브라우저로 접속하세요.
- LAN 모드(Direct Network)는 이 비밀번호를 묻지 않고, 원본 그대로 6자리 접속 코드를 씁니다. 원본은 Tailscale이 없으면 이 모드를 저절로 켜지만 OptiRemote는 직접 켜기 전에는 켜지 않습니다. 공식 버전을 쓰던 컴퓨터라면 `tailremote status`에 `Direct: enabled`가 나오는지 확인하고, 필요 없으면 `tailremote direct off`로 끄세요.

비밀번호를 어떻게 저장하고 확인하는지는 [SECURITY.md](SECURITY.md), 원본과 달라진 점은 [NOTICE.md](NOTICE.md)에 있습니다.

## 라이선스

[AGPL-3.0](LICENSE). 고쳐서 다른 사람이 접속하게 한다면 고친 소스를 볼 수 있게 해야 합니다. `web/brand.js`의 `SOURCE_URL`에 저장소 주소를 넣으면 접속 화면에 소스 코드 링크가 나타납니다.
