# Requires Administrator privileges!
$ErrorActionPreference = "Stop"

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Please run this script as Administrator."
}

$RootDir = Split-Path -Parent $PSScriptRoot
$DistDir = Join-Path $RootDir "dist"
$InfPath = Join-Path $DistDir "HVCam.inf"
$CerPath = Join-Path $RootDir "certs\HVCamTest.cer"
$DevCon  = "C:\Program Files (x86)\Windows Kits\10\Tools\x64\devcon.exe"

if (-not (Test-Path $InfPath)) {
    throw "Driver package not found at $InfPath. Run scripts\build_and_sign.ps1 first."
}
if (-not (Test-Path $CerPath)) {
    throw "Test certificate not found at $CerPath. Run scripts\build_and_sign.ps1 first."
}
if (-not (Test-Path $DevCon)) {
    throw "devcon.exe not found at $DevCon."
}

# Check active kernel Test Signing state (not just BCD)
$startOpts = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control").SystemStartOptions
if ($startOpts -notmatch "TESTSIGNING") {
    $bcdOut = & bcdedit /enum "{current}" 2>&1 | Out-String
    if ($bcdOut -match "testsigning\s+Yes") {
        Write-Warning "BCD has testsigning=Yes, but Windows has NOT been rebooted yet!"
        Write-Warning "Please REBOOT Windows first so TESTSIGNING takes effect, then verify or re-run this script."
    } else {
        Write-Warning "Windows Test Signing mode is NOT currently enabled!"
        Write-Warning "Run as Administrator:  bcdedit /set testsigning on"
        Write-Warning "Then REBOOT your PC and run this install script again."
    }
    throw "Active kernel is not running in TESTSIGNING mode (SystemStartOptions: $startOpts)."
}

Write-Host "[1/3] Importing test certificate into LocalMachine\Root and LocalMachine\TrustedPublisher..." -ForegroundColor Cyan
Import-Certificate -FilePath $CerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
Import-Certificate -FilePath $CerPath -CertStoreLocation "Cert:\LocalMachine\TrustedPublisher" | Out-Null

Write-Host "[2/3] Removing any previous ROOT\HVCam instance and old driver packages..." -ForegroundColor Cyan
& $DevCon remove "ROOT\HVCam" | Out-Null
$pnpList = & pnputil /enum-drivers | Out-String
foreach ($blk in ($pnpList -split "(\r?\n){2,}")) {
    if ($blk -match "hvcam\.inf" -and $blk -match "(oem\d+\.inf)") {
        & pnputil /delete-driver $Matches[1] /uninstall /force | Out-Null
    }
}

Write-Host "[3/3] Installing HVCam virtual camera device (ROOT\HVCam)..." -ForegroundColor Cyan
& $DevCon install "$InfPath" "ROOT\HVCam"
if ($LASTEXITCODE -ne 0) {
    throw "devcon install failed with exit code $LASTEXITCODE"
}

Write-Host "`nHVCam virtual camera installed successfully!" -ForegroundColor Green
Get-PnpDevice -FriendlyName "*HVCam*" -ErrorAction SilentlyContinue | Format-Table Status, Class, FriendlyName, InstanceId -AutoSize
