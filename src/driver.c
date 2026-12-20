// ============================================================================
// src/driver.c - 驱动入口（DriverEntry）与设备层（KSDEVICE）注册
//
// 【给新手的整体执行流程】
// 1. 当你在设备管理器安装 ROOT\HVCam 后，Windows 内核加载 HVCam.sys 并调用 DriverEntry。
// 2. DriverEntry 把我们填好的“设备描述符” g_HVCamDeviceDescriptor 交给 AVStream 框架
//    函数 KsInitializeDriver。从此 PnP（即插即用）、电源管理、IRP 分发全部由 ks.sys 自动接管！
// 3. PnP 管理器创建好设备节点后，ks.sys 自动回调我们注册的 HVCamDeviceAdd。
// 4. 在 HVCamDeviceAdd 里，我们调用 KsCreateFilterFactory 把相机滤镜（filter.c）挂到设备上。
// ============================================================================

#include "hvcam.h"

// ----------------------------------------------------------------------------
// 【框架必填】KSDEVICE_DISPATCH::Add 回调函数
// 函数签名由 WDK 的 PFNKSDEVICECREATE 固定规定，不能修改参数类型。
// 调用时机：PnP 管理器检测到匹配 HVCam.inf 的设备（ROOT\HVCam）并完成初始化时，
//          AVStream 框架会在 PASSIVE_LEVEL 回调此函数。
// ----------------------------------------------------------------------------
static
NTSTATUS
HVCamDeviceAdd(
    _In_ PKSDEVICE Device   // 框架为我们创建的 AVStream 设备对象
    )
{
    NTSTATUS status;

    // 【框架API】KsCreateFilterFactory：把我们的相机滤镜描述符（定义在 filter.c）
    // 注册成一个“滤镜工厂”，这样上层软件每次打开摄像头时，ks.sys 就按这张蓝图创建一个滤镜实例。
    //
    // 【关键对应关系（非常容易踩坑！）】
    // 第 3 个参数 RefString 传入了 L"GLOBAL"，它必须和 inf/HVCam.inf 里的：
    //   AddInterface=%KSCATEGORY_VIDEO_CAMERA%,"GLOBAL",HVCam.Interface
    // 完全一致！系统就是靠这个 "GLOBAL" 字符串把驱动代码和 INF 里写的 FriendlyName/CLSID 关联起来的。
    status = KsCreateFilterFactory(
        Device->FunctionalDeviceObject, // FDO：功能设备对象（由 AVStream 框架创建好）
        &HVCamFilterDescriptor,         // 指向我们填写的滤镜描述符（见 src/filter.c）
        L"GLOBAL",                      // 引用字符串，必须与 HVCam.inf 中的 AddInterface 一致
        NULL,                           // 安全描述符（NULL = 使用默认安全设置）
        0,                              // 标志位（0 = 跟随设备生命周期自动清理）
        NULL,                           // 休眠回调（虚拟设备无需硬件省电逻辑）
        NULL,                           // 唤醒回调
        NULL                            // 输出滤镜工厂句柄（我们不需要保留）
        );

    return status;
}

// ----------------------------------------------------------------------------
// 【框架必填】设备派发表（KSDEVICE_DISPATCH）
// 结构体字段顺序由 WDK ks.h 严格定义。
// AVStream 会在各种设备生命周期事件（插拔、启动、停止、休眠等）发生时调用对应函数指针。
// 因为我们是纯软件虚拟相机，没有真实的 PCI/USB 硬件寄存器需要读写，
// 所以只需要实现 Add 回调来注册滤镜工厂，其余全部填 NULL 让 ks.sys 走默认处理即可！
// ----------------------------------------------------------------------------
static const KSDEVICE_DISPATCH g_HVCamDeviceDispatch = {
    HVCamDeviceAdd, // Add              : 设备添加时调用（我们在这里注册相机滤镜）
    NULL,           // Start            : 设备启动（分配硬件中断/IO 端口用，虚拟相机不需要）
    NULL,           // PostStart        : 启动后回调
    NULL,           // QueryStop        : 询问能否停止
    NULL,           // CancelStop       : 取消停止
    NULL,           // Stop             : 停止设备
    NULL,           // QueryRemove      : 询问能否卸载
    NULL,           // CancelRemove     : 取消卸载
    NULL,           // Remove           : 设备移除（AVStream 会自动释放滤镜工厂）
    NULL,           // QueryCapabilities: 查询设备能力
    NULL,           // SurpriseRemoval  : 意外拔出（如拔 USB 线）
    NULL,           // QueryPower       : 查询电源状态
    NULL,           // SetPower         : 切换电源状态（睡眠/唤醒）
    NULL            // QueryInterface   : 查询扩展接口
};

// ----------------------------------------------------------------------------
// 【框架必填】设备描述符（KSDEVICE_DESCRIPTOR）
// 这是驱动交给 KsInitializeDriver 的总入口配置表，结构体格式由 ks.h 规定。
// ----------------------------------------------------------------------------
static const KSDEVICE_DESCRIPTOR g_HVCamDeviceDescriptor = {
    &g_HVCamDeviceDispatch,         // 指向上面的设备回调派发表
    0,                              // FilterDescriptorsCount：设为 0，因为我们选择在 HVCamDeviceAdd 里
                                    // 手动调用 KsCreateFilterFactory 以显式指定 L"GLOBAL" 引用名
    NULL,                           // FilterDescriptors（Count 为 0 时填 NULL）
    KSDEVICE_DESCRIPTOR_VERSION_2,  // 【框架常量】描述符版本号（WinVista 及以上标准值 0x110）
    0                               // Flags（设备特性标志，普通驱动填 0）
};

// ----------------------------------------------------------------------------
// 【框架规范】DriverEntry 是所有 Windows 内核驱动的固定入口函数，相当于用户态的 main()。
// 注：链接选项 /ENTRY:GsDriverEntry 会先初始化栈溢出保护 cookie，然后自动跳转到这里的 DriverEntry。
// ----------------------------------------------------------------------------
DRIVER_INITIALIZE DriverEntry;

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,   // 内核分配的驱动对象，代表 HVCam.sys 本身
    _In_ PUNICODE_STRING RegistryPath   // 本驱动在注册表中的服务路径（HKLM\...\Services\HVCam）
    )
{
    // 【内核注意】开启非可执行非分页内存池（NonPagedPoolNx）支持。
    // 这是 Windows 8/10 推荐的安全规范，配合 hvcam.h/vcxproj 中的 POOL_NX_OPTIN=1 使用。
    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);

    // 【框架API】将本驱动移交给 AVStream (ks.sys) 框架托管！
    // KsInitializeDriver 会自动填充 DriverObject->MajorFunction[]（所有 PnP/Power/Create/IOCTL 入口），
    // 以后所有底层的 Windows 驱动协议都由 ks.sys 处理，我们只需写高层回调。
    return KsInitializeDriver(
        DriverObject,
        RegistryPath,
        &g_HVCamDeviceDescriptor
        );
}
