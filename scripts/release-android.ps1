#Requires -Version 5.1
#Requires -PSEdition Desktop
<#
.SYNOPSIS
안드로이드 앱의 새 버전을 만들고 올립니다. 순서는 docs/RELEASING.md에 있습니다.
.EXAMPLE
.\scripts\release-android.ps1 -Notes '바뀐 점 한두 줄'
시험하고 빌드해 서명한 APK와, 앱이 읽을 서명한 목록을 dist\android-<버전> 폴더에 만듭니다. 올리지는 않습니다.
.EXAMPLE
.\scripts\release-android.ps1 -Publish
만들어 둔 파일을 깃허브에 올리고, 휴대폰이 받을 주소에서 다시 받아 같은지 확인합니다.
#>
[CmdletBinding(DefaultParameterSetName='Make')]
param(
    [Parameter(Mandatory,ParameterSetName='Make')][string]$Notes,
    [Parameter(Mandatory,ParameterSetName='Publish')][switch]$Publish
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version 2
$repository='pepe6500/optiremote'
$listTag='android-latest' # 앱이 새 버전을 찾는 자리. 앱의 Release.kt에도 있다.
$root=Split-Path $PSScriptRoot -Parent

$version=[regex]::Match([IO.File]::ReadAllText((Join-Path $root 'android\app\build.gradle.kts')),'versionName = "([^"]+)"').Groups[1].Value
if (!$version) { throw 'android\app\build.gradle.kts에 versionName이 없습니다.' }
$folder=Join-Path $root "dist\android-$version"
$apk=Join-Path $folder "OptiRemote-$version-android.apk"
$list=Join-Path $folder 'android-update.json'

# stderr에 글을 써도 멈추지 않게 하고, 종료 코드로만 실패를 가린다.
function Invoke-Program([string]$Name,[scriptblock]$Command) {
    $ErrorActionPreference='Continue'
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$Name 실패 (종료 코드 $LASTEXITCODE)" }
}

function Test-Release([string]$Tag) {
    $ErrorActionPreference='Continue'
    [void](gh release view $Tag -R $repository --json tagName 2>&1)
    $LASTEXITCODE -eq 0
}

function Assert-Published([string]$Tag,[string]$File) {
    $copy=[IO.Path]::GetTempFileName()
    try {
        $client=New-Object Net.WebClient
        [Net.ServicePointManager]::SecurityProtocol='Tls12'
        try { $client.DownloadFile("https://github.com/$repository/releases/download/$Tag/$(Split-Path $File -Leaf)",$copy) } finally { $client.Dispose() }
        if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $File).Hash) { throw "$(Split-Path $File -Leaf): 올린 것과 받은 것이 다릅니다. 깃허브의 캐시일 수 있으니 몇 분 뒤 -Publish를 다시 실행하세요." }
    } finally { Remove-Item -LiteralPath $copy }
}

if (Invoke-Program 'git status' { git -C $root status --porcelain }) { throw '커밋하지 않은 변경이 있습니다. 올린 앱의 소스를 나중에 찾을 수 있게 먼저 커밋하세요.' }
$commit=Invoke-Program 'git rev-parse' { git -C $root rev-parse HEAD }

if (!$Publish) {
    & (Join-Path $PSScriptRoot 'build-android.ps1') -Output $apk
    & (Join-Path $PSScriptRoot 'sign-update.ps1') -Android $apk -Notes $Notes
    [IO.File]::WriteAllText((Join-Path $folder 'commit.txt'),$commit)
    "$folder 에 만들었습니다. 휴대폰에서 APK를 확인한 뒤 -Publish로 올리세요."
    return
}

foreach ($file in $apk,$list,"$list.sig",(Join-Path $folder 'commit.txt')) { if (!(Test-Path -LiteralPath $file)) { throw "없는 파일이 있습니다. -Notes로 먼저 만드세요: $file" } }
$release=[IO.File]::ReadAllText($list) | ConvertFrom-Json
$hash=(Get-FileHash -LiteralPath $apk -Algorithm SHA256).Hash.ToLowerInvariant()
if ($release.version -cne $version -or $release.sha256 -cne $hash) { throw '목록에 적힌 앱과 폴더의 APK가 다릅니다. -Notes로 다시 만드세요.' }
$built=[IO.File]::ReadAllText((Join-Path $folder 'commit.txt'))
if ($built -cne $commit) { throw "이 APK는 지금 커밋이 아니라 $built 에서 만들었습니다. -Notes로 다시 만드세요." }

# 앱 파일이 먼저다. 목록이 먼저 바뀌면 휴대폰이 아직 없는 파일을 받으러 간다.
# 앱의 릴리스는 모두 사전 공개로 둔다. releases/latest는 윈도우 프로그램이 업데이트를 찾는 자리다.
if (Test-Release "android-v$version") { "android-v$version 은(는) 이미 올라가 있습니다. 목록만 다시 올립니다." }
else {
    $body="$($release.notes)`n`n안드로이드 8.0 이상에서 씁니다. 0.6.0부터는 앱이 새 버전을 스스로 찾습니다. 처음 설치하는 방법은 README에 있습니다.`n`nSHA-256: ``$hash``"
    $text=[IO.Path]::GetTempFileName()
    try {
        [IO.File]::WriteAllText($text,$body)
        Invoke-Program 'gh release create' { gh release create "android-v$version" $apk -R $repository --target $commit --prerelease --latest=false --title "OptiRemote 안드로이드 앱 v$version" --notes-file $text }
    } finally { Remove-Item -LiteralPath $text }
}
Assert-Published "android-v$version" $apk

if (!(Test-Release $listTag)) {
    Invoke-Program 'gh release create' { gh release create $listTag -R $repository --target $commit --prerelease --latest=false --title '안드로이드 앱 업데이트 목록' --notes '설치된 안드로이드 앱이 새 버전을 찾을 때 읽는 파일입니다. 앱은 android-v로 시작하는 릴리스에서 받으세요.' }
}
Invoke-Program 'gh release upload' { gh release upload $listTag $list "$list.sig" -R $repository --clobber }
foreach ($file in $list,"$list.sig") { Assert-Published $listTag $file }
"$version 을(를) 올렸습니다. 휴대폰의 앱은 첫 화면을 열 때 여섯 시간에 한 번 확인합니다."
