# 새 버전 내기 (Windows)

호스트와 접속 프로그램은 정식 릴리스 중 가장 최근 것의 `update.json`을 읽고, 우리 키로 서명된 것만 설치합니다. 개인 키가 있는 컴퓨터에서만 새 버전을 낼 수 있습니다.

## 순서

1. `windows/CMakeLists.txt`의 `TAILREMOTE_VERSION`을 올려 푸시하고, **Build Windows (Unsigned)**가 통과하는지 봅니다. 번호는 `0.5.1`처럼 숫자 세 개이고 전보다 높아야 합니다.
2. 그 실행에서 만든 파일 세 개를 빈 폴더에 받습니다.

   ```powershell
   gh run download <실행 번호> -R pepe6500/optiremote -n windows-x64-unsigned-packages -D .\dist\0.5.1
   ```

3. Windows PowerShell 5.1에서 서명합니다. `update.json`과 `update.json.sig`가 생깁니다.

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\sign-update.ps1 -Dist .\dist\0.5.1 -Version 0.5.1 -Notes '바뀐 점 한두 줄'
   ```

4. 다섯 파일을 **정식 릴리스로 한 번에** 올립니다. `--prerelease`를 붙이면 프로그램이 찾지 못합니다.

   ```powershell
   gh release create v0.5.1 -R pepe6500/optiremote --target <커밋> --title 'OptiRemote 0.5.1' --notes '바뀐 점' (Get-ChildItem .\dist\0.5.1 -File).FullName
   ```

올린 직후 몇 분 동안은 깃허브 캐시 때문에 `releases/latest`가 전 버전을 가리킬 수 있습니다. 프로그램이 "최신"이라고 하면 조금 뒤 다시 확인합니다.

서명한 뒤에는 파일을 바꾸지 않습니다. 바꿨다면 다시 서명합니다. 잘못 낸 버전은 더 높은 번호로 고쳐 냅니다. 프로그램은 낮은 버전으로 돌아가지 않습니다.

## 키

- 개인 키는 `%LOCALAPPDATA%\OptiRemote-signing\update-key.dpapi`에 있습니다. 이 컴퓨터의 지금 윈도우 사용자만 풀 수 있습니다. 윈도우를 다시 설치하면 이 파일로는 되살릴 수 없습니다.
- 키를 잃으면 이미 설치된 프로그램에 업데이트를 보낼 방법이 없습니다. 백업을 만들어 이 컴퓨터가 아닌 곳에 두세요. 암호는 실행한 뒤 물어봅니다.

  ```powershell
  powershell -ExecutionPolicy Bypass -File .\scripts\sign-update.ps1 -Backup E:\optiremote-update-key.json
  powershell -ExecutionPolicy Bypass -File .\scripts\sign-update.ps1 -Restore E:\optiremote-update-key.json   # 다른 컴퓨터에서
  ```

- 공개 키는 `windows/host/updater/UpdatePublicKey.inc`에 있습니다. 바꾸면 이미 설치된 프로그램은 새 키로 서명한 버전을 받지 않습니다.
