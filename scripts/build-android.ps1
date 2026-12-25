<#
.SYNOPSIS
Tests and builds the Android app, then signs it with the release key of this PC.

.DESCRIPTION
The key lives outside the repository, in %LOCALAPPDATA%\OptiRemote-signing\android, and is made once.
Its password is random and is stored next to it, encrypted with DPAPI for the current Windows user.
Every later version has to be signed with the same key, or phones refuse the update. An existing key is never replaced,
and no new one is made while android\release-certificate.sha256 names the key of the apps that are already out.

.EXAMPLE
.\scripts\build-android.ps1
.\scripts\build-android.ps1 -Output D:\somewhere\OptiRemote.apk
#>
[CmdletBinding()]
param(
    [string]$Output,
    [string]$KeyFolder=(Join-Path $env:LOCALAPPDATA 'OptiRemote-signing\android'),
    [string]$AndroidSdk=$(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA 'Android\Sdk' }),
    [string]$Jdk=$(if ($env:JAVA_HOME) { $env:JAVA_HOME } else { Join-Path $env:ProgramFiles 'Android\Android Studio\jbr' }),
    [string]$BuildTools='36.1.0',
    [int]$Workers=2
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$project=Join-Path $root 'android'
$keytool=Join-Path $Jdk 'bin\keytool.exe'
$apksigner=Join-Path $AndroidSdk "build-tools\$BuildTools\apksigner.bat"
foreach ($tool in $keytool,$apksigner) { if (-not (Test-Path -LiteralPath $tool)) { throw "Not found: $tool" } }
Add-Type -AssemblyName System.Security

# Runs a program that may write to stderr without failing, and stops when its exit code says it failed.
function Invoke-Tool([string]$Name, [scriptblock]$Command) {
    $ErrorActionPreference='Continue'
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$Name failed (exit $LASTEXITCODE)" }
}

$store=Join-Path $KeyFolder 'optiremote-release.p12'
$secret=Join-Path $KeyFolder 'optiremote-release.password.dpapi'
$alias='optiremote'
$scope=[Security.Cryptography.DataProtectionScope]::CurrentUser
if ((Test-Path -LiteralPath $store) -ne (Test-Path -LiteralPath $secret)) {
    throw "Only one of the two key files is in $KeyFolder. Restore the other one from a backup. A new key cannot update installed apps."
}

$old=@{ JAVA_HOME=$env:JAVA_HOME; ANDROID_HOME=$env:ANDROID_HOME; OPTIREMOTE_KEY_PASSWORD=$env:OPTIREMOTE_KEY_PASSWORD }
try {
    $env:JAVA_HOME=$Jdk
    $env:ANDROID_HOME=$AndroidSdk
    Invoke-Tool 'Gradle' {
        & (Join-Path $project 'gradlew.bat') -p $project --no-daemon --priority low --max-workers $Workers -q testDebugUnitTest lintRelease assembleRelease
    }

    # The tools read the password from the environment, so it is not on a command line that other programs can see.
    if (Test-Path -LiteralPath $secret) {
        $plain=[Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($secret), $null, $scope)
        $env:OPTIREMOTE_KEY_PASSWORD=[Text.Encoding]::ASCII.GetString($plain)
    } elseif (Test-Path -LiteralPath (Join-Path $project 'release-certificate.sha256')) {
        throw "The release key is not in $KeyFolder. Restore it with scripts\sign-update.ps1 -Restore. A new key cannot update installed apps."
    } else {
        Write-Host "Making the release key in $KeyFolder"
        New-Item -ItemType Directory -Force -Path $KeyFolder | Out-Null
        $bytes=New-Object byte[] 32
        $random=[Security.Cryptography.RandomNumberGenerator]::Create()
        try { $random.GetBytes($bytes) } finally { $random.Dispose() }
        $env:OPTIREMOTE_KEY_PASSWORD=[BitConverter]::ToString($bytes).Replace('-', '')
        $plain=[Text.Encoding]::ASCII.GetBytes($env:OPTIREMOTE_KEY_PASSWORD)
        [IO.File]::WriteAllBytes($secret, [Security.Cryptography.ProtectedData]::Protect($plain, $null, $scope))
        try {
            Invoke-Tool 'keytool' {
                & $keytool -genkeypair -alias $alias -keyalg RSA -keysize 4096 -sigalg SHA256withRSA -validity 36500 `
                    -dname 'CN=OptiRemote' -storetype PKCS12 -keystore $store -storepass:env OPTIREMOTE_KEY_PASSWORD
            }
        } catch {
            Remove-Item -LiteralPath $secret -Force
            throw
        }
    }

    $unsigned=Join-Path $project 'app\build\outputs\apk\release\app-release-unsigned.apk'
    $version=[regex]::Match((Get-Content -LiteralPath (Join-Path $project 'app\build.gradle.kts') -Raw), 'versionName = "([^"]+)"').Groups[1].Value
    if (-not $version) { throw 'versionName was not found in app\build.gradle.kts' }
    if (-not $Output) { $Output=Join-Path $root "dist\OptiRemote-$version-android.apk" }
    $Output=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
    New-Item -ItemType Directory -Force -Path (Split-Path $Output -Parent) | Out-Null
    Invoke-Tool 'apksigner sign' {
        & $apksigner sign --ks $store --ks-key-alias $alias --ks-pass env:OPTIREMOTE_KEY_PASSWORD --v4-signing-enabled false --out $Output $unsigned
    }
    Invoke-Tool 'apksigner verify' { & $apksigner verify --min-sdk-version 26 --print-certs $Output }
} finally {
    foreach ($name in $old.Keys) { [Environment]::SetEnvironmentVariable($name, $old[$name]) }
}
Get-Item -LiteralPath $Output | Select-Object FullName, Length
