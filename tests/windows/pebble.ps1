# Runs test_acme_pebble.exe against Pebble, the test server of Let's Encrypt, on 127.0.0.1.
param([Parameter(Mandatory)][string]$Test)
$ErrorActionPreference = 'Stop'
$version = 'v2.10.3'
$files = @{
    'pebble'               = '1c1daa3fc386cef5e37ad25e8fbb08d0b5d90a39d07aa23543a2d713fc2a2f1a'
    'pebble-challtestsrv'  = '93897b6358008957733603dda67add163c9e02414ddfab6128d56bc6d8507850'
}
$Test = (Resolve-Path -LiteralPath $Test).Path
$work = Join-Path ([IO.Path]::GetTempPath()) "pebble-$PID"
New-Item -ItemType Directory $work | Out-Null
$running = @()
try {
    $exe = @{}
    foreach ($name in $files.Keys) {
        $zip = Join-Path $work "$name.zip"
        Invoke-WebRequest -UseBasicParsing "https://github.com/letsencrypt/pebble/releases/download/$version/$name-windows-amd64.zip" -OutFile $zip
        if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $files[$name]) { throw "$name is not the file that was expected" }
        Expand-Archive -LiteralPath $zip -DestinationPath (Join-Path $work $name)
        $exe[$name] = (Get-ChildItem (Join-Path $work $name) -Recurse -Filter "$name.exe" | Select-Object -First 1).FullName
        if (-not $exe[$name]) { throw "$name.exe is missing from the download" }
    }

    # Pebble needs a certificate for its own address. The test does not check it, and it is not installed anywhere.
    $rsa = [Security.Cryptography.RSA]::Create(2048)
    $request = [Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=127.0.0.1', $rsa, 'SHA256', [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $own = $request.CreateSelfSigned([DateTimeOffset]::Now.AddDays(-1), [DateTimeOffset]::Now.AddDays(2))
    Set-Content -LiteralPath (Join-Path $work 'cert.pem') $own.ExportCertificatePem()
    Set-Content -LiteralPath (Join-Path $work 'key.pem') $rsa.ExportPkcs8PrivateKeyPem()
    @{ pebble = @{
        listenAddress = '127.0.0.1:14000'; managementListenAddress = '127.0.0.1:15000'
        certificate = 'cert.pem'; privateKey = 'key.pem'; httpPort = 5002; tlsPort = 5001 } } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $work 'config.json')

    $env:PEBBLE_VA_NOSLEEP = '1'
    $env:PEBBLE_AUTHZREUSE = '0'            # Every order has to prove the name again
    $env:PEBBLE_WFE_NONCEREJECT = '30'      # Nearly a third of the requests are turned away as badNonce
    $start = @{ WorkingDirectory = $work; PassThru = $true; WindowStyle = 'Hidden' }
    $running += Start-Process $exe['pebble-challtestsrv'] -ArgumentList '-dnsserver', '127.0.0.1:8053', '-management', '127.0.0.1:8055',
        '-http01', '""', '-https01', '""', '-tlsalpn01', '""', '-doh', '""' @start -RedirectStandardError (Join-Path $work 'dns.log')
    $running += Start-Process $exe['pebble'] -ArgumentList '-config', 'config.json', '-strict', '-dnsserver', '127.0.0.1:8053' @start `
        -RedirectStandardError (Join-Path $work 'pebble.err') -RedirectStandardOutput (Join-Path $work 'pebble.log')
    foreach ($port in 14000, 8055) {
        for ($i = 0; ; $i++) {
            try { $probe = [Net.Sockets.TcpClient]::new('127.0.0.1', $port); $probe.Dispose(); break } catch {
                if ($i -ge 50) { throw "Nothing answers on port $port" }
                Start-Sleep -Milliseconds 200
            }
        }
    }
    & $Test 'https://127.0.0.1:14000/dir' 'http://127.0.0.1:8055'
    if ($LASTEXITCODE -ne 0) {
        Get-Content (Join-Path $work 'pebble.log'), (Join-Path $work 'pebble.err') -Tail 40
        throw "The test ended with $LASTEXITCODE"
    }
} finally {
    $running | Where-Object { $_ -and -not $_.HasExited } | Stop-Process -Force
    Start-Sleep -Milliseconds 500
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
