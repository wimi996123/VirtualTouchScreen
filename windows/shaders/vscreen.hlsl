// VirtualTouchScreen D3D11 shader (SM 5.0)
// 源纹理使用整数格式，像素解码在像素着色器中完成：
//   format 1 (RGB565)  -> R16_UINT, 每像素 16 位
//   format 2 (RGB888)  -> R8_UINT, 每像素 3 字节，纹理宽度 = 逻辑宽度 * 3
//   format 3/4 (XRGB/ARGB8888) -> R32_UINT，每像素 32 位小端字
// 线性过滤通过 4 次整数 texel Load + 双线性插值手工实现，避免依赖
// 硬件对整数纹理的过滤支持。alpha 在 v1 中恒为 1（不透明）。

cbuffer VScreenParams : register(b0)
{
    float4 gDest;    // 目标矩形（客户区像素）：x, y, width, height
    float4 gClient;  // 客户区尺寸：width, height, 0, 0
    uint   gFormat;  // 1/2/3/4
    uint   gLinear;  // 0 = nearest, 1 = linear
    uint   gWidth;   // 逻辑宽度
    uint   gHeight;  // 逻辑高度
    uint   gPad0;
    uint   gPad1;
    uint   gPad2;
    uint   gPad3;
};

Texture2D<uint> gSource : register(t0);

struct VSInput
{
    float2 position : POSITION;
    float2 uv : TEXCOORD0;
};

struct VSOutput
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

VSOutput VSMain(VSInput input)
{
    VSOutput output;
    float2 pixel = gDest.xy + input.position * gDest.zw;
    float2 ndc = float2(
        pixel.x / gClient.x * 2.0 - 1.0,
        1.0 - pixel.y / gClient.y * 2.0);
    output.position = float4(ndc, 0.0, 1.0);
    output.uv = input.uv;
    return output;
}

float4 DecodePixel(int2 p)
{
    p = clamp(p, int2(0, 0), int2((int)gWidth - 1, (int)gHeight - 1));
    uint r = 0;
    uint g = 0;
    uint b = 0;

    if (gFormat == 1)
    {
        // RGB565: RRRRRGGG GGGBBBBB，低字节在前。
        uint value = gSource.Load(int3(p.x, p.y, 0)).r & 0xFFFFu;
        uint r5 = (value >> 11) & 0x1Fu;
        uint g6 = (value >> 5) & 0x3Fu;
        uint b5 = value & 0x1Fu;
        r = (r5 << 3) | (r5 >> 2);
        g = (g6 << 2) | (g6 >> 4);
        b = (b5 << 3) | (b5 >> 2);
    }
    else if (gFormat == 2)
    {
        // RGB888: 内存字节 [R][G][B]；纹理每个逻辑像素占 3 个 texel。
        r = gSource.Load(int3(p.x * 3 + 0, p.y, 0)).r;
        g = gSource.Load(int3(p.x * 3 + 1, p.y, 0)).r;
        b = gSource.Load(int3(p.x * 3 + 2, p.y, 0)).r;
    }
    else
    {
        // XRGB8888 / ARGB8888: 32 位小端字，内存字节 [B][G][R][X/A]。
        uint value = gSource.Load(int3(p.x, p.y, 0)).r;
        r = (value >> 16) & 0xFFu;
        g = (value >> 8) & 0xFFu;
        b = value & 0xFFu;
    }

    return float4(r / 255.0, g / 255.0, b / 255.0, 1.0);
}

float4 PSMain(VSOutput input) : SV_Target
{
    float2 source = input.uv * float2((float)gWidth, (float)gHeight) - 0.5;
    if (gLinear == 0)
    {
        int2 p = (int2)floor(source + 0.5);
        return DecodePixel(p);
    }

    int2 base = (int2)floor(source);
    float2 fraction = frac(source);
    float4 c00 = DecodePixel(base + int2(0, 0));
    float4 c10 = DecodePixel(base + int2(1, 0));
    float4 c01 = DecodePixel(base + int2(0, 1));
    float4 c11 = DecodePixel(base + int2(1, 1));
    float4 top = lerp(c00, c10, fraction.x);
    float4 bottom = lerp(c01, c11, fraction.x);
    return lerp(top, bottom, fraction.y);
}
