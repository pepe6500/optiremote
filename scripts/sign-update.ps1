#Requires -Version 5.1
#Requires -PSEdition Desktop
<#
.SYNOPSIS
OptiRemote 업데이트 서명 도구. 순서는 docs/RELEASING.md에 있습니다.
.EXAMPLE
.\scripts\sign-update.ps1 -Dist .\dist -Version 0.5.0 -Notes '바뀐 점'
update.json과 update.json.sig를 dist 폴더에 만들고 프로그램에 넣은 공개 키로 다시 확인합니다.
.EXAMPLE
.\scripts\sign-update.ps1 -NewKey
키를 처음 한 번 만듭니다. 이미 있으면 멈춥니다.
.EXAMPLE
.\scripts\sign-update.ps1 -Backup E:\optiremote-update-key.json
암호로 잠근 백업을 만듭니다. 다른 PC에서는 -Restore로 되돌립니다.
#>
[CmdletBinding(DefaultParameterSetName='Sign')]
param(
    [Parameter(Mandatory,ParameterSetName='Sign')][string]$Dist,
    [Parameter(Mandatory,ParameterSetName='Sign')][string]$Version,
    [Parameter(Mandatory,ParameterSetName='Sign')][string]$Notes,
    [Parameter(Mandatory,ParameterSetName='NewKey')][switch]$NewKey,
    [Parameter(Mandatory,ParameterSetName='Backup')][string]$Backup,
    [Parameter(Mandatory,ParameterSetName='Restore')][string]$Restore
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version 2
Add-Type -AssemblyName System.Security, System.IO.Compression, System.IO.Compression.FileSystem

$repository='pepe6500/optiremote'
$root=Split-Path $PSScriptRoot -Parent
$publicKeyFile=Join-Path $root 'windows\host\updater\UpdatePublicKey.inc'
$keyFolder=Join-Path $env:LOCALAPPDATA 'OptiRemote-signing'
$keyFile=Join-Path $keyFolder 'update-key.dpapi'
$shownKeyFile='%LOCALAPPDATA%\OptiRemote-signing\update-key.dpapi'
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

function Save-PrivateKey([byte[]]$Blob) {
    $me=[Security.Principal.WindowsIdentity]::GetCurrent().User
    $acl=New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true,$false)
    $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule($me,'FullControl','ContainerInherit, ObjectInherit','None','Allow')))
    [void][IO.Directory]::CreateDirectory($keyFolder,$acl)
    [IO.Directory]::SetAccessControl($keyFolder,$acl) # 폴더가 이미 있었을 때
    $locked=[Security.Cryptography.ProtectedData]::Protect($Blob,$purpose,'CurrentUser')
    $file=[IO.File]::Open($keyFile,[IO.FileMode]::CreateNew) # 있으면 실패한다
    try { $file.Write($locked,0,$locked.Length) } finally { $file.Dispose() }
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
        $blob=Read-PrivateKey
        $aes=[Security.Cryptography.Aes]::Create()
        try {
            $salt=New-Object byte[] 16
            $random=[Security.Cryptography.RandomNumberGenerator]::Create()
            $random.GetBytes($salt)
            $keys=Get-BackupKeys (Read-Password -Confirm) $salt $iterations
            $aes.Key=$keys.Aes
            $data=$aes.CreateEncryptor().TransformFinalBlock($blob,0,$blob.Length)
            $content=[ordered]@{
                format='optiremote-update-key-1'; iterations=$iterations
                salt=[Convert]::ToBase64String($salt); iv=[Convert]::ToBase64String($aes.IV); data=[Convert]::ToBase64String($data)
                mac=[Convert]::ToBase64String((Get-BackupMac $keys.Mac $salt $aes.IV $data))
            } | ConvertTo-Json
        } finally { [Array]::Clear($blob,0,$blob.Length); $aes.Dispose() }
        $file=New-Object IO.StreamWriter([IO.File]::Open($target,[IO.FileMode]::CreateNew))
        try { $file.Write($content) } finally { $file.Dispose() }
        '백업을 만들었습니다. 암호를 잊으면 되돌릴 수 없습니다. 파일과 암호는 따로 보관하세요.'
    }
    'Restore' {
        Assert-NoKey
        $content=Get-Content -LiteralPath $Restore -Raw | ConvertFrom-Json
        if ($content.format -cne 'optiremote-update-key-1') { throw 'OptiRemote 서명 키 백업이 아닙니다.' }
        $salt,$iv,$data=foreach ($part in 'salt','iv','data') { ,[Convert]::FromBase64String($content.$part) }
        $keys=Get-BackupKeys (Read-Password) $salt $content.iterations
        if (!(Test-Same (Get-BackupMac $keys.Mac $salt $iv $data) ([Convert]::FromBase64String($content.mac)))) { throw '암호가 다르거나 백업 파일이 손상됐습니다.' }
        $aes=[Security.Cryptography.Aes]::Create()
        $aes.Key=$keys.Aes; $aes.IV=$iv
        $blob=$aes.CreateDecryptor().TransformFinalBlock($data,0,$data.Length)
        try {
            if (!(Test-Same (Get-PublicPart $blob) (Read-EmbeddedKey))) { throw '이 백업은 프로그램에 넣은 공개 키와 짝이 아닙니다.' }
            Save-PrivateKey $blob
        } finally { [Array]::Clear($blob,0,$blob.Length); $aes.Dispose() }
        "서명 키를 되돌렸습니다: $shownKeyFile"
    }
    'Sign' {
        if ($Version -notmatch '^\d{1,5}\.\d{1,5}\.\d{1,5}$') { throw '버전은 0.5.0처럼 숫자 세 개로 적어 주세요.' }
        if (!$Notes.Trim() -or $Notes.Length -gt 1000) { throw '변경 내용은 1~1000자로 적어 주세요.' }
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
                url="https://github.com/$repository/releases/download/v$Version/$($names[$name])"
                sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
                size=(Get-Item -LiteralPath $path).Length
            }
        }
        Assert-Version (Join-Path $folder $names['windows-x64-setup'])
        Assert-Program (Join-Path $folder $names['windows-x64']) 'TailRemote.exe' $public
        Assert-Program (Join-Path $folder $names['viewer-windows-x64']) 'OptiRemoteViewer.exe' $public

        $manifest=Join-Path $folder 'update.json'
        $blob=Read-PrivateKey
        if (!(Test-Same (Get-PublicPart $blob) $public)) {
            [Array]::Clear($blob,0,$blob.Length)
            throw '이 PC의 서명 키가 프로그램에 넣은 공개 키와 짝이 아닙니다. 아무것도 만들지 않았습니다.'
        }
        [IO.File]::WriteAllText($manifest,([ordered]@{ version=$Version; notes=$Notes.Trim(); files=$files } | ConvertTo-Json -Depth 4))
        try {
            $signer=New-Object Security.Cryptography.ECDsaCng([Security.Cryptography.CngKey]::Import($blob,$privateBlob))
            [IO.File]::WriteAllBytes("$manifest.sig",$signer.SignData([IO.File]::ReadAllBytes($manifest),$sha256))
            $signer.Dispose()
        } finally { [Array]::Clear($blob,0,$blob.Length) }

        $header=[byte[]](0x45,0x43,0x53,0x31,32,0,0,0) # BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32
        $checker=New-Object Security.Cryptography.ECDsaCng([Security.Cryptography.CngKey]::Import([byte[]]($header+$public),$publicBlob))
        if (!$checker.VerifyData([IO.File]::ReadAllBytes($manifest),[IO.File]::ReadAllBytes("$manifest.sig"),$sha256)) {
            Remove-Item -LiteralPath $manifest,"$manifest.sig"
            throw '만든 서명이 프로그램의 공개 키로 확인되지 않습니다. 만든 파일을 지웠습니다.'
        }
        'update.json과 update.json.sig를 만들고 프로그램의 공개 키로 확인했습니다.'
        Show-Key $public
    }
}
