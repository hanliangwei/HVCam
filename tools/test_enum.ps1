Write-Host "=== PnP Camera Devices ===" -ForegroundColor Cyan
Get-PnpDevice -Class Camera,Image,Media -ErrorAction SilentlyContinue |
    Where-Object { $_.FriendlyName -match "HVCam|Camera|Webcam|Video" } |
    Format-Table Status, Class, FriendlyName, InstanceId -AutoSize

Write-Host "=== KSCATEGORY_VIDEO_CAMERA Interfaces ===" -ForegroundColor Cyan
$camIfRoot = "HKLM:\SYSTEM\CurrentControlSet\Control\DeviceClasses\{e5323777-f976-4f5b-9b55-b94699c46e44}"
if (Test-Path $camIfRoot) {
    Get-ChildItem $camIfRoot | Where-Object { $_.Name -match "HVCam" } | ForEach-Object {
        Write-Host "  $($_.PSChildName)" -ForegroundColor Green
    }
}

Write-Host "=== Active Kernel Test Signing Status ===" -ForegroundColor Cyan
$startOpts = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control").SystemStartOptions
if ($startOpts -match "TESTSIGNING") {
    Write-Host "  TESTSIGNING active ($startOpts)" -ForegroundColor Green
} else {
    Write-Host "  TESTSIGNING NOT active yet ($startOpts) -> reboot required!" -ForegroundColor Yellow
}
