# 새 버전 내기

윈도우 프로그램과 안드로이드 앱은 따로 냅니다. 번호가 같을 필요는 없습니다.

## 윈도우

호스트와 접속 프로그램은 정식 릴리스 중 가장 최근 것의 `update.json`을 읽고, 우리 키로 서명된 것만 설치합니다. 개인 키가 있는 컴퓨터에서만 새 버전을 낼 수 있습니다.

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

## 안드로이드 앱

설치된 앱은 `android-latest` 릴리스의 `android-update.json`을 읽고, 윈도우와 같은 키로 서명된 것만 설치합니다. 앱 파일은 버전마다 `android-v<버전>` 릴리스에 있습니다. 앱의 릴리스는 모두 사전 공개(pre-release)입니다. 정식으로 올리면 윈도우 프로그램이 업데이트를 찾는 `releases/latest`를 차지합니다.

1. `android/app/build.gradle.kts`의 `versionName`과 `versionCode`를 올려 커밋하고 푸시합니다. 0.6.1은 601, 1.2.3은 10203입니다. **Build Android (Unsigned)**가 통과하는지 봅니다.
2. 시험하고 빌드해 서명합니다. `dist\android-0.6.1` 폴더에 APK와 서명한 목록이 생기고, 아직 올리지 않습니다.

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\release-android.ps1 -Notes '바뀐 점 한두 줄'
   ```

3. 그 APK를 휴대폰에 덮어 설치해 봅니다.
4. 올립니다. APK를 먼저 올려 받아지는지 확인하고, 그다음에 목록을 바꿉니다.

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\release-android.ps1 -Publish
   ```

"올린 것과 받은 것이 다릅니다"로 멈추면 깃허브 캐시일 때가 많습니다. 몇 분 뒤 같은 명령을 다시 실행하면 이어서 합니다.

잘못 낸 버전은 더 높은 번호로 고쳐 냅니다. 앱은 낮은 버전으로 돌아가지 않습니다. 고칠 때까지 더 퍼지지 않게 하려면 `android-latest` 릴리스의 두 파일을 지웁니다.

업데이트를 시험할 때는 debug 빌드에 시험용 키와 서버를 줍니다. 배포 빌드에는 이 값을 바꾸는 방법이 없습니다.

```powershell
.\android\gradlew.bat -p android assembleDebug -PupdateKey=<X와 Y를 이은 16진수> -PupdateDownloads=http://10.0.2.2:18080/releases/download/
```

## 키

키는 두 개이고, 하나라도 잃으면 이미 설치된 것에 업데이트를 보낼 방법이 없습니다. 둘 다 이 컴퓨터의 지금 윈도우 사용자만 풀 수 있어서, 윈도우를 다시 설치하면 파일이 남아 있어도 쓸 수 없습니다. 백업을 만들어 이 컴퓨터가 아닌 곳에 두세요.

| 키 | 자리 (`%LOCALAPPDATA%\OptiRemote-signing`) | 하는 일 |
| :--- | :--- | :--- |
| 업데이트 키 | `update-key.dpapi` | 윈도우와 안드로이드의 업데이트 목록에 서명합니다. |
| 안드로이드 앱 서명 키 | `android\` 안의 두 파일 | APK에 서명합니다. 휴대폰은 같은 키로 서명한 앱만 덮어 설치합니다. |

두 키를 한 파일에 담습니다. 암호는 실행한 뒤 물어봅니다. 되돌릴 때는 없는 키만 되살리고, 있는 키는 덮어쓰지 않습니다.

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\sign-update.ps1 -Backup E:\optiremote-keys.json
powershell -ExecutionPolicy Bypass -File .\scripts\sign-update.ps1 -Restore E:\optiremote-keys.json   # 다른 컴퓨터에서
```

- 업데이트 키의 공개 키는 `windows/host/updater/UpdatePublicKey.inc`에 있고, 앱도 빌드할 때 이 파일을 읽습니다. 바꾸면 이미 설치된 프로그램과 앱은 새 키로 서명한 버전을 받지 않습니다.
- 안드로이드 키의 인증서 지문은 `android/release-certificate.sha256`에 있습니다. 서명과 백업, 되돌리기는 키가 이 지문과 맞을 때만 됩니다.
