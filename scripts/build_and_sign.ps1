param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",
    [string]$MSBuildPath = "D:\vs2022\MSBuild\Current\Bin\MSBuild.exe"
)

$ErrorActionPreference = "Stop"

$RootDir = Split-Path -Parent $PSScriptRoot
$SlnPath = Join-Path $RootDir "HVCam.sln"
$DistDir = Join-Path $RootDir "dist"
$CertDir = Join-Path $RootDir "certs"
$SysOut  = Join-Path $RootDir "bin\$Configuration\HVCam.sys"
$InfSrc  = Join-Path $RootDir "inf\HVCam.inf"

$Inf2Cat  = "C:\Program Files (x86)\Windows Kits\10\bin\x86\Inf2Cat.exe"
$SignTool = "C:\Program Files (x86)\Windows Kits\10\bin\10.0.22000.0\x64\signtool.exe"
if (-not (Test-Path $SignTool)) {
    $SignTool = "C:\Program Files (x86)\Windows Kits\10\bin\x64\signtool.exe"
}

if (-not (Test-Path $MSBuildPath)) {
    throw "MSBuild not found at $MSBuildPath. Pass -MSBuildPath to specify your VS 2022 MSBuild.exe."
}

Write-Host "[1/5] Building HVCam ($Configuration|x64) with VS 2022 MSBuild..." -ForegroundColor Cyan
& $MSBuildPath $SlnPath /p:Configuration=$Configuration /p:Platform=x64 /t:Rebuild /m /nologo /v:minimal
if ($LASTEXITCODE -ne 0) {
    throw "MSBuild failed with exit code $LASTEXITCODE"
}

if (-not (Test-Path $SysOut)) {
    throw "Expected driver binary not found: $SysOut"
}

Write-Host "[2/5] Staging driver package into $DistDir..." -ForegroundColor Cyan
if (Test-Path $DistDir) {
    Remove-Item -Path $DistDir -Recurse -Force
}
New-Item -ItemType Directory -Path $DistDir | Out-Null
Copy-Item -Path $SysOut -Destination (Join-Path $DistDir "HVCam.sys")
Copy-Item -Path $InfSrc -Destination (Join-Path $DistDir "HVCam.inf")

Write-Host "[3/5] Generating HVCam.cat with Inf2Cat..." -ForegroundColor Cyan
& $Inf2Cat /driver:"$DistDir" /os:10_X64 /verbose
if ($LASTEXITCODE -ne 0) {
    throw "Inf2Cat failed with exit code $LASTEXITCODE"
}

Write-Host "[4/5] Ensuring test-signing certificate exists..." -ForegroundColor Cyan
if (-not (Test-Path $CertDir)) {
    New-Item -ItemType Directory -Path $CertDir | Out-Null
}
$PfxPath = Join-Path $CertDir "HVCamTest.pfx"
$CerPath = Join-Path $CertDir "HVCamTest.cer"
$PfxPass = ConvertTo-SecureString -String "HVCamTest123!" -Force -AsPlainText

if (-not (Test-Path $PfxPath) -or -not (Test-Path $CerPath)) {
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject "CN=HVCam Virtual Camera Test Certificate" `
        -KeyAlgorithm RSA `
        -KeyLength 2048 `
        -HashAlgorithm SHA256 `
        -CertStoreLocation "Cert:\CurrentUser\My" `
        -NotAfter (Get-Date).AddYears(5)

    Export-PfxCertificate -Cert $cert -FilePath $PfxPath -Password $PfxPass | Out-Null
    Export-Certificate -Cert $cert -FilePath $CerPath | Out-Null
    Write-Host "    Created new test certificate: $CerPath" -ForegroundColor Green
} else {
    Write-Host "    Reusing existing test certificate: $CerPath" -ForegroundColor Green
}

Write-Host "[5/5] Signing HVCam.sys and HVCam.cat with SignTool..." -ForegroundColor Cyan
& $SignTool sign /fd SHA256 /f "$PfxPath" /p "HVCamTest123!" (Join-Path $DistDir "HVCam.sys")
if ($LASTEXITCODE -ne 0) {
    throw "SignTool failed on HVCam.sys with exit code $LASTEXITCODE"
}
& $SignTool sign /fd SHA256 /f "$PfxPath" /p "HVCamTest123!" (Join-Path $DistDir "HVCam.cat")
if ($LASTEXITCODE -ne 0) {
    throw "SignTool failed on HVCam.cat with exit code $LASTEXITCODE"
}

Write-Host "`nBuild & signing succeeded!" -ForegroundColor Green
Get-ChildItem $DistDir | Format-Table Name, Length, LastWriteTime -AutoSize
