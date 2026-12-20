#pragma once

// ============================================================================
// HVCam - Windows 10 内核态 AVStream 虚拟相机驱动（公共头文件）
//
// 【给驱动新手的阅读指南】
// 本项目用中文注释标签帮你区分“框架规定的”和“自己写的”两部分：
//   - 【框架规范】  : Windows WDK / AVStream(ks.sys) 定义的头文件、结构体、宏或规则
//   - 【框架必填】  : 必须按 AVStream 固定格式填写的描述符/回调接口
//   - 【自定义业务】: 我们自己设计的结构体、算法或常量，可以按需自由修改
//   - 【内核注意】  : 内核开发与普通用户态程序的关键区别（如内存、IRQL、浮点等）
//
// 【AVStream 相机驱动的三层对象模型（非常重要）】
//   DriverEntry (驱动入口)
//     └── KSDEVICE  (设备对象，对应设备管理器里的“HVCam Virtual Camera”，见 driver.c)
//           └── KSFILTER (滤镜对象，对外暴露相机功能类别，见 filter.c)
//                 └── KSPIN (引脚对象，真正输出视频帧的数据通道，见 pin.c)
//                       └── Pattern 渲染器 (纯自定义图像生成逻辑，见 pattern.c)
// ============================================================================

#define WIN32_LEAN_AND_MEAN

// ----------------------------------------------------------------------------
// 【框架规范】Windows 内核与 AVStream 核心头文件（来自 WDK）
// 注意：内核驱动不能包含 <stdio.h> / <stdlib.h> / <windows.h> 等用户态头文件！
// ----------------------------------------------------------------------------
#include <wdm.h>      // WDM (Windows Driver Model) 核心头文件：DriverEntry、内存池、定时器、DPC 等
#include <windef.h>   // Windows 基础类型定义：ULONG、LONG、RECT、SIZE、DWORD、BOOL 等
#include <unknown.h>  // 【内核注意】必须在 ks.h 之前包含！否则 ks.h 不会声明 IKsReferenceClock 接口
#include <ks.h>       // Kernel Streaming (AVStream) 核心框架头文件：KSDEVICE/KSFILTER/KSPIN 等
#include <ksmedia.h>  // 音视频专用扩展定义：视频格式结构体(KS_DATARANGE_VIDEO)、帧信息(KS_FRAME_INFO)等

// ----------------------------------------------------------------------------
// 【自定义业务】内核内存池标签（Pool Tag，4 个 ASCII 字符）
// 每次调用 ExAllocatePoolWithTag 申请内核内存时都要传入这个 4 字节标签，
// 方便日后用 PoolMon / WinDbg 排查是不是自己的驱动发生了内存泄漏。
// 可以随便起 4 个字符，这里取 'CVVH'（在内存里小端显示为 "HVVC"）。
// ----------------------------------------------------------------------------
#define HVCAM_POOL_TAG 'CVVH'

// ----------------------------------------------------------------------------
// 【框架规范】相机设备接口分类 GUID：KSCATEGORY_VIDEO_CAMERA
// 这是微软 Windows 10 规定的固定 GUID，不能乱改！
// Windows 10 自带的「相机」应用和 Media Foundation (FrameServer) 就是通过扫描
// 注册了此 GUID 的设备来发现摄像头的。
// 由于本机 WDK 14393 的 ksmedia.h 较老尚未定义它，这里用 #ifndef 补齐。
// ----------------------------------------------------------------------------
#ifndef STATIC_KSCATEGORY_VIDEO_CAMERA
#define STATIC_KSCATEGORY_VIDEO_CAMERA \
    0xE5323777L, 0xF976, 0x4F5B, 0x9B, 0x55, 0xB9, 0x46, 0x99, 0xC4, 0x6E, 0x44
DEFINE_GUIDSTRUCT("E5323777-F976-4f5b-9B55-B94699C46E44", KSCATEGORY_VIDEO_CAMERA);
#define KSCATEGORY_VIDEO_CAMERA DEFINE_GUIDNAMED(KSCATEGORY_VIDEO_CAMERA)
#endif

// ----------------------------------------------------------------------------
// 【框架规范】视频像素格式子类型 GUID（微软 Media Foundation / DirectShow 标准定义）
// GUID 数值是行业/微软固定标准，不可修改；变量名(HVCAM_SUBTYPE_*)是我们自己起的。
//   - NV12 : 前 4 字节是 FourCC 'NV12' (0x3231564E)，Win10 相机应用与硬件加速最喜欢
//   - YUY2 : 前 4 字节是 FourCC 'YUY2' (0x32595559)，OBS / Chrome / OpenCV 最通用
//   - RGB24: 未压缩 24 位 BGR 像素，DirectShow 老工具通用
// ----------------------------------------------------------------------------
#define STATIC_HVCAM_SUBTYPE_NV12 \
    0x3231564EL, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71

#define STATIC_HVCAM_SUBTYPE_YUY2 \
    0x32595559L, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71

#define STATIC_HVCAM_SUBTYPE_RGB24 \
    0xE436EB7DL, 0x524F, 0x11CE, 0x9F, 0x53, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70

// 实际 GUID 常量定义在 src/pin.c 中，这里声明供其他文件引用
extern const GUID HVCAM_SUBTYPE_NV12;
extern const GUID HVCAM_SUBTYPE_YUY2;
extern const GUID HVCAM_SUBTYPE_RGB24;

// 【框架规范】BITMAPINFOHEADER::biCompression 使用的 FourCC 编码（小端 ASCII 拼成的 32 位整数）
#define HVCAM_FOURCC_NV12 0x3231564EUL /* 'N','V','1','2' */
#define HVCAM_FOURCC_YUY2 0x32595559UL /* 'Y','U','Y','2' */

// ----------------------------------------------------------------------------
// 【自定义业务】虚拟相机支持的帧率与分辨率常量
// 【框架规范】Windows 音视频时间单位统一为“100 纳秒 (100ns)”，即 1 秒 = 10,000,000
//   30 fps => 10,000,000 / 30 = 333,333
//   10 fps => 10,000,000 / 10 = 1,000,000
// ----------------------------------------------------------------------------
#define HVCAM_DEFAULT_FRAME_INTERVAL 333333LL   /* 默认 30 fps（每帧 33.3333 ms） */
#define HVCAM_MIN_FRAME_INTERVAL     333333LL   /* 最高帧率 30 fps（最小帧间隔） */
#define HVCAM_MAX_FRAME_INTERVAL     1000000LL  /* 最低帧率 10 fps（最大帧间隔） */

#define HVCAM_WIDTH_VGA   640
#define HVCAM_HEIGHT_VGA  480
#define HVCAM_WIDTH_HD    1280
#define HVCAM_HEIGHT_HD   720

// 预估单帧最大字节数（1280x720 RGB24），用于初始化帧缓冲池上限
#define HVCAM_MAX_FRAME_SIZE (HVCAM_WIDTH_HD * HVCAM_HEIGHT_HD * 3)

// ============================================================================
// 以下结构体与枚举全为【自定义业务】，用于管理虚拟相机自己的运行状态
// ============================================================================

// 【自定义业务】当前激活的像素格式枚举（避免每帧渲染都反复比较 16 字节 GUID）
typedef enum _HVCAM_PIXEL_FORMAT {
    HVCamFormatUnknown = 0,
    HVCamFormatNV12,
    HVCamFormatYUY2,
    HVCamFormatRGB24
} HVCAM_PIXEL_FORMAT;

// 【自定义业务】随机生成的测试图案类型（想新增图案直接在这里加枚举并在 pattern.c 实现）
typedef enum _HVCAM_PATTERN_TYPE {
    HVCamPatternCrosshair = 0,   // 全屏十字准星 + 刻度线 + 脉动中心框
    HVCamPatternCircles,         // 动态扩散同心圆环
    HVCamPatternReticle,         // 光学靶标（双圆环 + 十字准星）
    HVCamPatternCheckerboard,    // 滚动棋盘格 + 移动圆点
    HVCamPatternColorBars,       // SMPTE 8 色标准彩条 + 扫描横条
    HVCamPatternDiamondGrid,     // 菱形对角网格
    HVCamPatternCount            // 哨兵值：图案总数
} HVCAM_PATTERN_TYPE;

// 【自定义业务】同时缓存 RGB 与 YUV 两种色彩空间的颜色值
// 这样渲染 NV12 / YUY2 / RGB24 时直接查表，不需要对每个像素做色彩空间转换乘法
typedef struct _HVCAM_COLOR {
    UCHAR R;
    UCHAR G;
    UCHAR B;
    UCHAR Y;
    UCHAR U;
    UCHAR V;
} HVCAM_COLOR, *PHVCAM_COLOR;

// 【自定义业务】随机图案生成器的运行时状态
typedef struct _HVCAM_PATTERN_STATE {
    ULONGLONG          PrngState;          // 伪随机数种子状态（xorshift64*）
    HVCAM_PATTERN_TYPE CurrentPattern;     // 当前正在显示的图案类型
    ULONG              FramesUntilSwitch;  // 距离下一次随机切换图案还剩多少帧
    ULONG              AnimStep;           // 动画步进计数器（每生成一帧 +1）
    ULONG              Param1;             // 图案随机参数 1（例如圆环间距 / 棋盘格大小）
    ULONG              Param2;             // 图案随机参数 2（例如线条粗细）
    HVCAM_COLOR        BgColor;            // 当前背景色
    HVCAM_COLOR        FgColor;            // 当前前景主色
    HVCAM_COLOR        AccentColor;        // 当前点缀高亮色
} HVCAM_PATTERN_STATE, *PHVCAM_PATTERN_STATE;

// ----------------------------------------------------------------------------
// 【自定义业务】每个视频采集 Pin 的私有上下文结构体（挂载在 AVStream 的 Pin->Context 上）
//
// AVStream 框架允许每个 KSPIN 挂一个 void* Context 指针，用来存放驱动自己的私有数据。
// 我们把内核定时器、DPC、当前视频格式、统计计数和图案状态全放在这个结构体里。
// 【内核注意】因为 FrameTimer 和 FrameDpc 会在 DISPATCH_LEVEL 被内核访问，
// 所以整个 HVCAM_PIN_CONTEXT 必须从 NonPagedPoolNx（非分页内存）分配！
// ----------------------------------------------------------------------------
typedef struct _HVCAM_PIN_CONTEXT {
    // --- 与 Windows 内核 / AVStream 交互的句柄和同步对象 ---
    PKSPIN              Pin;               // 指向所属的 AVStream Pin 对象（框架创建）
    PIKSREFERENCECLOCK  Clock;             // 可选的 KS 参考时钟接口（DirectShow 会提供，MF 下通常为 NULL）
    KTIMER              FrameTimer;        // 内核周期定时器（按 30fps 间隔触发）
    KDPC                FrameDpc;          // 定时器到期时执行的延迟过程调用（DPC）
    volatile LONG       Running;           // 原子运行标志：1=正在推流，0=已停止（用 Interlocked* 操作防竞态）

    // --- 当前协商好的视频输出格式（由 SetDataFormat / PinCreate 解析填充） ---
    HVCAM_PIXEL_FORMAT  PixelFormat;       // NV12 / YUY2 / RGB24
    ULONG               Width;             // 图像宽度（像素）
    ULONG               Height;            // 图像高度（像素）
    ULONG               ImageSize;         // 单帧总字节数
    LONGLONG            FrameInterval;     // 帧间隔（100ns 单位，默认 333333 = 30fps）
    BOOLEAN             TopDown;           // TRUE=从上到下存储；FALSE=倒置存储（RGB24 经典正高度格式）

    // --- 帧统计信息（写入 KS_FRAME_INFO 上报给系统） ---
    LONGLONG            FrameNumber;       // 已成功输出的总帧数
    LONGLONG            DroppedFrames;     // 因上层未及时提供缓冲区而丢弃的帧数

    // --- 我们的随机测试图案状态 ---
    HVCAM_PATTERN_STATE Pattern;
} HVCAM_PIN_CONTEXT, *PHVCAM_PIN_CONTEXT;

// ----------------------------------------------------------------------------
// 【框架必填】跨文件引用的 AVStream 静态描述符表
//   - HVCamFilterDescriptor 定义在 src/filter.c，由 src/driver.c 注册到设备
//   - HVCamPinDescriptors   定义在 src/pin.c，被 src/filter.c 引用
// ----------------------------------------------------------------------------
extern const KSFILTER_DESCRIPTOR HVCamFilterDescriptor;
extern const KSPIN_DESCRIPTOR_EX HVCamPinDescriptors[1];

// ----------------------------------------------------------------------------
// 【自定义业务】随机图案生成器函数声明（实现在 src/pattern.c）
// ----------------------------------------------------------------------------
VOID
HVCamPatternInit(
    _Out_ PHVCAM_PATTERN_STATE State
    );

VOID
HVCamPatternAdvance(
    _Inout_ PHVCAM_PATTERN_STATE State
    );

VOID
HVCamPatternRender(
    _In_ const HVCAM_PATTERN_STATE* State,
    _Out_writes_bytes_(BufferSize) PUCHAR Buffer,
    _In_ ULONG BufferSize,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ HVCAM_PIXEL_FORMAT Format,
    _In_ BOOLEAN TopDown
    );
