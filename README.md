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

접속하는 쪽은 Tailscale과 브라우저만 있으면 됩니다. 윈도우에서 접속할 때는 브라우저 대신 [접속 프로그램](#윈도우-접속-프로그램)을 쓸 수도 있습니다.

## 내려받기 (Windows x64)

[Releases](https://github.com/pepe6500/optiremote/releases)에서 받습니다. 이름의 `<버전>` 자리에는 `0.5.0` 같은 번호가 들어갑니다.

| 파일 | 어디에 쓰나 |
| :--- | :--- |
| `OptiRemote-<버전>-windows-x64-setup.exe` | **접속당하는** 컴퓨터에 설치합니다. |
| `OptiRemote-<버전>-windows-x64.zip` | 설치하지 않고 쓸 때 받습니다. 압축을 풀고 `TailRemote.exe`를 실행합니다. |
| `OptiRemoteViewer-<버전>-windows-x64.zip` | **접속하는** 컴퓨터에서 씁니다. 설치할 필요 없이 압축을 풀고 `OptiRemoteViewer.exe`를 실행합니다. |

윈도우 코드 서명 인증서로 서명한 파일이 아니라서 실행할 때 SmartScreen 경고가 나옵니다.

## 사용법

1. 두 기기에 [Tailscale](https://tailscale.com/download)을 설치하고 같은 계정으로 로그인합니다.
2. Tailscale 관리 화면의 [DNS](https://login.tailscale.com/admin/dns)에서 **MagicDNS**와 **HTTPS Certificates**를 켭니다.
3. 접속당할 컴퓨터에 `OptiRemote-<버전>-windows-x64-setup.exe`로 OptiRemote를 설치하고, 새로 연 터미널에서 비밀번호를 정합니다.

   ```powershell
   tailremote password
   ```

4. 다른 기기의 브라우저에서 `https://<컴퓨터 이름>.<tailnet>.ts.net:7443`을 열고 비밀번호를 입력합니다.

```sh
tailremote password           # 비밀번호를 정하거나 바꾸기 (접속 중이던 기기는 모두 끊깁니다)
tailremote password --clear   # 비밀번호 지우기 (다시 정할 때까지 접속 불가)
tailremote status             # 비밀번호가 정해졌는지, 주소가 무엇인지 확인
```

## 윈도우 접속 프로그램

`OptiRemoteViewer.exe`는 브라우저 없이 원격 화면을 보는 윈도우용 프로그램입니다. 아직 시험판입니다.

1. 접속당할 컴퓨터를 위의 1~3번까지 준비합니다. 접속하는 컴퓨터에도 Tailscale이 켜져 있어야 합니다.
2. `OptiRemoteViewer.exe`를 실행해 주소에 `<컴퓨터 이름>.<tailnet>.ts.net`을 넣고, 원격 비밀번호를 입력한 뒤 **접속**을 누릅니다.

접속에 성공한 컴퓨터는 최근 것부터 8대까지 **최근 접속** 목록에 남습니다. 다음에는 목록에서 두 번 누르거나, 골라서 `Enter`를 누르면 됩니다. 가장 최근 컴퓨터가 미리 골라져 있어서 프로그램을 켜고 `Enter`만 눌러도 됩니다. 지우려면 골라서 `Delete`나 **목록에서 지우기**를 누릅니다.

- 컴퓨터 이름, 주소, 마지막 접속 시각을 `%LOCALAPPDATA%\OptiRemote\viewer-hosts.json`에 저장합니다.
- 6자리 코드도 같은 파일에 저장해 다시 묻지 않습니다. 지금 윈도우 사용자만 풀 수 있게 암호화하고, 저장할 때와 같은 주소로만 보냅니다. 호스트에서 코드를 바꾸면 저장된 코드를 지우고 새 코드를 묻습니다.
- 원격 비밀번호는 저장하지 않습니다. 프로그램을 켤 때마다 입력해야 합니다.

| 키 | 하는 일 |
| :--- | :--- |
| `Ctrl+Alt+Shift+F` | 전체 화면을 켜고 끕니다. |
| `Ctrl+Alt+End` | 원격 컴퓨터에 `Ctrl+Alt+Del`을 보냅니다. 원격 컴퓨터에서 원격 잠금 해제를 켰을 때만 동작합니다. |

- 전체 화면에서는 `Alt+Tab`, `Win` 같은 단축키가 원격 컴퓨터로 갑니다. 나올 때는 `Ctrl+Alt+Shift+F`를 누릅니다.
- 소리, 클립보드와 파일 전송, 터치는 아직 없습니다. 필요하면 브라우저로 접속하세요.
- 서로 다른 실제 컴퓨터 두 대를 연결해서 쓰는 것은 아직 확인하지 못했습니다.

## 자동 업데이트 (Windows)

0.5.0부터 새 버전을 스스로 찾습니다. 그전 버전에는 이 기능이 없으므로 한 번은 직접 받아 설치해야 합니다.

- **OptiRemote(접속당하는 컴퓨터)**: 켠 직후와 6시간마다 확인하고, 새 버전이 있으면 창과 접속 화면에 알립니다. **직접 눌러야 설치합니다.** 설치하는 동안 접속이 끊기고, 비밀번호와 직접 연결, 접속 코드는 그대로 남습니다.
- 원격 잠금 해제를 꺼 두었다면 설치할 때 접속당하는 컴퓨터에 관리자 승인 창이 뜹니다. 그 컴퓨터 앞에 승인할 사람이 있을 때 누르세요.
- **OptiRemoteViewer(접속 프로그램)**: 접속 창이 떠 있는 동안 확인하고 받아 둡니다. 다음에 켤 때 새 버전으로 뜹니다. 원격 화면을 보는 동안에는 하지 않습니다. 프로그램이 있는 폴더에 쓸 수 없으면 새 버전이 있다는 것만 알립니다.
- 이 저장소의 업데이트 키로 서명된 새 버전만 설치합니다. 확인하는 순서는 [SECURITY.md](SECURITY.md)에 있습니다.

리눅스 호스트는 새 버전을 찾지 않습니다. 이 저장소에서 직접 받아야 합니다.

## 브라우저에서 단축키 보내기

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

이 저장소를 GitHub에서 포크한 뒤 **Actions → Build Windows (Unsigned) → Run workflow**를 실행하면 위의 세 파일이 만들어집니다. 직접 빌드하려면 CMake 3.24 이상과 Visual Studio 2022 Build Tools가 필요하고, 설치 파일과 zip까지 만들려면 PowerShell 7과 Python 3도 필요합니다.

```powershell
.\windows\build.ps1 -Architecture x64     # 실행 파일만
.\windows\release.ps1 -Architecture x64   # 빌드한 뒤 dist 폴더에 설치 파일과 zip 두 개
```

## 알아둘 점

- 업데이트는 이 저장소에서만 받습니다. 공식 TailRemote의 업데이트는 받지 않습니다. 설치하면 비밀번호 기능이 사라지기 때문입니다.
- 화면에 보이는 이름은 OptiRemote지만 설치 폴더, 실행 파일(`TailRemote.exe`), 명령(`tailremote`), 윈도우 서비스와 레지스트리 이름은 원본과 같은 `TailRemote`입니다. 원본의 변경을 받아 오기 쉽게 하려고 남겨 두었습니다. 그래서 공식 버전과 함께 설치할 수 없습니다.
- 버전 번호는 이 포크의 것입니다. 원본의 버전 번호와 비교할 수 없습니다.
- TailRemote의 전용 앱(iPad, Android, Steam)은 비밀번호 단계를 모르므로 브라우저로 접속하세요.
- LAN 모드(Direct Network)는 이 비밀번호를 묻지 않고, 원본 그대로 6자리 접속 코드를 씁니다. 코드는 창의 LAN / VPN 탭에서 직접 연결을 켜면 "접속 코드"로 바로 보입니다. 원본은 Tailscale이 없으면 이 모드를 저절로 켜지만 OptiRemote는 직접 켜기 전에는 켜지 않습니다. 공식 버전을 쓰던 컴퓨터라면 `tailremote status`에 `Direct: enabled`가 나오는지 확인하고, 필요 없으면 `tailremote direct off`로 끄세요.

비밀번호를 어떻게 저장하고 확인하는지는 [SECURITY.md](SECURITY.md), 원본과 달라진 점은 [NOTICE.md](NOTICE.md)에 있습니다.

## 라이선스

[AGPL-3.0](LICENSE). 고쳐서 다른 사람이 접속하게 한다면 고친 소스를 볼 수 있게 해야 합니다. `web/brand.js`의 `SOURCE_URL`에 저장소 주소를 넣으면 접속 화면에 소스 코드 링크가 나타납니다.
