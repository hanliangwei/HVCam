# Requires Administrator privileges!
$ErrorActionPreference = "Stop"

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Please run this script as Administrator."
}

$DevCon = "C:\Program Files (x86)\Windows Kits\10\Tools\x64\devcon.exe"
if (-not (Test-Path $DevCon)) {
    throw "devcon.exe not found at $DevCon."
}

Write-Host "[1/2] Removing ROOT\HVCam device..." -ForegroundColor Cyan
& $DevCon remove "ROOT\HVCam"

Write-Host "[2/2] Cleaning HVCam driver packages from Driver Store..." -ForegroundColor Cyan
$pnpList = & pnputil /enum-drivers | Out-String
$blocks = $pnpList -split "(\r?\n){2,}"
foreach ($blk in $blocks) {
    if ($blk -match "hvcam\.inf" -and $blk -match "(oem\d+\.inf)") {
        $oemInf = $Matches[1]
        Write-Host "    Deleting $oemInf..." -ForegroundColor Yellow
        & pnputil /delete-driver $oemInf /uninstall /force
    }
}

Write-Host "`nHVCam driver uninstalled." -ForegroundColor Green
