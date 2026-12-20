// ============================================================================
// src/filter.c - 滤镜层（KSFILTER）描述定义
//
// 【给新手的概念解释】
// 在 Windows AVStream 架构里：
//   - Device（设备）代表物理/虚拟硬件本身；
//   - Filter（滤镜）代表这个硬件具备的一个“多媒体功能模块”（比如一个摄像头模块、或一个麦克风模块）；
//   - Pin（引脚）代表滤镜上的数据输入/输出端口（比如视频输出口、静态拍照口）。
//
// 我们的虚拟相机是最精简、最标准的结构：1 个 Device -> 1 个 Filter -> 1 个视频输出 Pin。
// ============================================================================

#include "hvcam.h"

// ----------------------------------------------------------------------------
// 【框架必填】滤镜所属的系统功能分类表（GUID 数组）
// 这些 GUID 都是 Windows 系统预定义的，用来告诉操作系统“这个滤镜是个摄像头”：
//   - KSCATEGORY_VIDEO        : 它是视频类设备
//   - KSCATEGORY_CAPTURE      : 它是采集类设备（DirectShow / OBS / OpenCV 靠这个枚举）
//   - KSCATEGORY_VIDEO_CAMERA : 它是系统摄像头设备（Win10 自带相机 / Media Foundation 靠这个枚举）
// 注意：这 3 个 GUID 也必须同时写在 inf/HVCam.inf 的 AddInterface 里！
// ----------------------------------------------------------------------------
static const GUID g_HVCamFilterCategories[] = {
    { STATIC_KSCATEGORY_VIDEO },
    { STATIC_KSCATEGORY_CAPTURE },
    { STATIC_KSCATEGORY_VIDEO_CAMERA }
};

// ----------------------------------------------------------------------------
// 【框架必填】滤镜派发表（KSFILTER_DISPATCH）
// AVStream 有两种处理模式：
//   1. Filter-centric（滤镜中心）：由滤镜统一处理多条流（适合编解码器、混音器）
//   2. Pin-centric（引脚中心）：由每个 Pin 自己独立处理数据流（摄像头采集驱动的标准模式！）
//
// 因为我们采用 Pin-centric 模式，所以这里 Filter 的 Process 填 NULL，
// 真正的图像生成逻辑写在 src/pin.c 的 HVCamPinProcess 里。
// ----------------------------------------------------------------------------
static const KSFILTER_DISPATCH g_HVCamFilterDispatch = {
    NULL, // Create  : 打开滤镜句柄时调用（我们不需要额外初始化，填 NULL）
    NULL, // Close   : 关闭滤镜句柄时调用
    NULL, // Process : 滤镜中心处理回调（Pin 中心模式必须填 NULL）
    NULL  // Reset   : 重置滤镜回调
};

// ----------------------------------------------------------------------------
// 【框架必填】滤镜总描述符（KSFILTER_DESCRIPTOR）
// DEFINE_KSFILTER_DESCRIPTOR 和下面的 DEFINE_KSFILTER_* 都是 WDK ks.h 提供的标准宏，
// 必须严格按结构体字段顺序填写。
// ----------------------------------------------------------------------------
DEFINE_KSFILTER_DESCRIPTOR(HVCamFilterDescriptor) {
    &g_HVCamFilterDispatch,                             // 滤镜回调派发表
    NULL,                                               // AutomationTable：属性集/方法集/事件集
                                                        // （如亮度/对焦/变焦控制表；我们暂不需要，填 NULL）
    KSFILTER_DESCRIPTOR_VERSION,                        // 【框架常量】固定填 KSFILTER_DESCRIPTOR_VERSION (-1)
    0,                                                  // Flags：填 0，配合 driver.c 中的 RefString = L"GLOBAL"
    &KSNAME_Filter,                                     // 【框架常量】标准滤镜名称 GUID
    DEFINE_KSFILTER_PIN_DESCRIPTORS(HVCamPinDescriptors), // 绑定我们的 Pin 描述符数组（定义在 src/pin.c）
    DEFINE_KSFILTER_CATEGORIES(g_HVCamFilterCategories),  // 绑定上面 3 个相机分类 GUID
    DEFINE_KSFILTER_NODE_DESCRIPTORS_NULL,              // 内部拓扑节点（没有内部处理节点，用空宏）
    DEFINE_KSFILTER_DEFAULT_CONNECTIONS,                // 内部拓扑连线（使用默认直连宏）
    NULL                                                // ComponentId：可选硬件厂商标识
};
