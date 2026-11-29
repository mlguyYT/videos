# grant_lock_pages.ps1 — gives your Windows account the "Lock pages in memory" right,
# which Windows requires before a program may use 2 MB large pages.
# Works on Windows 10/11 Home and Pro.
#
# Run in PowerShell opened with "Run as administrator":
#   powershell -ExecutionPolicy Bypass -File .\grant_lock_pages.ps1            # grant
#   powershell -ExecutionPolicy Bypass -File .\grant_lock_pages.ps1 -Revoke    # remove it again when you are done
# Then sign out and back in (or restart) so the change takes effect.

param([switch]$Revoke)
$ErrorActionPreference = "Stop"

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "Please run this from PowerShell opened with 'Run as administrator'." -ForegroundColor Yellow
    exit 1
}

$sid = ([Security.Principal.WindowsIdentity]::GetCurrent()).User.Value
$tmp = Join-Path $env:TEMP "tlb_lockpages"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

secedit /export /cfg "$tmp\current.inf" /areas USER_RIGHTS | Out-Null
$line = Get-Content "$tmp\current.inf" | Where-Object { $_ -match '^SeLockMemoryPrivilege' }
$entries = @()
if ($line) { $entries = ($line -split '=', 2)[1].Trim() -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ } }

$me = "*$sid"
if ($Revoke) {
    if ($entries -notcontains $me) { Write-Host "Your account doesn't have the right. Nothing to do."; exit 0 }
    $entries = $entries | Where-Object { $_ -ne $me }
} else {
    if ($entries -contains $me) { Write-Host "Already granted to $env:USERNAME. If large pages still fail, sign out and back in."; exit 0 }
    $entries += $me
}

$value = ($entries -join ',')
$inf = @"
[Unicode]
Unicode=yes
[Version]
signature="`$CHICAGO`$"
Revision=1
[Privilege Rights]
SeLockMemoryPrivilege = $value
"@
Set-Content -Path "$tmp\new.inf" -Value $inf -Encoding Unicode
secedit /configure /db "$tmp\new.sdb" /cfg "$tmp\new.inf" /areas USER_RIGHTS | Out-Null

if ($Revoke) { Write-Host "Removed 'Lock pages in memory' from $env:USERNAME. Sign out and back in to finish." -ForegroundColor Green }
else         { Write-Host "Granted 'Lock pages in memory' to $env:USERNAME. Sign out and back in (or restart), then run tlb_bench.exe." -ForegroundColor Green }
