# HVCam — Windows 10 内核态 AVStream 虚拟相机驱动

基于 Windows Kernel Streaming (**AVStream**) 框架编写的内核态虚拟相机驱动（`HVCam.sys`），可作为系统级相机设备（`ROOT\HVCam`）被 Windows 10 设备管理器、系统自带「相机」应用、Media Foundation（FrameServer / OpenCV `CAP_MSMF`）以及 DirectShow（OBS、Chrome/Edge、FFmpeg、OpenCV `CAP_DSHOW` 等）枚举与采集。

## 功能特性

- **系统级相机枚举**：通过 `KSCATEGORY_CAPTURE`、`KSCATEGORY_VIDEO`、`KSCATEGORY_VIDEO_CAMERA` 注册设备接口，挂载于设备管理器的「照相机（Camera）」分类下。
- **主流像素格式与分辨率**：
  - `NV12`：`640×480 @ 10–30fps`、`1280×720 @ 10–30fps`（Win10 自带相机 / FrameServer 首选）
  - `YUY2`：`640×480 @ 10–30fps`、`1280×720 @ 10–30fps`（OBS / Chrome / OpenCV 通用）
  - `RGB24`：`640×480 @ 10–30fps`（DirectShow 通用）
- **实时随机几何 Pattern 生成**（纯整数运算、零浮点、内核安全）：
  - 每隔约 1.5–3 秒随机切换图案样式、配色方案与几何参数，并带实时帧动画：
    1. **十字准星（Crosshair）**：全屏十字线 + 刻度标记 + 脉动中心框
    2. **同心圆（Circles）**：动态扩散同心圆环 + 中心点
    3. **光学靶标（Reticle）**：双圆环 + 带中心缺口十字准星
    4. **棋盘格（Checkerboard）**：滚动棋盘格 + 移动目标圆点
    5. **彩条扫描（Color Bars）**：SMPTE 8 色标准彩条 + 移动扫描条
    6. **菱形网格（Diamond Grid）**：对角菱形交叉网格 + 中心菱形框
- **VS 2022 原生工程**：无需额外安装 VS 2022 版 WDK 插件，直接用本机 Visual Studio 2022（`v143`）+ 已安装的 WDK（`10.0.14393.0`）头文件/库即可编译。

## 目录结构

```text
HVCam/
├── HVCam.sln                   # Visual Studio 2022 解决方案
├── HVCam.vcxproj               # VS 2022 内核驱动项目（x64 Debug / Release）
├── src/
│   ├── hvcam.h                 # 公共结构、GUID 与函数声明
│   ├── driver.c                # DriverEntry 与 KSDEVICE_DESCRIPTOR
│   ├── filter.c                # KSFILTER_DESCRIPTOR 与相机接口分类
│   ├── pin.c                   # 采集 Pin、格式协商、定时器与帧输出
│   ├── pattern.c               # 纯整数随机 Pattern 渲染引擎（NV12/YUY2/RGB24）
│   └── hvcam.rc                # 驱动版本资源
├── inf/
│   └── HVCam.inf               # PnP 驱动安装描述文件（ROOT\HVCam）
├── scripts/
│   ├── build_and_sign.ps1      # 一键编译、生成 .cat 并使用测试证书签名
│   ├── install_driver.ps1      # 管理员安装脚本（信任证书 + devcon install）
│   └── uninstall_driver.ps1    # 管理员卸载脚本（devcon remove + pnputil 清理）
├── tools/
│   └── test_enum.ps1           # 检查 PnP 相机枚举与设备接口注册状态
├── dist/                       # 编译并签名后的可安装驱动包（.sys / .inf / .cat）
└── certs/                      # 自动生成的自签名测试证书（.pfx / .cer）
```

## 编译与打包

### 方式一：命令行一键编译 + 签名（推荐）

在项目根目录打开 PowerShell 运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_and_sign.ps1
```

成功后会在 `dist\` 目录生成已签名的 `HVCam.sys`、`HVCam.inf`、`hvcam.cat`，并在 `certs\` 目录生成测试证书 `HVCamTest.cer`。

### 方式二：在 Visual Studio 2022 中打开编译

1. 用 Visual Studio 2022 打开 `HVCam.sln`。
2. 顶部选择 `Release` / `x64`（或 `Debug` / `x64`），按 `Ctrl+Shift+B` 生成 `bin\Release\HVCam.sys`。
3. 如需打包签名，再执行一次 `build_and_sign.ps1`。

> 若你后续升级了更新版本的 WDK，可在 `HVCam.vcxproj` 中修改 `<WdkVersion>` 属性。

## 安装与验证步骤

64 位 Windows 10 加载自签名内核驱动前，必须开启**测试签名模式**（Test Signing）。

### 1. 开启测试签名模式（仅需执行一次）

1. 如主板开启了 **Secure Boot（安全启动）**，需先在 BIOS/UEFI 中关闭 Secure Boot。
2. 以**管理员身份**打开 PowerShell / CMD，执行：
   ```cmd
   bcdedit /set testsigning on
   ```
3. **重启电脑**（重启后桌面右下角会显示“测试模式”水印）。

### 2. 安装驱动

以**管理员身份**打开 PowerShell，进入 `C:\Users\Levi\Desktop\HVCam` 目录执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\install_driver.ps1
```

该脚本会自动：
1. 检查测试签名模式是否已开启；
2. 将 `certs\HVCamTest.cer` 导入到本机 `Root` 和 `TrustedPublisher` 证书存储；
3. 调用 `devcon.exe install dist\HVCam.inf ROOT\HVCam` 创建并启动虚拟相机设备。

### 3. 验证枚举与图像采集

- **查看系统枚举**：
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\test_enum.ps1
  ```
- **设备管理器**：打开设备管理器 → 展开「照相机」，应看到 **HVCam Virtual Camera**（无黄色感叹号）。
- **直接预览画面**：
  - 打开 Windows 10 自带「**相机**」应用即可直接看到随机切换的十字、同心圆、靶标、棋盘格、彩条等测试图案。
  - 或在 OBS Studio、Chrome（如 `webcamtests.com`）、FFmpeg、OpenCV (`cv2.VideoCapture(0)`) 中选择 **HVCam Virtual Camera**。

## 卸载与恢复

1. 以**管理员身份**运行卸载脚本：
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\uninstall_driver.ps1
   ```
2. 如不再开发/测试内核驱动，可关闭测试签名模式并重启：
   ```cmd
   bcdedit /set testsigning off
   ```

## 常见问题

- **安装时提示无法验证数字签名 / 设备管理器代码 52**：
  确认已关闭 Secure Boot、已执行 `bcdedit /set testsigning on` 且**已重启系统**，并且通过 `install_driver.ps1` 导入了 `certs\HVCamTest.cer`。
- **PowerShell 提示“在此系统上禁止运行脚本”**：
  请务必使用上面命令中的 `-ExecutionPolicy Bypass` 参数执行 `.ps1` 脚本。
