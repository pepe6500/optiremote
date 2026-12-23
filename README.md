# KeyTail

[TailRemote](https://github.com/LewisOrton/tailremote) v2.4.0을 고친 포크입니다. 공식 TailRemote가 아니며, 원작자 Lewis Orton이 보증하거나 관여하지 않습니다.

두 가지를 더했습니다.

- **비밀번호.** Tailscale로 들어오는 기기는 비밀번호를 입력해야 화면을 볼 수 있습니다. 비밀번호를 정하기 전에는 아무도 접속할 수 없습니다.
- **단축키 패널.** `Ctrl+T`, `Alt+Tab`, `Win` 키처럼 브라우저나 내 컴퓨터가 가로채는 단축키를 버튼으로 보냅니다. 키보드가 없는 휴대폰에서도 됩니다.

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
3. 접속당할 컴퓨터에 KeyTail을 설치하고, 터미널에서 비밀번호를 정합니다.

   ```powershell
   tailremote password
   ```

4. 다른 기기의 브라우저에서 `https://<컴퓨터 이름>.<tailnet>.ts.net:7443`을 열고 비밀번호를 입력합니다.

```sh
tailremote password           # 비밀번호를 정하거나 바꾸기 (접속 중이던 기기는 모두 끊깁니다)
tailremote password --clear   # 비밀번호 지우기 (다시 정할 때까지 접속 불가)
tailremote status             # 비밀번호가 정해졌는지, 주소가 무엇인지 확인
```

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
- LAN 모드(Direct Network)는 이 비밀번호를 묻지 않고, 원본 그대로 6자리 접속 코드를 씁니다. 원본은 Tailscale이 없으면 이 모드를 저절로 켜지만 KeyTail은 직접 켜기 전에는 켜지 않습니다. 공식 버전을 쓰던 컴퓨터라면 `tailremote status`에 `Direct: enabled`가 나오는지 확인하고, 필요 없으면 `tailremote direct off`로 끄세요.

비밀번호를 어떻게 저장하고 확인하는지는 [SECURITY.md](SECURITY.md), 원본과 달라진 점은 [NOTICE.md](NOTICE.md)에 있습니다.

## 라이선스

[AGPL-3.0](LICENSE). 고쳐서 다른 사람이 접속하게 한다면 고친 소스를 볼 수 있게 해야 합니다. `web/brand.js`의 `SOURCE_URL`에 저장소 주소를 넣으면 접속 화면에 소스 코드 링크가 나타납니다.
