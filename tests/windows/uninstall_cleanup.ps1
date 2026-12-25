# Removing the program takes the keys, the token and the certificates for internet access with it, and nothing that
# belongs to somebody else. Installs a service and writes to the certificate store and to ProgramData: for CI only.
param([Parameter(Mandatory)][string]$HostExe)
$ErrorActionPreference = 'Stop'
if (-not $env:GITHUB_ACTIONS) { throw 'This changes the PC it runs on. It is for CI.' }
$HostExe = (Resolve-Path -LiteralPath $HostExe).Path
$settings = Join-Path $env:ProgramData 'TailRemote\settings.json'
if ((Get-Service TailRemote -ErrorAction SilentlyContinue) -or (Test-Path -LiteralPath $settings)) { throw 'OptiRemote is installed here' }
$ours = 'OptiRemote internet access'
$keys = "$ours account", "$ours certificate A", "$ours certificate B"
$theirs = 'Somebody else'
$log = Join-Path $env:RUNNER_TEMP 'keys.txt'

# The installed service runs as SYSTEM, and only SYSTEM sees the keys it made.
function Invoke-AsSystem([string]$Code) {
    $task = "OptiRemote test $PID"
    Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue
    $whole = "$Code | Set-Content -LiteralPath '$log.part'; Move-Item -LiteralPath '$log.part' '$log'"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($whole))
    Register-ScheduledTask -TaskName $task -Action (New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -EncodedCommand $encoded") `
        -Principal (New-ScheduledTaskPrincipal -UserId 'SYSTEM' -RunLevel Highest) | Out-Null
    try {
        Start-ScheduledTask -TaskName $task
        $end = (Get-Date).AddMinutes(1)
        while (-not (Test-Path -LiteralPath $log) -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 300 }
        Get-Content -LiteralPath $log
    } finally { Unregister-ScheduledTask -TaskName $task -Confirm:$false }
}
$names = ($keys + $theirs | ForEach-Object { "'$_'" }) -join ','
$make = "foreach (`$n in $names) { [void][Security.Cryptography.CngKey]::Create([Security.Cryptography.CngAlgorithm]::ECDsaP256, `$n) };"
$list = "(@($names | Where-Object { [Security.Cryptography.CngKey]::Exists(`$_) }) -join '|') "
function Get-Marked { @(Get-ChildItem Cert:\LocalMachine\CA | Where-Object { $_.Subject -eq 'CN=OptiRemote Test Middle' } | ForEach-Object FriendlyName) }
function Confirm-Equal($Got, $Want, [string]$What) {
    if ("$Got" -ne "$Want") { throw "${What}: expected '$Want', got '$Got'" }
    "${What}: ok"
}

New-Item -ItemType Directory -Force (Split-Path $settings) | Out-Null
@{ passwordVerifier = 'keep'; internetAccess = @{ enabled = $false; provider = 'duckdns'; domain = 'pc.example.com'; token = 'c2VhbGVk'
   certificate = 'PEM'; accountUrl = 'https://acme.test/account/1' } } | ConvertTo-Json | Set-Content -LiteralPath $settings -Encoding ascii
$store = [Security.Cryptography.X509Certificates.X509Store]::new('CA', 'LocalMachine')
$store.Open('ReadWrite')
foreach ($name in $ours, $theirs) {
    $made = New-SelfSignedCertificate -Subject 'CN=OptiRemote Test Middle' -FriendlyName $name -CertStoreLocation Cert:\LocalMachine\My
    $store.Add($made)
    Remove-Item -LiteralPath "Cert:\LocalMachine\My\$($made.Thumbprint)"
}
Confirm-Equal ((Get-Marked | Sort-Object) -join '|') "$ours|$theirs" 'certificates before'
Confirm-Equal (Invoke-AsSystem "$make $list") ($keys + $theirs -join '|') 'keys before'

New-Service -Name TailRemote -BinaryPathName "`"$HostExe`" --service" -StartupType Manual | Out-Null
$run = Start-Process -FilePath $HostExe -ArgumentList '--uninstall-service' -Wait -PassThru
Confirm-Equal $run.ExitCode 0 'removing the service'
Confirm-Equal (Invoke-AsSystem "$list") $theirs 'keys after'
Confirm-Equal ((Get-Marked) -join '|') $theirs 'certificates after'
$left = Get-Content -Raw -LiteralPath $settings | ConvertFrom-Json
Confirm-Equal $left.passwordVerifier 'keep' 'other settings'
foreach ($field in 'domain', 'token', 'certificate', 'accountUrl') { Confirm-Equal $left.internetAccess.$field '' "saved $field" }

$store.Certificates | Where-Object { $_.Subject -eq 'CN=OptiRemote Test Middle' } | ForEach-Object { $store.Remove($_) }
$store.Close()
Invoke-AsSystem "[Security.Cryptography.CngKey]::Open('$theirs').Delete(); 'tidied up'"
Remove-Item -LiteralPath $settings
