# Runs scripts/sign-update.ps1 on a copy of the repository layout, with a key of its own that is thrown away.
# powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests/windows/test_sign_update.ps1
$ErrorActionPreference='Stop'
$source=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$work=Join-Path ([IO.Path]::GetTempPath()) ('optiremote-sign-test-'+[guid]::NewGuid().ToString('N'))
$realAppData=$env:LOCALAPPDATA
$global:TypedForTest=New-Object Collections.Queue
function Read-Host { param($Prompt,[switch]$AsSecureString) # in place of the terminal
    ConvertTo-SecureString $global:TypedForTest.Dequeue() -AsPlainText -Force
}
function Type-Next([string[]]$Lines) { $global:TypedForTest.Clear(); $Lines | ForEach-Object { $global:TypedForTest.Enqueue($_) } }
function Check([bool]$Ok,[string]$What) { if (!$Ok) { throw "FAIL: $What" }; "ok: $What" }
function Check-Refused([scriptblock]$Run,[string]$What) {
    $refused=$false
    try { & $Run | Out-Null } catch {
        if ($_.CategoryInfo.Category -ne 'OperationStopped') { throw } # an accident, not a refusal
        $refused=$true
    }
    Check $refused $What
}
function New-Program([string]$Path,[string]$Version,[byte[]]$Extra) {
    Add-Type -OutputType ConsoleApplication -OutputAssembly $Path -TypeDefinition "[assembly: System.Reflection.AssemblyFileVersion(`"$Version.0`")] class P$([guid]::NewGuid().ToString('N')) { static void Main() {} }"
    $file=[IO.File]::Open($Path,'Append')
    $file.Write($Extra,0,$Extra.Length)
    $file.Dispose()
}
function New-Dist([string]$Version,[byte[]]$Key) {
    $dist=Join-Path $work ([guid]::NewGuid().ToString('N'))
    foreach ($item in @(@('TailRemote','OptiRemote'),@('OptiRemoteViewer','OptiRemoteViewer'))) {
        $folder=Join-Path $dist $item[0]
        New-Item -ItemType Directory -Force $folder | Out-Null
        New-Program (Join-Path $folder "$($item[0]).exe") $Version $Key
        Compress-Archive -Path "$folder\*" -DestinationPath (Join-Path $dist "$($item[1])-1.2.3-windows-x64.zip")
    }
    New-Program (Join-Path $dist 'OptiRemote-1.2.3-windows-x64-setup.exe') $Version @()
    $dist
}
try {
    New-Item -ItemType Directory -Force "$work\repo\scripts","$work\repo\windows\host\updater","$work\local","$work\other-pc" | Out-Null
    Copy-Item -LiteralPath "$source\scripts\sign-update.ps1" -Destination "$work\repo\scripts"
    $tool="$work\repo\scripts\sign-update.ps1"
    $env:LOCALAPPDATA="$work\local"
    $keyFile="$work\local\OptiRemote-signing\update-key.dpapi"
    $inc="$work\repo\windows\host\updater\UpdatePublicKey.inc"

    $said=(& $tool -NewKey) -join "`n"
    $public=[byte[]]@([regex]::Matches([IO.File]::ReadAllText($inc),'0x(..)') | ForEach-Object { [Convert]::ToByte($_.Groups[1].Value,16) })
    Check ($public.Length -eq 64 -and (Test-Path $keyFile)) 'makes a key'
    Check (!$said.Contains($work)) 'does not print a path with the user name'
    $rules=@((Get-Acl "$work\local\OptiRemote-signing").Access)
    $me=[Security.Principal.WindowsIdentity]::GetCurrent().Name
    Check ($rules.Count -eq 1 -and $rules[0].IdentityReference.Value -eq $me) 'only this user may open the key folder'
    Check (@((Get-Acl $keyFile).Access).Count -eq 1) 'only this user may open the key'
    $before=(Get-FileHash $keyFile).Hash
    Check-Refused { & $tool -NewKey } 'a second key is refused'
    Remove-Item $inc
    Check-Refused { & $tool -NewKey } 'and refused without the public key too'
    Check ((Get-FileHash $keyFile).Hash -eq $before) 'the key file was not touched'
    [IO.File]::WriteAllText($inc,(($public | ForEach-Object { '0x{0:x2},' -f $_ }) -join ' '))

    $dist=New-Dist '1.2.3' $public
    $text='Line one'+[char]0xD55C+"`nIt's `"two`""
    & $tool -Dist $dist -Version 1.2.3 -Notes $text | Out-Null
    $bytes=[IO.File]::ReadAllBytes("$dist\update.json")
    $signature=[IO.File]::ReadAllBytes("$dist\update.json.sig")
    $json=[Text.Encoding]::UTF8.GetString($bytes) | ConvertFrom-Json
    Check ($bytes[0] -eq [byte][char]'{' -and $signature.Length -eq 64) 'writes a manifest without a BOM and a 64-byte signature'
    Check ($json.version -eq '1.2.3' -and $json.notes -ceq $text) 'keeps the version and the notes'
    $setup=Get-Item "$dist\OptiRemote-1.2.3-windows-x64-setup.exe"
    $entry=$json.files.'windows-x64-setup'
    Check ($entry.size -eq $setup.Length -and $entry.sha256 -ceq (Get-FileHash $setup).Hash.ToLowerInvariant()) 'has the size and the hash of the setup'
    Check ($entry.url -ceq 'https://github.com/pepe6500/optiremote/releases/download/v1.2.3/OptiRemote-1.2.3-windows-x64-setup.exe') 'has the address of the setup'
    Check (@($json.files.PSObject.Properties).Count -eq 3) 'has all three files'
    if ($env:SHOW_VECTOR) { "key $(($public | % { '0x{0:x2}' -f $_ }) -join ',')"; "sig $(($signature | % { '\x{0:x2}' -f $_ }) -join '')"; $bytes.Length }

    Check-Refused { & $tool -Dist (New-Dist '1.2.2' $public) -Version 1.2.3 -Notes x } 'programs of another version are refused'
    Check-Refused { & $tool -Dist (New-Dist '1.2.3' ([byte[]](,7*64))) -Version 1.2.3 -Notes x } 'programs with another public key are refused'
    Remove-Item "$dist\OptiRemoteViewer-1.2.3-windows-x64.zip"
    Check-Refused { & $tool -Dist $dist -Version 1.2.3 -Notes x } 'a missing file is refused'

    $backup="$work\backup.json"
    Type-Next 'correct horse battery','correct horse batterY'
    Check-Refused { & $tool -Backup $backup } 'two different passwords are refused'
    Type-Next 'short','short'
    Check-Refused { & $tool -Backup $backup } 'a short password is refused'
    Type-Next 'correct horse battery','correct horse battery'
    Check-Refused { & $tool -Backup "$work\repo\backup.json" } 'a backup inside the repository is refused'
    Type-Next 'correct horse battery','correct horse battery'
    & $tool -Backup $backup | Out-Null
    Type-Next 'correct horse battery'
    Check-Refused { & $tool -Restore $backup } 'restoring what is there already is refused'
    Check ((Get-FileHash $keyFile).Hash -eq $before) 'and does not replace the key'
    $env:LOCALAPPDATA="$work\other-pc"
    Type-Next 'wrong horse battery'
    Check-Refused { & $tool -Restore $backup } 'a wrong password is refused'
    Type-Next 'correct horse battery'
    & $tool -Restore $backup | Out-Null
    & $tool -Dist (New-Dist '1.2.3' $public) -Version 1.2.3 -Notes 'from the other PC' | Out-Null
    Check $true 'the restored key signs for the same programs'
    [IO.File]::WriteAllText($inc,(('0x07,'*64)))
    Check-Refused { & $tool -Dist (New-Dist '1.2.3' ([byte[]](,7*64))) -Version 1.2.3 -Notes x } 'a key that does not belong to the programs is refused'
    'all passed'
} finally {
    $env:LOCALAPPDATA=$realAppData
    Remove-Item -LiteralPath $work -Recurse -Force
}
