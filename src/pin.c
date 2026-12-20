// ============================================================================
// src/pin.c - 视频采集引脚（KSPIN）实现：格式声明、协商、状态机、定时推流
//
// 【给新手的 Pin 完整工作流（当你在相机 App 里打开摄像头时，Windows 依次做这些事）】
//   步骤 1 [枚举格式] : 系统读取 g_CapturePinDataRanges，得知相机支持 NV12/YUY2/RGB24 及分辨率。
//   步骤 2 [格式协商] : 系统调用 HVCamPinIntersectHandler，双方敲定具体用哪种分辨率/格式/帧率。
//   步骤 3 [设定格式] : 系统调用 HVCamPinSetDataFormat（注意此时 Pin 还没 Create！Context 为 NULL）。
//   步骤 4 [创建引脚] : 系统调用 HVCamPinCreate，我们申请私有上下文并初始化定时器、DPC、随机数。
//   步骤 5 [状态流转] : 系统依次通过 HVCamPinSetDeviceState 切换状态：
//                       KSSTATE_STOP -> KSSTATE_ACQUIRE -> KSSTATE_PAUSE -> KSSTATE_RUN
//   步骤 6 [定时出图] : 进入 KSSTATE_RUN 后，周期定时器每 33ms 触发一次 DPC (HVCamFrameTimerDpc)，
//                       DPC 调用 KsPinAttemptProcessing 唤醒 AVStream 工作线程执行 HVCamPinProcess，
//                       把随机图案画进系统提供的视频帧缓冲区并交还给上层应用！
//   步骤 7 [停止关闭] : 关闭摄像头时状态退回 PAUSE -> STOP（停止定时器并等待 DPC 排空），
//                       最后调用 HVCamPinClose 释放内存。
// ============================================================================

#include "hvcam.h"

// 【框架规范 / 自定义实例】实例化 hvcam.h 中声明的 3 个视频格式子类型 GUID 常量
const GUID HVCAM_SUBTYPE_NV12  = { STATIC_HVCAM_SUBTYPE_NV12 };
const GUID HVCAM_SUBTYPE_YUY2  = { STATIC_HVCAM_SUBTYPE_YUY2 };
const GUID HVCAM_SUBTYPE_RGB24 = { STATIC_HVCAM_SUBTYPE_RGB24 };

// ----------------------------------------------------------------------------
// 【自定义辅助宏 + 框架必填结构体】
// 用来批量生成 WDK 定义的 KS_DATARANGE_VIDEO 结构体（视频能力描述表）。
// 结构体内部每个字段的名称和顺序都是 WDK ksmedia.h 严格规定的；
// 我们用宏来避免手写 5 遍几百行重复代码。
// ----------------------------------------------------------------------------
#define DEFINE_HVCAM_VIDEO_RANGE(Name, SubTypeMacro, WidthVal, HeightVal, BppVal, FourCcVal, ImageSizeVal) \
static const KS_DATARANGE_VIDEO Name = { \
    /* 1. DataRange (KSDATARANGE 头部：告诉系统“这是视频流 + 具体像素格式”) */ \
    { \
        sizeof(KS_DATARANGE_VIDEO),                 /* FormatSize : 本结构体的总字节大小 */ \
        0,                                          /* Flags      : 保留填 0 */ \
        (ImageSizeVal),                             /* SampleSize : 一帧图像的字节数 */ \
        0,                                          /* Reserved   : 保留填 0 */ \
        { STATIC_KSDATAFORMAT_TYPE_VIDEO },         /* MajorFormat: 主类型 = 视频 */ \
        { SubTypeMacro },                           /* SubFormat  : 子类型 = NV12 / YUY2 / RGB24 */ \
        { STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO } /* Specifier  : 后面的详细格式是 KS_VIDEOINFOHEADER */ \
    }, \
    TRUE,  /* bFixedSizeSamples    : TRUE 表示每帧大小固定（未压缩原始帧都是固定大小） */ \
    FALSE, /* bTemporalCompression : FALSE 表示没有帧间压缩（不是 H.264 这种 I/P/B 帧） */ \
    0,     /* StreamDescriptionFlags */ \
    0,     /* MemoryAllocationFlags */ \
    /* 2. ConfigCaps (KS_VIDEO_STREAM_CONFIG_CAPS：分辨率裁剪、缩放、帧率、码率范围) */ \
    { \
        { STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO }, \
        KS_AnalogVideo_None,                 /* 非模拟电视信号 */ \
        { (WidthVal), (HeightVal) },         /* InputSize       : 传感器原始尺寸 */ \
        { (WidthVal), (HeightVal) },         /* MinCroppingSize : 最小裁剪尺寸（不支持裁剪则等于原尺寸） */ \
        { (WidthVal), (HeightVal) },         /* MaxCroppingSize : 最大裁剪尺寸 */ \
        1, 1, 1, 1,                          /* 裁剪步进与对齐 */ \
        { (WidthVal), (HeightVal) },         /* MinOutputSize   : 最小输出尺寸 */ \
        { (WidthVal), (HeightVal) },         /* MaxOutputSize   : 最大输出尺寸 */ \
        1, 1,                                /* 输出步进 */ \
        0, 0, 0, 0,                          /* 无硬件缩放抽头 */ \
        HVCAM_MIN_FRAME_INTERVAL,            /* MinFrameInterval: 最短帧间隔（333333 = 30fps） */ \
        HVCAM_MAX_FRAME_INTERVAL,            /* MaxFrameInterval: 最长帧间隔（1000000 = 10fps） */ \
        (LONG)((ImageSizeVal) * 8 * 10),     /* MinBitsPerSecond: 10fps 码率（bit/s） */ \
        (LONG)((ImageSizeVal) * 8 * 30)      /* MaxBitsPerSecond: 30fps 码率（bit/s） */ \
    }, \
    /* 3. VideoInfoHeader (KS_VIDEOINFOHEADER：默认输出格式的详细位图头) */ \
    { \
        { 0, 0, (WidthVal), (HeightVal) },   /* rcSource        : 源矩形 */ \
        { 0, 0, (WidthVal), (HeightVal) },   /* rcTarget        : 目标矩形 */ \
        (DWORD)((ImageSizeVal) * 8 * 30),    /* dwBitRate       : 默认 30fps 码率 */ \
        0,                                   /* dwBitErrorRate  : 误码率 0 */ \
        HVCAM_DEFAULT_FRAME_INTERVAL,        /* AvgTimePerFrame : 默认帧间隔 30fps */ \
        /* bmiHeader (KS_BITMAPINFOHEADER：和 BMP 图片头几乎一样！) */ \
        { \
            sizeof(KS_BITMAPINFOHEADER),     /* biSize          : 40 字节 */ \
            (WidthVal),                      /* biWidth         : 宽 */ \
            (HeightVal),                     /* biHeight        : 高（正数对 RGB24 表示上下倒置，对 YUV 为正序） */ \
            1,                               /* biPlanes        : 固定为 1 */ \
            (BppVal),                        /* biBitCount      : 每像素位数（NV12=12, YUY2=16, RGB24=24） */ \
            (FourCcVal),                     /* biCompression   : FourCC 编码或 KS_BI_RGB(0) */ \
            (ImageSizeVal),                  /* biSizeImage     : 单帧总字节数 */ \
            0, 0, 0, 0                       /* 分辨率/调色板字段，均填 0 */ \
        } \
    } \
}

// ----------------------------------------------------------------------------
// 【自定义业务】对外宣称的 5 种视频格式列表（可按需增减分辨率）
// 排在最前面的格式优先级较高，Win10 相机应用通常会优先选中 NV12。
// ----------------------------------------------------------------------------
DEFINE_HVCAM_VIDEO_RANGE(
    g_FormatNV12_640x480,
    STATIC_HVCAM_SUBTYPE_NV12,
    HVCAM_WIDTH_VGA,
    HVCAM_HEIGHT_VGA,
    12,
    HVCAM_FOURCC_NV12,
    (HVCAM_WIDTH_VGA * HVCAM_HEIGHT_VGA * 3 / 2)
    );

DEFINE_HVCAM_VIDEO_RANGE(
    g_FormatNV12_1280x720,
    STATIC_HVCAM_SUBTYPE_NV12,
    HVCAM_WIDTH_HD,
    HVCAM_HEIGHT_HD,
    12,
    HVCAM_FOURCC_NV12,
    (HVCAM_WIDTH_HD * HVCAM_HEIGHT_HD * 3 / 2)
    );

DEFINE_HVCAM_VIDEO_RANGE(
    g_FormatYUY2_640x480,
    STATIC_HVCAM_SUBTYPE_YUY2,
    HVCAM_WIDTH_VGA,
    HVCAM_HEIGHT_VGA,
    16,
    HVCAM_FOURCC_YUY2,
    (HVCAM_WIDTH_VGA * HVCAM_HEIGHT_VGA * 2)
    );

DEFINE_HVCAM_VIDEO_RANGE(
    g_FormatYUY2_1280x720,
    STATIC_HVCAM_SUBTYPE_YUY2,
    HVCAM_WIDTH_HD,
    HVCAM_HEIGHT_HD,
    16,
    HVCAM_FOURCC_YUY2,
    (HVCAM_WIDTH_HD * HVCAM_HEIGHT_HD * 2)
    );

DEFINE_HVCAM_VIDEO_RANGE(
    g_FormatRGB24_640x480,
    STATIC_HVCAM_SUBTYPE_RGB24,
    HVCAM_WIDTH_VGA,
    HVCAM_HEIGHT_VGA,
    24,
    KS_BI_RGB,
    (HVCAM_WIDTH_VGA * HVCAM_HEIGHT_VGA * 3)
    );

// 【框架必填】数据范围指针数组，挂接到 KSPIN_DESCRIPTOR_EX 里供系统枚举
static const PKSDATARANGE g_CapturePinDataRanges[] = {
    (PKSDATARANGE)&g_FormatNV12_640x480,
    (PKSDATARANGE)&g_FormatNV12_1280x720,
    (PKSDATARANGE)&g_FormatYUY2_640x480,
    (PKSDATARANGE)&g_FormatYUY2_1280x720,
    (PKSDATARANGE)&g_FormatRGB24_640x480
};

// ----------------------------------------------------------------------------
// 【框架必填】帧缓冲区分配要求（KSALLOCATOR_FRAMING_EX）
// DECLARE_SIMPLE_FRAMING_EX 是 WDK ks.h 提供的标准宏，用来告诉系统/上层应用：
//   - 需要什么类型的内存（普通系统内存，PREFERENCES_ONLY 表示允许上层直接传用户态内存进来）
//   - 建议同时循环使用几块帧缓存（这里设为 4 块）
//   - 每块缓存的最小/最大字节范围（实际选定分辨率后会在 HVCamUpdatePinFraming 里精确修改）
// ----------------------------------------------------------------------------
DECLARE_SIMPLE_FRAMING_EX(
    g_CapturePinAllocatorFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY |
    KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    4,                                           // 帧队列深度 = 4 帧
    FILE_LONG_ALIGNMENT,                         // 4 字节内存对齐
    HVCAM_WIDTH_VGA * HVCAM_HEIGHT_VGA * 3 / 2,  // 默认最小帧尺寸
    HVCAM_MAX_FRAME_SIZE                         // 默认最大帧尺寸
    );

// ----------------------------------------------------------------------------
// 【自定义业务】解析并校验上层传来的 KSDATAFORMAT 视频格式
// 【内核注意】永远不要信任外部传进来的结构体！必须严格检查 FormatSize、宽高、格式，
// 防止非法参数导致除零、缓冲区越界甚至蓝屏（BSOD）。
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamParseVideoFormat(
    _In_opt_ const KSDATAFORMAT* Format,
    _Out_ HVCAM_PIXEL_FORMAT* OutPixelFormat,
    _Out_ PULONG OutWidth,
    _Out_ PULONG OutHeight,
    _Out_ PULONG OutImageSize,
    _Out_ PLONGLONG OutFrameInterval,
    _Out_ PBOOLEAN OutTopDown
    )
{
    const KS_DATAFORMAT_VIDEOINFOHEADER* vidFmt;
    const KS_BITMAPINFOHEADER* bmi;
    LONG rawHeight;
    ULONG width;
    ULONG height;
    ULONG imageSize;
    HVCAM_PIXEL_FORMAT pixFmt = HVCamFormatUnknown;
    LONGLONG interval;
    BOOLEAN topDown = TRUE;

    // 1. 校验格式指针与长度是否足够容纳 KS_DATAFORMAT_VIDEOINFOHEADER
    if (Format == NULL || Format->FormatSize < sizeof(KS_DATAFORMAT_VIDEOINFOHEADER)) {
        return STATUS_INVALID_PARAMETER;
    }

    // 2. 校验主类型必须是 VIDEO，详细头必须是 VIDEOINFO
    if (!IsEqualGUID(&Format->MajorFormat, &KSDATAFORMAT_TYPE_VIDEO) ||
        !IsEqualGUID(&Format->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        return STATUS_NO_MATCH;
    }

    vidFmt = (const KS_DATAFORMAT_VIDEOINFOHEADER*)Format;
    bmi = &vidFmt->VideoInfoHeader.bmiHeader;

    if (bmi->biWidth <= 0 || bmi->biHeight == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    width = (ULONG)bmi->biWidth;
    rawHeight = bmi->biHeight;
    height = (ULONG)((rawHeight < 0) ? -rawHeight : rawHeight);

    // 3. 只接受我们对外声明过的两种分辨率（640x480 或 1280x720）
    if (!((width == HVCAM_WIDTH_VGA && height == HVCAM_HEIGHT_VGA) ||
          (width == HVCAM_WIDTH_HD  && height == HVCAM_HEIGHT_HD))) {
        return STATUS_NO_MATCH;
    }

    // 4. 按子类型 GUID 计算精确的单帧字节数与行序方向
    if (IsEqualGUID(&Format->SubFormat, &HVCAM_SUBTYPE_NV12)) {
        pixFmt = HVCamFormatNV12;
        imageSize = width * height * 3 / 2;
        topDown = TRUE;
    } else if (IsEqualGUID(&Format->SubFormat, &HVCAM_SUBTYPE_YUY2)) {
        pixFmt = HVCamFormatYUY2;
        imageSize = width * height * 2;
        topDown = TRUE;
    } else if (IsEqualGUID(&Format->SubFormat, &HVCAM_SUBTYPE_RGB24)) {
        if (width != HVCAM_WIDTH_VGA || height != HVCAM_HEIGHT_VGA) {
            return STATUS_NO_MATCH;
        }
        pixFmt = HVCamFormatRGB24;
        // BMP / RGB24 规范要求每行字节数向 4 字节对齐
        imageSize = (((width * 3) + 3) & ~3UL) * height;
        // RGB24 规定：biHeight > 0 表示从下往上存（倒置），biHeight < 0 表示从上往下存
        topDown = (rawHeight < 0) ? TRUE : FALSE;
    } else {
        return STATUS_NO_MATCH;
    }

    // 5. 校验帧间隔，超出支持范围则回退到默认 30fps
    interval = vidFmt->VideoInfoHeader.AvgTimePerFrame;
    if (interval < HVCAM_MIN_FRAME_INTERVAL || interval > HVCAM_MAX_FRAME_INTERVAL) {
        interval = HVCAM_DEFAULT_FRAME_INTERVAL;
    }

    *OutPixelFormat   = pixFmt;
    *OutWidth         = width;
    *OutHeight        = height;
    *OutImageSize     = imageSize;
    *OutFrameInterval = interval;
    *OutTopDown       = topDown;
    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【自定义业务 / 内核注意】安全停止周期定时器并排空所有在途 DPC
//
// 【为什么必须做这三步？这是驱动防蓝屏(BSOD)的经典套路】
//   1. InterlockedExchange(&Ctx->Running, 0)：用原子操作立刻通知 DPC “别再推流了”。
//   2. KeCancelTimer：把尚未到期的定时器从内核队列移除。
//   3. KeFlushQueuedDpcs：如果某个 CPU 核心上 DPC 恰好“已经到期正在跑”，
//      KeCancelTimer 拦不住它！KeFlushQueuedDpcs 会等待所有 CPU 上已入队的 DPC
//      全部执行完毕才返回。这样后面释放 Ctx 内存时绝不会发生 Use-After-Free 蓝屏！
//   注：KeFlushQueuedDpcs 只能在 PASSIVE_LEVEL 调用。
// ----------------------------------------------------------------------------
static
VOID
HVCamStopStreamingTimer(
    _Inout_ PHVCAM_PIN_CONTEXT Ctx
    )
{
    InterlockedExchange(&Ctx->Running, 0);
    KeCancelTimer(&Ctx->FrameTimer);
    KeFlushQueuedDpcs();
}

// ----------------------------------------------------------------------------
// 【框架规范】内核定时器 DPC 回调函数（Deferred Procedure Call）
// 函数签名由 WDK KDEFERRED_ROUTINE 固定规定。
//
// 【内核注意 - IRQL 中断级别】
//   - DPC 运行在 DISPATCH_LEVEL（高优先级中断上下文），不能阻塞、不能访问分页内存、
//     也不能耗时太久（否则触发 DPC_WATCHDOG_VIOLATION 蓝屏）。
//   - 因此我们不在 DPC 里直接画图，而是调用 KsPinAttemptProcessing(ctx->Pin, TRUE)，
//     让 AVStream 框架把真正的画图函数 HVCamPinProcess 投递到系统工作线程（PASSIVE_LEVEL）去跑！
// ----------------------------------------------------------------------------
static
VOID
HVCamFrameTimerDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext, // 即 KeInitializeDpc 时传入的 ctx
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2
    )
{
    PHVCAM_PIN_CONTEXT ctx = (PHVCAM_PIN_CONTEXT)DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (ctx == NULL) {
        return;
    }

    // 原子检查：如果已经停止推流，直接退出
    if (InterlockedCompareExchange(&ctx->Running, 1, 1) == 0) {
        return;
    }

    // 【框架API】通知 AVStream：定时器到点啦，请异步调度一次 PinProcess 生成一帧！
    // 第 2 个参数 Asynchronous = TRUE 表示投递到异步工作线程执行。
    KsPinAttemptProcessing(ctx->Pin, TRUE);
}

// ----------------------------------------------------------------------------
// 【框架必填】格式交集协商回调（PFNKSINTERSECTHANDLEREX）
// 函数签名由 WDK ks.h 严格规定，响应 KSPROPERTY_PIN_DATAINTERSECTION 请求。
//
// 【框架协议（非常重要！）】
// 当上层应用（Media Foundation / DirectShow）挑选分辨率时，系统会依次拿上层想要的
// DataRange 和我们声明的 MatchingDataRange 配对，然后分【两步】调用本函数：
//   第 1 次调用：DataBufferSize == 0，系统只是问“最终协商好的格式结构体需要多大字节？”
//               此时我们必须把大小写进 *DataSize，并返回 STATUS_BUFFER_OVERFLOW！（不是错误！）
//   第 2 次调用：系统按刚才的大小申请好内存 Data，再次调用我们，把协商结果拷进 Data 并返回 STATUS_SUCCESS。
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamPinIntersectHandler(
    _In_ PVOID Context,
    _In_ PIRP Irp,
    _In_ PKSP_PIN Pin,
    _In_ PKSDATARANGE DataRange,          // 上层调用者期望的格式范围
    _In_ PKSDATARANGE MatchingDataRange,  // 我们 g_CapturePinDataRanges 中初步匹配到的那一项
    _In_ ULONG DataBufferSize,            // 输出缓冲区 Data 的大小（第 1 次探测时为 0）
    _Out_writes_bytes_to_opt_(DataBufferSize, *DataSize) PVOID Data,
    _Out_ PULONG DataSize                 // 返回实际需要或实际写入的字节数
    )
{
    const KS_DATARANGE_VIDEO* descRange;
    const KS_DATARANGE_VIDEO* callerRange;
    PKS_DATAFORMAT_VIDEOINFOHEADER outFmt;
    const ULONG formatSize = sizeof(KS_DATAFORMAT_VIDEOINFOHEADER);

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(Pin);

    if (MatchingDataRange == NULL || MatchingDataRange->FormatSize < sizeof(KS_DATARANGE_VIDEO)) {
        return STATUS_NO_MATCH;
    }

    descRange = (const KS_DATARANGE_VIDEO*)MatchingDataRange;

    // 校验格式说明符必须是 VIDEOINFO（或者通配符 WILDCARD）
    if (!IsEqualGUID(&DataRange->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO) &&
        !IsEqualGUID(&DataRange->Specifier, &KSDATAFORMAT_SPECIFIER_WILDCARD)) {
        return STATUS_NO_MATCH;
    }

    // 如果上层明确指定了想要的分辨率（宽高非 0），则必须和当前候选项完全一致
    if (DataRange->FormatSize >= sizeof(KS_DATARANGE_VIDEO) &&
        IsEqualGUID(&DataRange->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        callerRange = (const KS_DATARANGE_VIDEO*)DataRange;
        if (callerRange->VideoInfoHeader.bmiHeader.biWidth != 0 &&
            callerRange->VideoInfoHeader.bmiHeader.biHeight != 0) {
            LONG reqH = callerRange->VideoInfoHeader.bmiHeader.biHeight;
            if (reqH < 0) {
                reqH = -reqH;
            }
            if (callerRange->VideoInfoHeader.bmiHeader.biWidth != descRange->VideoInfoHeader.bmiHeader.biWidth ||
                reqH != descRange->VideoInfoHeader.bmiHeader.biHeight) {
                return STATUS_NO_MATCH;
            }
        }
    }

    // 【框架协议】第 1 阶段：探测输出缓冲区大小，固定返回 STATUS_BUFFER_OVERFLOW
    if (DataBufferSize == 0) {
        *DataSize = formatSize;
        return STATUS_BUFFER_OVERFLOW;
    }

    if (DataBufferSize < formatSize) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    // 【框架协议】第 2 阶段：把敲定后的 KS_DATAFORMAT_VIDEOINFOHEADER 填入输出缓冲区
    outFmt = (PKS_DATAFORMAT_VIDEOINFOHEADER)Data;
    RtlZeroMemory(outFmt, formatSize);

    outFmt->DataFormat = descRange->DataRange;
    outFmt->DataFormat.FormatSize = formatSize;
    outFmt->VideoInfoHeader = descRange->VideoInfoHeader;

    // 如果上层请求的帧率落在我们支持的区间 [10fps, 30fps] 内，就尊重上层的帧率选择
    if (DataRange->FormatSize >= sizeof(KS_DATARANGE_VIDEO) &&
        IsEqualGUID(&DataRange->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        LONGLONG reqInterval = ((const KS_DATARANGE_VIDEO*)DataRange)->VideoInfoHeader.AvgTimePerFrame;
        if (reqInterval >= descRange->ConfigCaps.MinFrameInterval &&
            reqInterval <= descRange->ConfigCaps.MaxFrameInterval) {
            outFmt->VideoInfoHeader.AvgTimePerFrame = reqInterval;
        }
    }

    *DataSize = formatSize;
    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【框架套路】根据当前选中的分辨率，动态修改这个 Pin 实例的帧缓存大小要求
//
// 【为什么要调用 KsEdit？】
// 静态定义的 HVCamPinDescriptors 和 g_CapturePinAllocatorFraming 是 const 全局只读表，
// 不能直接修改！调用 AVStream 提供的 KsEdit 会自动把结构体克隆一份放进该 Pin 的 Object Bag
// （对象袋）里变成可写副本，并且 Pin 销毁时 ks.sys 会自动帮你释放，完全不用担心内存泄漏！
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamUpdatePinFraming(
    _In_ PKSPIN Pin,
    _In_ ULONG ImageSize
    )
{
    NTSTATUS status;
    PKSALLOCATOR_FRAMING_EX framing;

    // 1. 克隆 Pin->Descriptor 为可写副本
    status = KsEdit(Pin, &Pin->Descriptor, HVCAM_POOL_TAG);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    // 2. 克隆 Pin->Descriptor->AllocatorFraming 为可写副本
    status = KsEdit(Pin, &Pin->Descriptor->AllocatorFraming, HVCAM_POOL_TAG);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    // 3. 把最小/最大帧尺寸精确设置为当前格式的单帧字节数（如 NV12 720p = 1,382,400 字节）
    framing = (PKSALLOCATOR_FRAMING_EX)Pin->Descriptor->AllocatorFraming;
    framing->FramingItem[0].Frames = 4;
    framing->FramingItem[0].PhysicalRange.MinFrameSize = ImageSize;
    framing->FramingItem[0].PhysicalRange.MaxFrameSize = ImageSize;
    framing->FramingItem[0].PhysicalRange.Stepping = 0;
    framing->FramingItem[0].FramingRange.Range.MinFrameSize = ImageSize;
    framing->FramingItem[0].FramingRange.Range.MaxFrameSize = ImageSize;
    framing->FramingItem[0].FramingRange.Range.Stepping = 0;

    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【框架必填】KSPIN_DISPATCH::SetDataFormat 回调（设置/切换视频格式）
//
// 【新手巨坑提醒！】
// AVStream 会在调用 HVCamPinCreate【之前】就先调用一次 SetDataFormat（此时 OldFormat == NULL）！
// 所以在这个函数执行时，Pin->Context 很可能是 NULL！千万不能不判空就直接访问 Pin->Context！
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamPinSetDataFormat(
    _In_ PKSPIN Pin,
    _In_opt_ PKSDATAFORMAT OldFormat,
    _In_opt_ PKSMULTIPLE_ITEM OldAttributeList,
    _In_ const KSDATARANGE* DataRange,
    _In_opt_ const KSATTRIBUTE_LIST* AttributeRange
    )
{
    NTSTATUS status;
    HVCAM_PIXEL_FORMAT pixFmt;
    ULONG width;
    ULONG height;
    ULONG imageSize;
    LONGLONG interval;
    BOOLEAN topDown;
    PHVCAM_PIN_CONTEXT ctx;

    UNREFERENCED_PARAMETER(OldFormat);
    UNREFERENCED_PARAMETER(OldAttributeList);
    UNREFERENCED_PARAMETER(DataRange);
    UNREFERENCED_PARAMETER(AttributeRange);

    // 框架在调用本回调前，已经把建议的新格式填到了 Pin->ConnectionFormat 里
    status = HVCamParseVideoFormat(
        Pin->ConnectionFormat,
        &pixFmt,
        &width,
        &height,
        &imageSize,
        &interval,
        &topDown
        );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    // 【框架规范】告诉 AVStream：每个视频帧的流头（KSSTREAM_HEADER）后面要紧跟一个
    // 扩展结构 KS_FRAME_INFO（记录帧号、丢帧数等视频专用元数据）。
    // 必须在进入 KSSTATE_ACQUIRE 之前设置好这个大小！
    Pin->StreamHeaderSize = sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO);

    // 按当前分辨率更新帧缓存大小要求
    status = HVCamUpdatePinFraming(Pin, imageSize);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    // 如果是 Pin 创建之后的动态格式切换（Pin->Context != NULL），同步更新上下文里的缓存参数
    ctx = (PHVCAM_PIN_CONTEXT)Pin->Context;
    if (ctx != NULL) {
        ctx->PixelFormat   = pixFmt;
        ctx->Width         = width;
        ctx->Height        = height;
        ctx->ImageSize     = imageSize;
        ctx->FrameInterval = interval;
        ctx->TopDown       = topDown;
    }

    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【框架必填】KSPIN_DISPATCH::Create 回调（创建视频采集 Pin 实例）
// 调用时机：上层应用打开视频采集流时调用（运行在 PASSIVE_LEVEL）。
// 我们在这里申请私有上下文、初始化内核定时器和随机图案状态。
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamPinCreate(
    _In_ PKSPIN Pin,
    _In_ PIRP Irp
    )
{
    NTSTATUS status;
    PHVCAM_PIN_CONTEXT ctx;

    UNREFERENCED_PARAMETER(Irp);

    // 【内核注意】内核里没有 malloc()，统一用 ExAllocatePoolWithTag 申请内存。
    // 必须用 NonPagedPoolNx（非分页且不可执行的内核内存），因为定时器和 DPC 会在高 IRQL 访问它！
    ctx = (PHVCAM_PIN_CONTEXT)ExAllocatePoolWithTag(
        NonPagedPoolNx,
        sizeof(HVCAM_PIN_CONTEXT),
        HVCAM_POOL_TAG
        );
    if (ctx == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // 内核内存不是默认清零的，先用 RtlZeroMemory 全部清零（相当于 memset(ctx, 0, ...)）
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Pin = Pin;

    // 【内核API】初始化内核定时器对象和 DPC 对象（把 ctx 作为回调参数绑进去）
    KeInitializeTimer(&ctx->FrameTimer);
    KeInitializeDpc(&ctx->FrameDpc, HVCamFrameTimerDpc, ctx);

    // 【自定义业务】初始化随机测试图案生成器（用高精度计数器播种）
    HVCamPatternInit(&ctx->Pattern);

    Pin->StreamHeaderSize = sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO);

    // 解析当前连接格式保存到 ctx
    status = HVCamParseVideoFormat(
        Pin->ConnectionFormat,
        &ctx->PixelFormat,
        &ctx->Width,
        &ctx->Height,
        &ctx->ImageSize,
        &ctx->FrameInterval,
        &ctx->TopDown
        );
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(ctx, HVCAM_POOL_TAG);
        return status;
    }

    status = HVCamUpdatePinFraming(Pin, ctx->ImageSize);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(ctx, HVCAM_POOL_TAG);
        return status;
    }

    // 把私有上下文挂到 AVStream Pin 上，后续所有回调都通过 Pin->Context 拿回它
    Pin->Context = ctx;
    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【框架必填】KSPIN_DISPATCH::Close 回调（关闭视频采集 Pin 实例）
// 调用时机：上层应用关闭摄像头时调用（PASSIVE_LEVEL）。
// 必须停掉定时器、排空 DPC、释放时钟接口、释放私有上下文内存（谁申请谁释放）。
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamPinClose(
    _In_ PKSPIN Pin,
    _In_ PIRP Irp
    )
{
    PHVCAM_PIN_CONTEXT ctx = (PHVCAM_PIN_CONTEXT)Pin->Context;

    UNREFERENCED_PARAMETER(Irp);

    if (ctx != NULL) {
        HVCamStopStreamingTimer(ctx);

        if (ctx->Clock != NULL) {
            // C 语言里调用 COM 风格接口需要通过 lpVtbl 函数表指针
            ctx->Clock->lpVtbl->Release(ctx->Clock);
            ctx->Clock = NULL;
        }

        Pin->Context = NULL;
        ExFreePoolWithTag(ctx, HVCAM_POOL_TAG);
    }

    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【框架必填】KSPIN_DISPATCH::SetDeviceState 回调（AVStream 推流状态机）
//
// 【框架规范】AVStream Pin 共有 4 个标准状态，按顺序逐级切换：
//   KSSTATE_STOP    (0) : 完全停止，释放资源
//   KSSTATE_ACQUIRE (1) : 获取硬件/流资源
//   KSSTATE_PAUSE   (2) : 准备就绪但暂不输出帧
//   KSSTATE_RUN     (3) : 正在全速推流！（我们只在这个状态开启周期定时器）
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamPinSetDeviceState(
    _In_ PKSPIN Pin,
    _In_ KSSTATE ToState,   // 目标状态
    _In_ KSSTATE FromState  // 之前的旧状态
    )
{
    PHVCAM_PIN_CONTEXT ctx = (PHVCAM_PIN_CONTEXT)Pin->Context;

    if (ctx == NULL) {
        return STATUS_SUCCESS;
    }

    // 1. 只要离开 RUN 状态（如 RUN -> PAUSE），立刻停止定时器并等待在途 DPC 结束
    if (FromState == KSSTATE_RUN && ToState != KSSTATE_RUN) {
        HVCamStopStreamingTimer(ctx);
    }

    // 2. 进入 RUN 状态（如 PAUSE -> RUN），尝试获取参考时钟并启动周期定时器
    if (ToState == KSSTATE_RUN && FromState != KSSTATE_RUN) {
        LARGE_INTEGER dueTime;
        LONG periodMs;

        // 尝试向框架查询是否绑定了 KS 参考时钟（DirectShow 通常有，Media Foundation 通常没有）
        if (ctx->Clock == NULL) {
            (VOID)KsPinGetReferenceClockInterface(Pin, &ctx->Clock);
        }

        // 把 100ns 单位的帧间隔换算成毫秒周期（333333 / 10000 = 33 ms）
        periodMs = (LONG)(ctx->FrameInterval / 10000LL);
        if (periodMs < 15) {
            periodMs = 33;
        }

        // 【内核API规则】KeSetTimerEx 的 DueTime 传入负数表示“相对当前时间的多久后首次触发”
        dueTime.QuadPart = -ctx->FrameInterval;
        InterlockedExchange(&ctx->Running, 1);
        KeSetTimerEx(&ctx->FrameTimer, dueTime, periodMs, &ctx->FrameDpc);
    }

    // 3. 退回 STOP 状态：清理定时器、释放时钟接口、重置帧计数器
    if (ToState == KSSTATE_STOP) {
        HVCamStopStreamingTimer(ctx);

        if (ctx->Clock != NULL) {
            ctx->Clock->lpVtbl->Release(ctx->Clock);
            ctx->Clock = NULL;
        }

        ctx->FrameNumber = 0;
        ctx->DroppedFrames = 0;
    }

    return STATUS_SUCCESS;
}

// ----------------------------------------------------------------------------
// 【框架必填】KSPIN_DISPATCH::Process 回调（核心出图函数！）
//
// 调用时机：每次 33ms 定时器 DPC 调用 KsPinAttemptProcessing(Pin, TRUE) 后，
//          AVStream 会在后台工作线程（PASSIVE_LEVEL）调用本函数生成一帧视频。
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamPinProcess(
    _In_ PKSPIN Pin
    )
{
    PHVCAM_PIN_CONTEXT ctx = (PHVCAM_PIN_CONTEXT)Pin->Context;
    PKSSTREAM_POINTER leading;
    PKSSTREAM_HEADER header;

    if (ctx == NULL || InterlockedCompareExchange(&ctx->Running, 1, 1) == 0) {
        return STATUS_PENDING;
    }

    // 【框架API】获取“前沿流指针”（Leading Edge Stream Pointer）并锁定。
    // 通俗理解：向 AVStream 队列要一块“上层应用递进来的空画布（视频帧缓冲区）”。
    // 如果上层暂时没递新缓冲区进来，leading 会返回 NULL，我们记一次丢帧并等下次定时器。
    leading = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
    if (leading == NULL) {
        ctx->DroppedFrames++;
        return STATUS_PENDING;
    }

    // leading->StreamHeader 是本帧的元数据头，leading->OffsetOut.Data 是像素数据首地址
    header = leading->StreamHeader;

    // 防御性检查：确保这块画布非空且容量足够装下一整帧图像
    if (leading->OffsetOut.Data == NULL || leading->OffsetOut.Remaining < ctx->ImageSize) {
        header->DataUsed = 0;
        KsStreamPointerUnlock(leading, TRUE);
        ctx->DroppedFrames++;
        return STATUS_PENDING;
    }

    // 【自定义业务】推进动画/随机切换图案，并直接把像素画进 leading->OffsetOut.Data！
    HVCamPatternAdvance(&ctx->Pattern);
    HVCamPatternRender(
        &ctx->Pattern,
        leading->OffsetOut.Data,
        leading->OffsetOut.Remaining,
        ctx->Width,
        ctx->Height,
        ctx->PixelFormat,
        ctx->TopDown
        );

    ctx->FrameNumber++;

    // 【框架必填】填写本帧的有效字节数和关键帧标记（每帧都是独立完整图像，所以是 SPLICEPOINT）
    header->DataUsed = ctx->ImageSize;
    header->OptionsFlags = KSSTREAM_HEADER_OPTIONSF_SPLICEPOINT;

    // 【框架规范 / 实战踩坑总结！】
    // 只有当存在 KS 参考时钟（ctx->Clock != NULL，如 DirectShow）时，才填写时间戳并置 TIMEVALID。
    // 在 Windows 10 相机应用（Media Foundation / FrameServer）下 ctx->Clock 为 NULL，
    // 此时【不能】置 TIMEVALID 填从 0 开始的假时间戳（否则预览渲染器会以为帧超时几百秒而全丢导致黑屏），
    // 不置 TIMEVALID 时，系统 devproxy 会自动使用当前 QPC 时钟 MFGetSystemTime() 给帧打时间戳！
    if (ctx->Clock != NULL) {
        header->PresentationTime.Time = ctx->Clock->lpVtbl->GetTime(ctx->Clock);
        header->PresentationTime.Numerator = 1;
        header->PresentationTime.Denominator = 1;
        header->Duration = ctx->FrameInterval;
        header->OptionsFlags |= KSSTREAM_HEADER_OPTIONSF_TIMEVALID |
                                KSSTREAM_HEADER_OPTIONSF_DURATIONVALID;
    } else {
        header->PresentationTime.Time = 0;
        header->PresentationTime.Numerator = 1;
        header->PresentationTime.Denominator = 1;
        header->Duration = 0;
    }

    // 【框架必填】填写紧跟在 KSSTREAM_HEADER 后面的视频扩展头 KS_FRAME_INFO
    if (header->Size >= sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO)) {
        PKS_FRAME_INFO frameInfo = (PKS_FRAME_INFO)(header + 1);
        RtlZeroMemory(frameInfo, sizeof(KS_FRAME_INFO));
        frameInfo->ExtendedHeaderSize = sizeof(KS_FRAME_INFO);
        frameInfo->dwFrameFlags = KS_VIDEO_FLAG_FRAME; // 逐行完整帧（非隔行扫描）
        frameInfo->PictureNumber = ctx->FrameNumber;
        frameInfo->DropCount = ctx->DroppedFrames;
    }

    // 【框架API】推进输出偏移量并弹出（Eject = TRUE）这一帧！
    // 调用完这行后，AVStream 立刻把画好的缓冲区通过 IRP 完成并递交给上层相机 App 显示！
    KsStreamPointerAdvanceOffsetsAndUnlock(leading, 0, ctx->ImageSize, TRUE);

    // 【框架规范】返回 STATUS_PENDING（而不是 STATUS_SUCCESS）！
    // 返回 STATUS_PENDING 告诉 AVStream：“本次只处理这一帧，请停下来，等我下次定时器
    // 调用 KsPinAttemptProcessing 再叫我”，从而把帧率稳定控制在 30fps 而不是死循环狂刷！
    return STATUS_PENDING;
}

// ----------------------------------------------------------------------------
// 【框架必填】Pin 回调派发表（KSPIN_DISPATCH）
// 把上面实现的 6 个回调函数按 ks.h 规定的顺序填进表里，不需要的填 NULL。
// ----------------------------------------------------------------------------
static const KSPIN_DISPATCH g_CapturePinDispatch = {
    HVCamPinCreate,         // Create        : 创建 Pin
    HVCamPinClose,          // Close         : 关闭 Pin
    HVCamPinProcess,        // Process       : 生成一帧视频
    NULL,                   // Reset         : 重置流（暂不需要）
    HVCamPinSetDataFormat,  // SetDataFormat : 设置/切换分辨率和像素格式
    HVCamPinSetDeviceState, // SetDeviceState: STOP / ACQUIRE / PAUSE / RUN 状态切换
    NULL,                   // Connect       : 连接回调
    NULL,                   // Disconnect    : 断开回调
    NULL,                   // Clock         : 自定义时钟派发（我们不充当主时钟）
    NULL                    // Allocator     : 自定义分配器派发（使用系统默认分配器）
};

// ----------------------------------------------------------------------------
// 【框架必填】Pin 描述符表（KSPIN_DESCRIPTOR_EX 数组，被 filter.c 引用）
// 这是整个视频输出端口的“身份证”，定义了端口方向、数据格式、标志位和回调。
// ----------------------------------------------------------------------------
const KSPIN_DESCRIPTOR_EX HVCamPinDescriptors[1] = {
    {
        &g_CapturePinDispatch,                      // 1. 绑定上面的 Pin 回调派发表
        NULL,                                       // 2. AutomationTable（Pin 级属性表，填 NULL）
        /* 3. PinDescriptor (基础 KSPIN_DESCRIPTOR 结构) */
        {
            DEFINE_KSPIN_DEFAULT_INTERFACES,        // 使用默认接口
            DEFINE_KSPIN_DEFAULT_MEDIUMS,           // 使用默认传输介质
            SIZEOF_ARRAY(g_CapturePinDataRanges),   // 支持的格式数量（5 种）
            g_CapturePinDataRanges,                 // 指向 5 种视频格式表
            KSPIN_DATAFLOW_OUT,                     // 数据流向 = 输出（摄像头往外吐画面）
            KSPIN_COMMUNICATION_BOTH,               // 通信模式 = 既可作为源也可被连接（采集驱动标准值）
            &PINNAME_VIDEO_CAPTURE,                 // 【框架常量】Pin 分类 = 视频采集口（PIN_CATEGORY_CAPTURE）
            &PINNAME_VIDEO_CAPTURE,                 // 【框架常量】Pin 名称 GUID
            0                                       // Reserved
        },
        /* 4. Flags（关键行为标志位组合） */
        KSPIN_FLAG_DO_NOT_INITIATE_PROCESSING |     // 新缓冲区到达时不要自动调用 Process，完全听我们定时器指挥
        KSPIN_FLAG_ASYNCHRONOUS_PROCESSING |        // 允许在系统后台工作线程异步执行 Process（PASSIVE_LEVEL）
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY,       // 仅在 KSSTATE_RUN 状态下允许执行 Process
        1,                                          // InstancesPossible  : 最多同时实例化 1 个该 Pin
        0,                                          // InstancesNecessary : 滤镜启动前最少需要 0 个（按需打开）
        &g_CapturePinAllocatorFraming,              // 默认帧缓冲区分配要求
        HVCamPinIntersectHandler                    // 绑定格式协商回调函数
    }
};
