#Requires -Version 5.1
#Requires -PSEdition Desktop
<#
.SYNOPSIS
OptiRemote 업데이트 서명 도구. 순서는 docs/RELEASING.md에 있습니다.
.EXAMPLE
.\scripts\sign-update.ps1 -Dist .\dist -Version 0.5.0 -Notes '바뀐 점'
update.json과 update.json.sig를 dist 폴더에 만들고 프로그램에 넣은 공개 키로 다시 확인합니다.
.EXAMPLE
.\scripts\sign-update.ps1 -Android .\dist\android-0.6.0\OptiRemote-0.6.0-android.apk -Notes '바뀐 점'
안드로이드 앱의 목록 android-update.json과 android-update.json.sig를 APK 옆에 만듭니다. 보통은 release-android.ps1이 부릅니다.
.EXAMPLE
.\scripts\sign-update.ps1 -NewKey
업데이트 키를 처음 한 번 만듭니다. 이미 있으면 멈춥니다.
.EXAMPLE
.\scripts\sign-update.ps1 -Backup E:\optiremote-keys.json
업데이트 키와 안드로이드 앱 서명 키를 함께 담아 암호로 잠근 백업을 만듭니다. 다른 PC에서는 -Restore로 되돌립니다.
#>
[CmdletBinding(DefaultParameterSetName='Sign')]
param(
    [Parameter(Mandatory,ParameterSetName='Sign')][string]$Dist,
    [Parameter(Mandatory,ParameterSetName='Sign')][string]$Version,
    [Parameter(Mandatory,ParameterSetName='Sign')][Parameter(Mandatory,ParameterSetName='Android')][string]$Notes,
    [Parameter(Mandatory,ParameterSetName='Android')][string]$Android,
    [Parameter(ParameterSetName='Android')][string]$BuildTools=(Join-Path $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA 'Android\Sdk' }) 'build-tools\36.1.0'),
    [Parameter(ParameterSetName='Android')][string]$Jdk=$(if ($env:JAVA_HOME) { $env:JAVA_HOME } else { Join-Path $env:ProgramFiles 'Android\Android Studio\jbr' }),
    [Parameter(Mandatory,ParameterSetName='NewKey')][switch]$NewKey,
    [Parameter(Mandatory,ParameterSetName='Backup')][string]$Backup,
    [Parameter(Mandatory,ParameterSetName='Restore')][string]$Restore
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version 2
Add-Type -AssemblyName System.Security, System.IO.Compression, System.IO.Compression.FileSystem

$downloads='https://github.com/pepe6500/optiremote/releases/download/'
$root=Split-Path $PSScriptRoot -Parent
$publicKeyFile=Join-Path $root 'windows\host\updater\UpdatePublicKey.inc'
$keyFolder=Join-Path $env:LOCALAPPDATA 'OptiRemote-signing'
$keyFile=Join-Path $keyFolder 'update-key.dpapi'
$shownKeyFile='%LOCALAPPDATA%\OptiRemote-signing\update-key.dpapi'
# build-android.ps1이 쓰는 앱 서명 키와, 지금까지 배포한 앱의 서명 인증서.
$androidStore=Join-Path $keyFolder 'android\optiremote-release.p12'
$androidSecret=Join-Path $keyFolder 'android\optiremote-release.password.dpapi'
$shownAndroidStore='%LOCALAPPDATA%\OptiRemote-signing\android\optiremote-release.p12'
$androidCertificateFile=Join-Path $root 'android\release-certificate.sha256'
$purpose=[Text.Encoding]::ASCII.GetBytes('OptiRemote update signing key')
$privateBlob=[Security.Cryptography.CngKeyBlobFormat]::EccPrivateBlob
$publicBlob=[Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob
$sha256=[Security.Cryptography.HashAlgorithmName]::SHA256
$iterations=600000

function Test-Same([byte[]]$A,[byte[]]$B) { [Convert]::ToBase64String($A) -ceq [Convert]::ToBase64String($B) }

# 개인 키 형식(BCRYPT_ECCKEY_BLOB): 앞 8바이트 머리, X, Y, 비밀 값. 공개 키는 X와 Y다.
function Get-PublicPart([byte[]]$Blob) { ,[byte[]]$Blob[8..71] }

function Read-EmbeddedKey {
    if (!(Test-Path -LiteralPath $publicKeyFile)) { throw "공개 키 파일이 없습니다: windows\host\updater\UpdatePublicKey.inc" }
    $found=[regex]::Matches([IO.File]::ReadAllText($publicKeyFile),'0x([0-9a-fA-F]{2})')
    if ($found.Count -ne 64) { throw '공개 키 파일이 64바이트가 아닙니다.' }
    ,[byte[]]@($found | ForEach-Object { [Convert]::ToByte($_.Groups[1].Value,16) })
}

function Read-PrivateKey {
    if (!(Test-Path -LiteralPath $keyFile)) { throw "서명 키가 없습니다: $shownKeyFile. 백업이 있으면 -Restore로 되돌리세요." }
    ,[Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($keyFile),$purpose,'CurrentUser')
}

function Write-NewFile([string]$Path,[byte[]]$Data) {
    $file=[IO.File]::Open($Path,[IO.FileMode]::CreateNew) # 있으면 실패한다
    try { $file.Write($Data,0,$Data.Length) } finally { $file.Dispose() }
}

function New-KeyFolder {
    $me=[Security.Principal.WindowsIdentity]::GetCurrent().User
    $acl=New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true,$false)
    $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule($me,'FullControl','ContainerInherit, ObjectInherit','None','Allow')))
    [void][IO.Directory]::CreateDirectory($keyFolder,$acl)
    [IO.Directory]::SetAccessControl($keyFolder,$acl) # 폴더가 이미 있었을 때
}

function Save-PrivateKey([byte[]]$Blob) {
    New-KeyFolder
    Write-NewFile $keyFile ([Security.Cryptography.ProtectedData]::Protect($Blob,$purpose,'CurrentUser'))
}

function Read-AndroidCertificate { [IO.File]::ReadAllText($androidCertificateFile).Trim() }

# 암호로 열리고, 지금까지 배포한 앱에 서명한 그 키인지 본다. 다른 키로는 이미 설치된 앱을 업데이트할 수 없다.
function Assert-AndroidKey([byte[]]$Store,[string]$Password) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try { $certificate=New-Object Security.Cryptography.X509Certificates.X509Certificate2($Store,$Password,'EphemeralKeySet') }
    catch { throw '안드로이드 서명 키가 저장된 암호로 열리지 않습니다.' }
    try {
        if (!$certificate.HasPrivateKey) { throw '안드로이드 서명 키 파일에 개인 키가 없습니다.' }
        $print=([BitConverter]::ToString($sha.ComputeHash($certificate.RawData)) -replace '-','').ToLowerInvariant()
    } finally { $certificate.Dispose(); $sha.Dispose() }
    if ($print -cne (Read-AndroidCertificate)) { throw '이 안드로이드 서명 키는 지금까지 배포한 앱에 쓴 키가 아닙니다.' }
}

# 이 PC에 있는 안드로이드 키. 없으면 $null이다. 암호는 build-android.ps1이 DPAPI로 잠가 둔 ASCII 글자다.
function Read-AndroidKey {
    if (!(Test-AndroidKey)) { return $null }
    $store=[IO.File]::ReadAllBytes($androidStore)
    $password=[Text.Encoding]::ASCII.GetString([Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($androidSecret),$null,'CurrentUser'))
    Assert-AndroidKey $store $password
    @{ store=[Convert]::ToBase64String($store); password=$password }
}

function Test-AndroidKey {
    $has=@($androidStore,$androidSecret | Where-Object { Test-Path -LiteralPath $_ })
    if ($has.Count -eq 1) { throw "안드로이드 서명 키의 두 파일 중 하나만 있습니다: $shownAndroidStore" }
    $has.Count -eq 2
}

function Save-AndroidKey([byte[]]$Store,[string]$Password) {
    New-KeyFolder
    [void][IO.Directory]::CreateDirectory((Split-Path $androidStore -Parent))
    $locked=[Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::ASCII.GetBytes($Password),$null,'CurrentUser')
    Write-NewFile $androidStore $Store
    try { Write-NewFile $androidSecret $locked } catch { Remove-Item -LiteralPath $androidStore; throw }
}

function Assert-NoKey {
    if (Test-Path -LiteralPath $keyFile) { throw "서명 키가 이미 있습니다. 덮어쓰지 않습니다: $shownKeyFile" }
}

function Read-Password([switch]$Confirm) {
    $bytes=@()
    foreach ($prompt in @('백업 암호'; if ($Confirm) { '백업 암호 한 번 더' })) {
        $secure=Read-Host -Prompt $prompt -AsSecureString
        $pointer=[Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
        try { $bytes+=,[Text.Encoding]::UTF8.GetBytes([Runtime.InteropServices.Marshal]::PtrToStringBSTR($pointer)) }
        finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($pointer) }
    }
    if ($Confirm -and !(Test-Same $bytes[0] $bytes[1])) { throw '두 암호가 다릅니다.' }
    if ($Confirm -and $bytes[0].Length -lt 12) { throw '암호는 12자 이상으로 정해 주세요.' }
    ,[byte[]]$bytes[0]
}

function Get-BackupKeys([byte[]]$Password,[byte[]]$Salt,[int]$Rounds) {
    $derive=New-Object Security.Cryptography.Rfc2898DeriveBytes($Password,$Salt,$Rounds,$sha256)
    try { @{ Aes=$derive.GetBytes(32); Mac=$derive.GetBytes(32) } } finally { $derive.Dispose() }
}

function Get-BackupMac([byte[]]$Key,[byte[]]$Salt,[byte[]]$Iv,[byte[]]$Data) {
    $hmac=New-Object Security.Cryptography.HMACSHA256(,$Key)
    try { ,$hmac.ComputeHash([byte[]]($Salt+$Iv+$Data)) } finally { $hmac.Dispose() }
}

function Show-Key([byte[]]$Public) {
    $hash=[Security.Cryptography.SHA256]::Create()
    "공개 키 지문: " + ([BitConverter]::ToString($hash.ComputeHash($Public)) -replace '-','').Substring(0,16).ToLowerInvariant()
}

# 묶음 안의 실행 파일이 이 버전이고 이 공개 키를 갖고 있어야 한다. 아니면 다음 업데이트를 받을 수 없는 프로그램이 나간다.
function Assert-Program([string]$Zip,[string]$Program,[byte[]]$Public) {
    $latin=[Text.Encoding]::GetEncoding(28591)
    $folder=Join-Path ([IO.Path]::GetTempPath()) ('optiremote-sign-'+[guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($folder)
    $archive=[IO.Compression.ZipFile]::OpenRead($Zip)
    try {
        $entry=@($archive.Entries | Where-Object { $_.Name -ceq $Program })
        if ($entry.Count -ne 1) { throw "$(Split-Path $Zip -Leaf) 안에 $Program 이(가) 하나 있어야 합니다." }
        $copy=Join-Path $folder $Program
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry[0],$copy)
        Assert-Version $copy
        if ($latin.GetString([IO.File]::ReadAllBytes($copy)).IndexOf($latin.GetString($Public),[StringComparison]::Ordinal) -lt 0) {
            throw "$Program 에 이 저장소의 공개 키가 없습니다. 지금 소스로 다시 빌드한 파일이어야 합니다."
        }
    } finally {
        $archive.Dispose()
        Remove-Item -LiteralPath $folder -Recurse -Force
    }
}

# 목록을 쓰고 서명한 뒤, 프로그램이 갖고 있는 공개 키로 다시 확인한다.
function Write-SignedManifest([string]$Manifest,$Content,[byte[]]$Public) {
    $blob=Read-PrivateKey
    try {
        if (!(Test-Same (Get-PublicPart $blob) $Public)) { throw '이 PC의 서명 키가 프로그램에 넣은 공개 키와 짝이 아닙니다. 아무것도 만들지 않았습니다.' }
        [IO.File]::WriteAllText($Manifest,($Content | ConvertTo-Json -Depth 4))
        $signer=New-Object Security.Cryptography.ECDsaCng([Security.Cryptography.CngKey]::Import($blob,$privateBlob))
        [IO.File]::WriteAllBytes("$Manifest.sig",$signer.SignData([IO.File]::ReadAllBytes($Manifest),$sha256))
        $signer.Dispose()
    } finally { [Array]::Clear($blob,0,$blob.Length) }

    $header=[byte[]](0x45,0x43,0x53,0x31,32,0,0,0) # BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32
    $checker=New-Object Security.Cryptography.ECDsaCng([Security.Cryptography.CngKey]::Import([byte[]]($header+$Public),$publicBlob))
    if (!$checker.VerifyData([IO.File]::ReadAllBytes($Manifest),[IO.File]::ReadAllBytes("$Manifest.sig"),$sha256)) {
        Remove-Item -LiteralPath $Manifest,"$Manifest.sig"
        throw '만든 서명이 프로그램의 공개 키로 확인되지 않습니다. 만든 파일을 지웠습니다.'
    }
    $name=Split-Path $Manifest -Leaf
    "$name 과 $name.sig 를 만들고 프로그램의 공개 키로 확인했습니다."
    Show-Key $Public
}

function Assert-Notes {
    if (!$Notes.Trim() -or $Notes.Length -gt 1000) { throw '변경 내용은 1~1000자로 적어 주세요.' }
}

# APK에서 앱의 이름과 버전을 읽는다. 배포한 앱과 같은 키로 서명했고, 다음 업데이트를 받을 수 있는 배포 빌드여야 한다.
function Read-Apk([string]$Path,[byte[]]$Public) {
    $old=$env:JAVA_HOME
    $env:JAVA_HOME=$Jdk
    try {
        $badging=(& (Join-Path $BuildTools 'aapt2.exe') dump badging $Path) -join "`n"
        if ($LASTEXITCODE -ne 0) { throw 'APK를 읽지 못했습니다.' }
        $certificates=(& (Join-Path $BuildTools 'apksigner.bat') verify --min-sdk-version 26 --print-certs $Path) -join "`n"
        if ($LASTEXITCODE -ne 0) { throw 'APK의 서명이 맞지 않습니다.' }
    } finally { $env:JAVA_HOME=$old }

    $prints=@([regex]::Matches($certificates,'certificate SHA-256 digest: ([0-9a-f]{64})') | ForEach-Object { $_.Groups[1].Value })
    if ($prints.Count -ne 1 -or $prints[0] -cne (Read-AndroidCertificate)) { throw '지금까지 배포한 앱과 다른 키로 서명한 APK입니다. 이미 설치된 앱이 받지 않습니다.' }
    if ($badging -match '(?m)^application-debuggable') { throw '시험용(debug) APK입니다.' }
    if ($badging -notmatch "(?m)^package: name='io\.github\.pepe6500\.optiremote' versionCode='(\d+)' versionName='([\d.]+)'") { throw 'OptiRemote 앱이 아닙니다.' }
    $app=@{ code=[int]$Matches[1]; version=$Matches[2] }
    if ($badging -notmatch "(?m)^minSdkVersion:'(\d+)'") { throw 'APK에 minSdkVersion이 없습니다.' }
    $app.minSdk=[int]$Matches[1]
    $major,$minor,$patch=$app.version.Split('.') | ForEach-Object { [int]$_ }
    if ($app.code -ne $major*10000+$minor*100+$patch) { throw "versionCode $($app.code)이(가) 버전 $($app.version)과 맞지 않습니다." }

    $code=''
    $latin=[Text.Encoding]::GetEncoding(28591)
    $archive=[IO.Compression.ZipFile]::OpenRead($Path)
    try {
        foreach ($entry in $archive.Entries | Where-Object { $_.FullName -match '^classes\d*\.dex$' }) {
            $reader=New-Object IO.StreamReader($entry.Open(),$latin)
            try { $code+=$reader.ReadToEnd() } finally { $reader.Dispose() }
        }
    } finally { $archive.Dispose() }
    foreach ($text in (([BitConverter]::ToString($Public) -replace '-','').ToLowerInvariant()),$downloads) {
        if ($code.IndexOf($text,[StringComparison]::Ordinal) -lt 0) { throw '앱에 이 저장소의 공개 키나 업데이트 주소가 없습니다. 다음 업데이트를 받을 수 없는 앱입니다.' }
    }
    $app
}

function Assert-Version([string]$Path) {
    $info=(Get-Item -LiteralPath $Path).VersionInfo
    $actual='{0}.{1}.{2}' -f $info.FileMajorPart,$info.FileMinorPart,$info.FileBuildPart
    if ($actual -ne $Version) { throw "$(Split-Path $Path -Leaf)의 버전이 $Version 이(가) 아니라 $actual 입니다." }
}

switch ($PSCmdlet.ParameterSetName) {
    'NewKey' {
        Assert-NoKey
        if (Test-Path -LiteralPath $publicKeyFile) {
            throw '프로그램에 넣은 공개 키가 이미 있습니다. 새 키로 바꾸면 이미 설치된 프로그램은 업데이트를 받지 못합니다. 백업이 있으면 -Restore로 되돌리세요.'
        }
        $settings=New-Object Security.Cryptography.CngKeyCreationParameters
        $settings.ExportPolicy='AllowPlaintextExport'
        # 이름이 없는 키라서 윈도우 키 저장소에는 남지 않는다.
        $key=[Security.Cryptography.CngKey]::Create([Security.Cryptography.CngAlgorithm]::ECDsaP256,[NullString]::Value,$settings)
        $blob=$key.Export($privateBlob)
        try {
            Save-PrivateKey $blob
            $public=Get-PublicPart $blob
        } finally { [Array]::Clear($blob,0,$blob.Length); $key.Dispose() }
        $lines=for ($i=0; $i -lt 64; $i+=16) { (($public[$i..($i+15)] | ForEach-Object { '0x{0:x2},' -f $_ }) -join ' ') }
        [IO.File]::WriteAllText($publicKeyFile,"// The key that updates are signed for: X, then Y. Made by scripts/sign-update.ps1 -NewKey.`n"+($lines -join "`n")+"`n")
        "서명 키를 만들었습니다: $shownKeyFile"
        '공개 키를 windows\host\updater\UpdatePublicKey.inc에 적었습니다. 이 파일은 커밋하세요.'
        Show-Key $public
        '-Backup으로 백업을 만들어 다른 곳에 두세요. 키를 잃으면 이미 설치된 프로그램에 업데이트를 보낼 수 없습니다.'
    }
    'Backup' {
        $target=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Backup)
        if ($target.StartsWith($root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw '백업을 공개 저장소 폴더 안에 두지 마세요.' }
        if (Test-Path -LiteralPath $target) { throw '그 파일이 이미 있습니다. 덮어쓰지 않습니다.' }
        $update=Read-PrivateKey
        $androidKey=Read-AndroidKey
        $blob=[Text.Encoding]::UTF8.GetBytes((@{ update=[Convert]::ToBase64String($update); android=$androidKey } | ConvertTo-Json))
        [Array]::Clear($update,0,$update.Length)
        $aes=[Security.Cryptography.Aes]::Create()
        try {
            $salt=New-Object byte[] 16
            $random=[Security.Cryptography.RandomNumberGenerator]::Create()
            $random.GetBytes($salt)
            $keys=Get-BackupKeys (Read-Password -Confirm) $salt $iterations
            $aes.Key=$keys.Aes
            $data=$aes.CreateEncryptor().TransformFinalBlock($blob,0,$blob.Length)
            $content=[ordered]@{
                format='optiremote-keys-2'; iterations=$iterations
                salt=[Convert]::ToBase64String($salt); iv=[Convert]::ToBase64String($aes.IV); data=[Convert]::ToBase64String($data)
                mac=[Convert]::ToBase64String((Get-BackupMac $keys.Mac $salt $aes.IV $data))
            } | ConvertTo-Json
        } finally { [Array]::Clear($blob,0,$blob.Length); $aes.Dispose() }
        Write-NewFile $target ([Text.Encoding]::UTF8.GetBytes($content))
        if ($androidKey) { '업데이트 키와 안드로이드 앱 서명 키를 백업했습니다.' }
        else { "업데이트 키만 백업했습니다. 안드로이드 앱 서명 키는 이 PC에 없습니다: $shownAndroidStore" }
        '암호를 잊으면 되돌릴 수 없습니다. 파일과 암호는 따로 보관하세요.'
    }
    'Restore' {
        $needsUpdate=!(Test-Path -LiteralPath $keyFile)
        $needsAndroid=!(Test-AndroidKey)
        if (!$needsUpdate -and !$needsAndroid) { throw '두 서명 키가 모두 이미 있습니다. 덮어쓰지 않습니다.' }
        $content=Get-Content -LiteralPath $Restore -Raw | ConvertFrom-Json
        # 앞의 것은 업데이트 키만 담던 옛 백업이다.
        if ($content.format -cnotin 'optiremote-update-key-1','optiremote-keys-2') { throw 'OptiRemote 서명 키 백업이 아닙니다.' }
        $salt,$iv,$data=foreach ($part in 'salt','iv','data') { ,[Convert]::FromBase64String($content.$part) }
        $keys=Get-BackupKeys (Read-Password) $salt $content.iterations
        if (!(Test-Same (Get-BackupMac $keys.Mac $salt $iv $data) ([Convert]::FromBase64String($content.mac)))) { throw '암호가 다르거나 백업 파일이 손상됐습니다.' }
        $aes=[Security.Cryptography.Aes]::Create()
        $aes.Key=$keys.Aes; $aes.IV=$iv
        $blob=$aes.CreateDecryptor().TransformFinalBlock($data,0,$data.Length)
        $aes.Dispose()
        $androidKey=$null
        if ($content.format -ceq 'optiremote-keys-2') {
            $saved=[Text.Encoding]::UTF8.GetString($blob) | ConvertFrom-Json
            [Array]::Clear($blob,0,$blob.Length)
            $blob=[Convert]::FromBase64String($saved.update)
            $androidKey=$saved.android
        }
        if (!$needsUpdate -and !$androidKey) { [Array]::Clear($blob,0,$blob.Length); throw '업데이트 키는 이미 있고, 이 백업에는 안드로이드 앱 서명 키가 없습니다. 되돌릴 것이 없습니다.' }
        try {
            # 둘 다 확인한 다음에 쓴다.
            if (!(Test-Same (Get-PublicPart $blob) (Read-EmbeddedKey))) { throw '이 백업은 프로그램에 넣은 공개 키와 짝이 아닙니다.' }
            if ($androidKey) { $store=[Convert]::FromBase64String($androidKey.store); Assert-AndroidKey $store $androidKey.password }
            if ($needsUpdate) { Save-PrivateKey $blob; "업데이트 키를 되돌렸습니다: $shownKeyFile" }
            else { '업데이트 키는 이미 있어서 그대로 두었습니다.' }
            if (!$needsAndroid) { '안드로이드 앱 서명 키는 이미 있어서 그대로 두었습니다.' }
            elseif ($androidKey) { Save-AndroidKey $store $androidKey.password; "안드로이드 앱 서명 키를 되돌렸습니다: $shownAndroidStore" }
            else { '이 백업에는 안드로이드 앱 서명 키가 없습니다.' }
        } finally { [Array]::Clear($blob,0,$blob.Length) }
    }
    'Sign' {
        if ($Version -notmatch '^\d{1,5}\.\d{1,5}\.\d{1,5}$') { throw '버전은 0.5.0처럼 숫자 세 개로 적어 주세요.' }
        Assert-Notes
        $folder=(Resolve-Path -LiteralPath $Dist).Path
        $names=[ordered]@{
            'windows-x64-setup'="OptiRemote-$Version-windows-x64-setup.exe"
            'windows-x64'="OptiRemote-$Version-windows-x64.zip"
            'viewer-windows-x64'="OptiRemoteViewer-$Version-windows-x64.zip"
        }
        $public=Read-EmbeddedKey
        $files=[ordered]@{}
        foreach ($name in $names.Keys) {
            $path=Join-Path $folder $names[$name]
            if (!(Test-Path -LiteralPath $path)) { throw "배포 파일이 없습니다: $($names[$name])" }
            $files[$name]=[ordered]@{
                url="${downloads}v$Version/$($names[$name])"
                sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
                size=(Get-Item -LiteralPath $path).Length
            }
        }
        Assert-Version (Join-Path $folder $names['windows-x64-setup'])
        Assert-Program (Join-Path $folder $names['windows-x64']) 'TailRemote.exe' $public
        Assert-Program (Join-Path $folder $names['viewer-windows-x64']) 'OptiRemoteViewer.exe' $public

        Write-SignedManifest (Join-Path $folder 'update.json') ([ordered]@{ version=$Version; notes=$Notes.Trim(); files=$files }) $public
    }
    'Android' {
        Assert-Notes
        $path=(Resolve-Path -LiteralPath $Android).Path
        $public=Read-EmbeddedKey
        $app=Read-Apk $path $public
        $name="OptiRemote-$($app.version)-android.apk"
        if ((Split-Path $path -Leaf) -cne $name) { throw "파일 이름은 $name 이어야 합니다." }
        Write-SignedManifest (Join-Path (Split-Path $path -Parent) 'android-update.json') ([ordered]@{
            product='optiremote-android'; version=$app.version; versionCode=$app.code; minSdk=$app.minSdk
            size=(Get-Item -LiteralPath $path).Length
            sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
            url="${downloads}android-v$($app.version)/$name"
            notes=$Notes.Trim()
        }) $public
    }
}
