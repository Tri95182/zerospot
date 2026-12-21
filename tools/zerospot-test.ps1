# ZeroSpot: install the latest build on the Cardputer and save a health report
# next to this script (zerospot-report.txt) for Claude to read.
#
#   powershell -ExecutionPolicy Bypass -File "$HOME\Downloads\zerospot-test.ps1"
#   ... -CheckOnly        report only, no install
#   ... -Target user@ip   another Cardputer
param(
    [string]$Target = "tea@192.168.50.34",
    [switch]$CheckOnly
)

$report = Join-Path $PSScriptRoot "zerospot-report.txt"
# tools/install.sh from GitHub (a dev tool; the package no longer ships it).
$script = "curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash"
$remote = if ($CheckOnly) { "$script -s -- --check" } else { $script }

Write-Host "ZeroSpot: running '$remote' on $Target"
Write-Host "(type the Cardputer password if asked; it is not saved)"
Write-Host ""

$started = Get-Date
"ZeroSpot report from $env:COMPUTERNAME at $started ($remote on $Target)" | Out-File -FilePath $report -Encoding utf8
# Run ssh through cmd so Windows PowerShell 5.1 doesn't turn ssh's stderr
# ("Connection closed") into red NativeCommandError noise.
cmd /c "ssh -t $Target `"$remote`" 2>&1" | Tee-Object -Variable output
$output | Out-File -FilePath $report -Encoding utf8 -Append
"exit code: $LASTEXITCODE" | Out-File -FilePath $report -Encoding utf8 -Append

Write-Host ""
Write-Host "Saved $report - tell Claude it's ready."
