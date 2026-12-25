# Runs a test the way the installed service runs the host: as SYSTEM. Needs an administrator, so it is for CI.
param([Parameter(Mandatory)][string]$Test)
$ErrorActionPreference = 'Stop'
$Test = (Resolve-Path -LiteralPath $Test).Path
$name = "OptiRemote test $PID"
$log = Join-Path $env:RUNNER_TEMP "$name.txt"
$command = "/c set OPTIREMOTE_CERT_STORE_TESTS=1&& `"$Test`" > `"$log`" 2>&1"
Register-ScheduledTask -TaskName $name -Action (New-ScheduledTaskAction -Execute 'cmd.exe' -Argument $command) `
    -Principal (New-ScheduledTaskPrincipal -UserId 'SYSTEM' -RunLevel Highest) | Out-Null
try {
    Start-ScheduledTask -TaskName $name
    $end = (Get-Date).AddMinutes(4)
    do {
        Start-Sleep -Seconds 1
        $result = (Get-ScheduledTaskInfo -TaskName $name).LastTaskResult
    } while ($result -in 267009, 267011 -and (Get-Date) -lt $end)   # Still running, not started yet
    if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Tail 20 }
    if ($result -ne 0) { throw "The test ended with $result as SYSTEM" }
} finally {
    Stop-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $name -Confirm:$false
}
