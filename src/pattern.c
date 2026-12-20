// ============================================================================
// src/pattern.c - 随机几何测试图案渲染引擎（【纯自定义业务模块】）
//
// 【给新手的说明】
// 这个文件几乎【不包含】任何 Windows AVStream 驱动框架代码！
// 它只干一件事：给定一块内存 Buffer、宽高、像素格式（NV12 / YUY2 / RGB24），
// 用纯 C 语言往这块内存里画十字、同心圆、棋盘格、彩条等图案。
// 你以后想改成画文字、画二维码、画自定义图像，只需要改这个文件即可！
//
// 【内核注意 - 为什么全篇没有一个 float / double？】
// Windows 内核模式默认不自动保存/恢复 CPU 的浮点寄存器状态（尤其是早期驱动规则与
// 高 IRQL 环境），在内核里随便写浮点计算容易引发难以排查的异常或影响用户态程序精度。
// 因此内核图像处理强烈建议全程使用纯整数（LONG / LONGLONG / 移位）运算，既安全又极快！
// ============================================================================

#include "hvcam.h"

// ----------------------------------------------------------------------------
// 【自定义业务】纯整数 BT.601 RGB -> YUV 色彩空间转换
//   - Y（亮度）范围 [16..235]，U/V（色度）范围 [16..240]（视频标准 Studio Range）
//   - 用系数乘 256 再右移 8 位（>> 8）替代小数乘法，完全避免浮点数。
// ----------------------------------------------------------------------------
static
HVCAM_COLOR
HVCamMakeColor(
    _In_ UCHAR R,
    _In_ UCHAR G,
    _In_ UCHAR B
    )
{
    HVCAM_COLOR c;
    LONG y = (( 66 * (LONG)R + 129 * (LONG)G +  25 * (LONG)B + 128) >> 8) + 16;
    LONG u = ((-38 * (LONG)R -  74 * (LONG)G + 112 * (LONG)B + 128) >> 8) + 128;
    LONG v = ((112 * (LONG)R -  94 * (LONG)G -  18 * (LONG)B + 128) >> 8) + 128;

    c.R = R;
    c.G = G;
    c.B = B;
    c.Y = (UCHAR)(y < 16 ? 16 : (y > 235 ? 235 : y));
    c.U = (UCHAR)(u < 16 ? 16 : (u > 240 ? 240 : u));
    c.V = (UCHAR)(v < 16 ? 16 : (v > 240 ? 240 : v));
    return c;
}

// ----------------------------------------------------------------------------
// 【自定义业务】64 位伪随机数生成器（xorshift64*）
// 【内核注意】内核里不能调用用户态 C 库的 rand()，自己写一个几行代码的 xorshift 既轻量又安全。
// ----------------------------------------------------------------------------
static
ULONGLONG
HVCamNextRand(
    _Inout_ PULONGLONG State
    )
{
    ULONGLONG x = *State;
    if (x == 0) {
        x = 0x9E3779B97F4A7C15ULL; // xorshift 种子不能为 0
    }
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *State = x;
    return x * 0x2545F4914F6CDD1DULL;
}

// 【自定义业务】生成闭区间 [MinVal, MaxVal] 内的随机整数
static
ULONG
HVCamRandRange(
    _Inout_ PULONGLONG State,
    _In_ ULONG MinVal,
    _In_ ULONG MaxVal
    )
{
    if (MaxVal <= MinVal) {
        return MinVal;
    }
    return MinVal + (ULONG)(HVCamNextRand(State) % (ULONGLONG)(MaxVal - MinVal + 1));
}

// ----------------------------------------------------------------------------
// 【自定义业务】高对比度调色板（深色背景 + 亮色前景 + 标准 8 色 SMPTE 彩条）
// ----------------------------------------------------------------------------
typedef struct _HVCAM_RGB {
    UCHAR R;
    UCHAR G;
    UCHAR B;
} HVCAM_RGB;

static const HVCAM_RGB g_DarkPalette[] = {
    {  16,  20,  28 }, // 深板岩蓝
    {  14,  28,  24 }, // 深青绿
    {  26,  16,  32 }, // 深紫
    {  24,  22,  16 }, // 深橄榄
    {  12,  18,  36 }, // 午夜蓝
    {  28,  14,  18 }, // 深酒红
};

static const HVCAM_RGB g_BrightPalette[] = {
    { 245, 245, 245 }, // 亮白
    {  60, 235, 130 }, // 荧光绿
    {  70, 200, 255 }, // 天青蓝
    { 255, 210,  50 }, // 琥珀黄
    { 255,  95,  95 }, // 珊瑚红
    { 225, 110, 255 }, // 亮品红
    { 255, 150,  50 }, // 亮橙
};

static const HVCAM_RGB g_ColorBarsRgb[8] = {
    { 235, 235, 235 }, // 白
    { 235, 235,  16 }, // 黄
    {  16, 235, 235 }, // 青
    {  16, 235,  16 }, // 绿
    { 235,  16, 235 }, // 品红
    { 235,  16,  16 }, // 红
    {  16,  16, 235 }, // 蓝
    {  24,  24,  24 }, // 黑
};

// ----------------------------------------------------------------------------
// 【自定义业务】随机挑选下一种图案类型、配色和几何参数
// ----------------------------------------------------------------------------
static
VOID
HVCamPickRandomPattern(
    _Inout_ PHVCAM_PATTERN_STATE State
    )
{
    HVCAM_PATTERN_TYPE nextPat;
    ULONG bgIdx;
    ULONG fgIdx;
    ULONG accIdx;

    // 随机选一种与当前不同的图案，确保每次切换肉眼立刻可见
    nextPat = (HVCAM_PATTERN_TYPE)HVCamRandRange(&State->PrngState, 0, HVCamPatternCount - 1);
    if (nextPat == State->CurrentPattern) {
        nextPat = (HVCAM_PATTERN_TYPE)((nextPat + 1) % HVCamPatternCount);
    }
    State->CurrentPattern = nextPat;

    // 随机停留 45~90 帧（30fps 下约 1.5~3.0 秒）后再切下一种图案
    State->FramesUntilSwitch = HVCamRandRange(&State->PrngState, 45, 90);

    // 随机搭配背景色、主前景色、高亮色（保证高亮色与前景色不重复）
    bgIdx  = HVCamRandRange(&State->PrngState, 0, ARRAYSIZE(g_DarkPalette) - 1);
    fgIdx  = HVCamRandRange(&State->PrngState, 0, ARRAYSIZE(g_BrightPalette) - 1);
    accIdx = (fgIdx + HVCamRandRange(&State->PrngState, 1, ARRAYSIZE(g_BrightPalette) - 1)) % ARRAYSIZE(g_BrightPalette);

    State->BgColor     = HVCamMakeColor(g_DarkPalette[bgIdx].R, g_DarkPalette[bgIdx].G, g_DarkPalette[bgIdx].B);
    State->FgColor     = HVCamMakeColor(g_BrightPalette[fgIdx].R, g_BrightPalette[fgIdx].G, g_BrightPalette[fgIdx].B);
    State->AccentColor = HVCamMakeColor(g_BrightPalette[accIdx].R, g_BrightPalette[accIdx].G, g_BrightPalette[accIdx].B);

    // 随机几何参数：间距/格子大小、线条粗细
    State->Param1 = HVCamRandRange(&State->PrngState, 24, 64);
    State->Param2 = HVCamRandRange(&State->PrngState, 2, 6);
}

// ----------------------------------------------------------------------------
// 【自定义业务】初始化图案状态（在 pin.c 的 HVCamPinCreate 中调用）
// ----------------------------------------------------------------------------
VOID
HVCamPatternInit(
    _Out_ PHVCAM_PATTERN_STATE State
    )
{
    LARGE_INTEGER perfCount;
    LARGE_INTEGER sysTime;

    RtlZeroMemory(State, sizeof(*State));

    // 【内核API】使用高精度性能计数器 + 系统时间 + 结构体地址混合作为随机种子
    perfCount = KeQueryPerformanceCounter(NULL);
    KeQuerySystemTime(&sysTime);

    State->PrngState = (ULONGLONG)perfCount.QuadPart ^
                       ((ULONGLONG)sysTime.QuadPart << 13) ^
                       (ULONGLONG)(ULONG_PTR)State;
    if (State->PrngState == 0) {
        State->PrngState = 0x517CC1B727220A95ULL;
    }

    // 预热几轮随机数，避免初始相关性
    (VOID)HVCamNextRand(&State->PrngState);
    (VOID)HVCamNextRand(&State->PrngState);

    State->CurrentPattern = HVCamPatternCount; // 强制首次随机挑选
    HVCamPickRandomPattern(State);
}

// ----------------------------------------------------------------------------
// 【自定义业务】每帧调用一次：推进动画计数，倒计时归零时随机切换图案
// ----------------------------------------------------------------------------
VOID
HVCamPatternAdvance(
    _Inout_ PHVCAM_PATTERN_STATE State
    )
{
    State->AnimStep++;
    if (State->FramesUntilSwitch == 0) {
        HVCamPickRandomPattern(State);
    } else {
        State->FramesUntilSwitch--;
    }
}

static
__forceinline
LONG
HVCamAbs(
    _In_ LONG v
    )
{
    return (v < 0) ? -v : v;
}

// ----------------------------------------------------------------------------
// 【自定义业务】像素着色函数：给定像素坐标 (x, y)，返回调色板颜色索引
//   - 普通图案返回：0 = 背景色，1 = 前景主色，2 = 高亮色
//   - 彩条图案返回：0..7 = SMPTE 8 色条，8 = 移动扫描横条高亮色
// 使用 __forceinline 让编译器内联到循环内部，保证 720p@30fps 在内核里极速渲染！
// ----------------------------------------------------------------------------
static
__forceinline
UCHAR
HVCamEvalPixel(
    _In_ const HVCAM_PATTERN_STATE* State,
    _In_ LONG x,
    _In_ LONG y,
    _In_ LONG width,
    _In_ LONG height
    )
{
    LONG cx = width >> 1;   // 画面中心 X
    LONG cy = height >> 1;  // 画面中心 Y
    LONG dx = x - cx;       // 相对中心偏移 X
    LONG dy = y - cy;       // 相对中心偏移 Y
    LONG adx = HVCamAbs(dx);
    LONG ady = HVCamAbs(dy);
    LONG thick = (LONG)State->Param2;
    LONG step = (LONG)State->Param1;
    LONG anim = (LONG)State->AnimStep;

    // 除彩条外，所有图案四周画一圈 4 像素高亮边框
    if (State->CurrentPattern != HVCamPatternColorBars) {
        if (x < 4 || x >= width - 4 || y < 4 || y >= height - 4) {
            return 2;
        }
    }

    switch (State->CurrentPattern) {
    case HVCamPatternCrosshair:
    {
        // 图案 1：全屏十字准星 + 轴线刻度 + 脉动中心方框
        LONG boxHalf = 28 + (anim & 15);
        if (adx <= thick || ady <= thick) {
            return 1;
        }
        // 沿 X/Y 轴每隔 40 像素画短刻度线
        if ((ady <= 14 && (adx % 40) <= 1) || (adx <= 14 && (ady % 40) <= 1)) {
            return 2;
        }
        // 中心随帧脉动的正方形框
        if ((adx >= boxHalf - 2 && adx <= boxHalf + 2 && ady <= boxHalf + 2) ||
            (ady >= boxHalf - 2 && ady <= boxHalf + 2 && adx <= boxHalf + 2)) {
            return 2;
        }
        return 0;
    }

    case HVCamPatternCircles:
    {
        // 图案 2：向外扩散的同心圆环（用 dx*dx + dy*dy 比较 r^2，完全避免 sqrt 浮点开方！）
        LONGLONG r2 = (LONGLONG)dx * (LONGLONG)dx + (LONGLONG)dy * (LONGLONG)dy;
        LONG ringStep = (step < 32) ? 32 : step;
        LONG phase = (anim * 2) % ringStep;
        LONG i;

        // 中心实心圆点（半径 10，10^2 = 100）
        if (r2 <= 100) {
            return 2;
        }

        // 最多绘制 10 圈交替颜色的同心圆环
        for (i = 0; i < 10; i++) {
            LONG r = phase + i * ringStep;
            LONG rIn;
            LONG rOut;
            if (r < 12) {
                continue;
            }
            rIn = r - thick;
            rOut = r + thick;
            if (rIn < 0) {
                rIn = 0;
            }
            if (r2 >= (LONGLONG)rIn * rIn && r2 <= (LONGLONG)rOut * rOut) {
                return (i & 1) ? 2 : 1;
            }
        }
        return 0;
    }

    case HVCamPatternReticle:
    {
        // 图案 3：光学靶标（大外圆 + 呼吸内圆 + 带中心缺口的十字线 + 中心点）
        LONG minDim = (width < height) ? width : height;
        LONG rOuter = (minDim * 3) / 8;
        LONG rInner = minDim / 6 + ((anim % 30) < 15 ? (anim % 15) : (30 - (anim % 30)));
        LONGLONG r2 = (LONGLONG)dx * (LONGLONG)dx + (LONGLONG)dy * (LONGLONG)dy;
        LONG rOIn = rOuter - thick;
        LONG rOOut = rOuter + thick;
        LONG rIIn = rInner - 2;
        LONG rIOut = rInner + 2;

        // 外圆环
        if (r2 >= (LONGLONG)rOIn * rOIn && r2 <= (LONGLONG)rOOut * rOOut) {
            return 1;
        }
        // 内圆环（半径周期性伸缩）
        if (r2 >= (LONGLONG)rIIn * rIIn && r2 <= (LONGLONG)rIOut * rIOut) {
            return 2;
        }
        // 十字准星臂（中心留出 16 像素空隙）
        if ((adx <= 2 && ady >= 16 && ady <= rOuter + 30) ||
            (ady <= 2 && adx >= 16 && adx <= rOuter + 30)) {
            return 1;
        }
        // 中心瞄准圆点（半径 6，6^2 = 36）
        if (r2 <= 36) {
            return 2;
        }
        return 0;
    }

    case HVCamPatternCheckerboard:
    {
        // 图案 4：斜向滚动的棋盘格 + 移动的圆球标记
        LONG cell = (step < 32) ? 32 : step;
        LONG sx = (x + anim * 2) / cell;
        LONG sy = (y + anim) / cell;
        LONG bx = (anim * 7) % (width - 80) + 40;
        LONG by = (anim * 5) % (height - 80) + 40;
        LONG bdx = x - bx;
        LONG bdy = y - by;
        if (bdx * bdx + bdy * bdy <= 400) { // 半径 20 的移动圆球
            return 2;
        }
        return ((sx + sy) & 1) ? 1 : 0;
    }

    case HVCamPatternColorBars:
    {
        // 图案 5：经典 8 色竖条 + 向下匀速移动的水平扫描条
        LONG barY = (anim * 4) % height;
        if (HVCamAbs(y - barY) <= 6) {
            return 8;
        }
        return (UCHAR)((x * 8) / width);
    }

    case HVCamPatternDiamondGrid:
    default:
    {
        // 图案 6：45 度对角交叉网格 + 中心曼哈顿距离菱形框（|dx| + |dy| = R）
        LONG gridStep = (step < 28) ? 28 : step;
        LONG d1 = (x + y + anim * 2) % gridStep;
        LONG d2 = (x - y + height * 4 + anim * 2) % gridStep;
        LONG manhattan = adx + ady;
        LONG ringR = (height / 3);

        if (HVCamAbs(manhattan - ringR) <= thick + 1) {
            return 2;
        }
        if (d1 < thick || d2 < thick) {
            return 1;
        }
        return 0;
    }
    }
}

// ----------------------------------------------------------------------------
// 【自定义业务】将图案渲染到目标视频帧缓冲（支持 NV12 / YUY2 / RGB24 三种内存布局）
// ----------------------------------------------------------------------------
VOID
HVCamPatternRender(
    _In_ const HVCAM_PATTERN_STATE* State,
    _Out_writes_bytes_(BufferSize) PUCHAR Buffer,
    _In_ ULONG BufferSize,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ HVCAM_PIXEL_FORMAT Format,
    _In_ BOOLEAN TopDown
    )
{
    HVCAM_COLOR palette[9];
    ULONG i;
    ULONG x;
    ULONG y;

    if (Buffer == NULL || Width == 0 || Height == 0) {
        return;
    }

    // 预先把本帧用到的调色板装进栈上小数组，循环中直接按索引取 RGB 或 YUV
    if (State->CurrentPattern == HVCamPatternColorBars) {
        for (i = 0; i < 8; i++) {
            palette[i] = HVCamMakeColor(
                g_ColorBarsRgb[i].R,
                g_ColorBarsRgb[i].G,
                g_ColorBarsRgb[i].B
                );
        }
        palette[8] = State->AccentColor;
    } else {
        palette[0] = State->BgColor;
        palette[1] = State->FgColor;
        palette[2] = State->AccentColor;
    }

    if (Format == HVCamFormatNV12) {
        // --------------------------------------------------------------------
        // NV12 内存布局（YUV 4:2:0 半平面格式）：
        //   前 Width * Height 字节         : Y 亮度平面（每像素 1 字节）
        //   后 Width * (Height / 2) 字节   : UV 色度交错平面（每 2x2 像素共享 1 对 [U, V]）
        // --------------------------------------------------------------------
        ULONG yPlaneSize = Width * Height;
        ULONG uvPlaneSize = Width * (Height >> 1);
        PUCHAR yPlane = Buffer;
        PUCHAR uvPlane = Buffer + yPlaneSize;

        if (BufferSize < yPlaneSize + uvPlaneSize) {
            return;
        }

        for (y = 0; y < Height; y++) {
            PUCHAR yRow = yPlane + (SIZE_T)y * Width;
            BOOLEAN writeUv = ((y & 1) == 0); // 偶数行写入 UV 平面
            PUCHAR uvRow = writeUv ? (uvPlane + (SIZE_T)(y >> 1) * Width) : NULL;

            for (x = 0; x < Width; x += 2) {
                UCHAR idx0 = HVCamEvalPixel(State, (LONG)x,     (LONG)y, (LONG)Width, (LONG)Height);
                UCHAR idx1 = HVCamEvalPixel(State, (LONG)x + 1, (LONG)y, (LONG)Width, (LONG)Height);

                yRow[x]     = palette[idx0].Y;
                yRow[x + 1] = palette[idx1].Y;

                if (writeUv) {
                    uvRow[x]     = (UCHAR)(((ULONG)palette[idx0].U + (ULONG)palette[idx1].U) >> 1);
                    uvRow[x + 1] = (UCHAR)(((ULONG)palette[idx0].V + (ULONG)palette[idx1].V) >> 1);
                }
            }
        }
    } else if (Format == HVCamFormatYUY2) {
        // --------------------------------------------------------------------
        // YUY2 内存布局（YUV 4:2:2 打包格式）：
        //   每 2 个水平相邻像素占 4 字节，按 [Y0, U, Y1, V] 顺序连续排列
        // --------------------------------------------------------------------
        ULONG stride = Width * 2;
        if (BufferSize < stride * Height) {
            return;
        }

        for (y = 0; y < Height; y++) {
            PUCHAR row = Buffer + (SIZE_T)y * stride;
            for (x = 0; x < Width; x += 2) {
                UCHAR idx0 = HVCamEvalPixel(State, (LONG)x,     (LONG)y, (LONG)Width, (LONG)Height);
                UCHAR idx1 = HVCamEvalPixel(State, (LONG)x + 1, (LONG)y, (LONG)Width, (LONG)Height);
                PUCHAR dst = row + (SIZE_T)x * 2;

                dst[0] = palette[idx0].Y;
                dst[1] = (UCHAR)(((ULONG)palette[idx0].U + (ULONG)palette[idx1].U) >> 1);
                dst[2] = palette[idx1].Y;
                dst[3] = (UCHAR)(((ULONG)palette[idx0].V + (ULONG)palette[idx1].V) >> 1);
            }
        }
    } else if (Format == HVCamFormatRGB24) {
        // --------------------------------------------------------------------
        // RGB24 内存布局：
        //   每像素 3 字节，按 Windows 位图惯例是 [B, G, R] 顺序（注意不是 R, G, B！）
        //   当 TopDown == FALSE（biHeight > 0）时，第 0 行画在内存最末尾一行。
        // --------------------------------------------------------------------
        ULONG stride = ((Width * 3) + 3) & ~3UL;
        if (BufferSize < stride * Height) {
            return;
        }

        for (y = 0; y < Height; y++) {
            ULONG memY = TopDown ? y : (Height - 1 - y);
            PUCHAR row = Buffer + (SIZE_T)memY * stride;
            for (x = 0; x < Width; x++) {
                UCHAR idx = HVCamEvalPixel(State, (LONG)x, (LONG)y, (LONG)Width, (LONG)Height);
                PUCHAR dst = row + (SIZE_T)x * 3;

                dst[0] = palette[idx].B;
                dst[1] = palette[idx].G;
                dst[2] = palette[idx].R;
            }
        }
    }
}
