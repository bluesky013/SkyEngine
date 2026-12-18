#include <aurora/pipeline/BloomPass.slangh>

static const float kFp16SafeMax = 65000.0;

float3 SanitizeHdr(float3 c)
{
    c = select(isfinite(c), c, float3(0.0, 0.0, 0.0));
    return max(c, 0.0);
}

float3 ClampFp16(float3 c)
{
    return min(max(c, 0.0), float3(kFp16SafeMax, kFp16SafeMax, kFp16SafeMax));
}

float Luminance(float3 c)
{
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

// Software 2x2 bilinear via .Load() preserves filtering quality without any sampler on RGBA32F passes.
float3 SampleBilinearLoad(Texture2D<float4> tex, int2 dim, float2 uv)
{
    int2   maxIdx = dim - int2(1, 1);
    float2 tc     = uv * float2(dim) - 0.5;
    int2   i0     = int2(floor(tc));
    float2 f      = tc - float2(i0);
    int2   p00    = clamp(i0,                int2(0, 0), maxIdx);
    int2   p10    = clamp(i0 + int2(1, 0),   int2(0, 0), maxIdx);
    int2   p01    = clamp(i0 + int2(0, 1),   int2(0, 0), maxIdx);
    int2   p11    = clamp(i0 + int2(1, 1),   int2(0, 0), maxIdx);
    float3 c00    = SanitizeHdr(tex.Load(int3(p00, 0)).rgb);
    float3 c10    = SanitizeHdr(tex.Load(int3(p10, 0)).rgb);
    float3 c01    = SanitizeHdr(tex.Load(int3(p01, 0)).rgb);
    float3 c11    = SanitizeHdr(tex.Load(int3(p11, 0)).rgb);
    return lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
}

float3 ApplyThresholdAndClamp(float3 c)
{
    // Threshold and clamp operate in post-exposure space; cap finite FP32 before peak division to avoid Inf*0=NaN.
    c = min(SanitizeHdr(SanitizeHdr(c) * gBloom.exposure.x), float3(1e16, 1e16, 1e16));
    float clampMax = gBloom.params.z;
    if (clampMax > 0.0) {
        float peak = max(c.r, max(c.g, c.b));
        if (peak > clampMax)
            c *= (clampMax / peak);
    }
    float br   = max(c.r, max(c.g, c.b));
    float soft = clamp(br - gBloom.curve.y, 0.0, gBloom.curve.z);
    soft       = soft * soft * gBloom.curve.w;
    float w    = max(soft, br - gBloom.curve.x) / max(br, 1e-5);
    return ClampFp16(c * max(w, 0.0));
}

float3 KarisCombine13(float3 a, float3 b, float3 c, float3 d, float3 e, float3 f, float3 g,
                      float3 h, float3 i, float3 j, float3 k, float3 l, float3 m)
{
    float3 g0 = (d + e + i + j) * 0.25;
    float3 g1 = (a + b + f + g) * 0.25;
    float3 g2 = (b + c + g + h) * 0.25;
    float3 g3 = (f + g + k + l) * 0.25;
    float3 g4 = (g + h + l + m) * 0.25;

    float w0   = 0.5   / (1.0 + Luminance(g0));
    float w1   = 0.125 / (1.0 + Luminance(g1));
    float w2   = 0.125 / (1.0 + Luminance(g2));
    float w3   = 0.125 / (1.0 + Luminance(g3));
    float w4   = 0.125 / (1.0 + Luminance(g4));
    float invW = 1.0 / max(w0 + w1 + w2 + w3 + w4, 1e-12);

    return ClampFp16((g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) * invW);
}

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

// 13-tap Karis-weighted anti-firefly prefilter + quadratic soft-knee threshold (RGBA16F linear path).
float4 FSPrefilter(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy * gBloom.texelSize.zw;
    float2 t  = gBloom.texelSize.xy;

    float3 a = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-2.0, -2.0) * t, 0.0).rgb);
    float3 b = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 0.0, -2.0) * t, 0.0).rgb);
    float3 c = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 2.0, -2.0) * t, 0.0).rgb);
    float3 d = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-1.0, -1.0) * t, 0.0).rgb);
    float3 e = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 1.0, -1.0) * t, 0.0).rgb);
    float3 f = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-2.0,  0.0) * t, 0.0).rgb);
    float3 g = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv,                            0.0).rgb);
    float3 h = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 2.0,  0.0) * t, 0.0).rgb);
    float3 i = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-1.0,  1.0) * t, 0.0).rgb);
    float3 j = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 1.0,  1.0) * t, 0.0).rgb);
    float3 k = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-2.0,  2.0) * t, 0.0).rgb);
    float3 l = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 0.0,  2.0) * t, 0.0).rgb);
    float3 m = ApplyThresholdAndClamp(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 2.0,  2.0) * t, 0.0).rgb);

    return float4(KarisCombine13(a, b, c, d, e, f, g, h, i, j, k, l, m), 1.0);
}

// 13-tap Karis prefilter using sampler-free .Load() bilinear filtering for RGBA32F HDR targets.
float4 FSPrefilter32F(float4 position : SV_Position) : SV_Target
{
    float2 uv     = position.xy * gBloom.texelSize.zw;
    float2 t      = gBloom.texelSize.xy;
    int2   srcDim = max(int2(round(1.0 / max(t, float2(1e-6, 1e-6)))), int2(1, 1));

    float3 a = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2(-2.0, -2.0) * t));
    float3 b = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 0.0, -2.0) * t));
    float3 c = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 2.0, -2.0) * t));
    float3 d = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2(-1.0, -1.0) * t));
    float3 e = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 1.0, -1.0) * t));
    float3 f = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2(-2.0,  0.0) * t));
    float3 g = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv));
    float3 h = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 2.0,  0.0) * t));
    float3 i = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2(-1.0,  1.0) * t));
    float3 j = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 1.0,  1.0) * t));
    float3 k = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2(-2.0,  2.0) * t));
    float3 l = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 0.0,  2.0) * t));
    float3 m = ApplyThresholdAndClamp(SampleBilinearLoad(gBloomSource, srcDim, uv + float2( 2.0,  2.0) * t));

    return float4(KarisCombine13(a, b, c, d, e, f, g, h, i, j, k, l, m), 1.0);
}

// 13-tap Jimenez progressive downsample.
float4 FSDownsample(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy * gBloom.texelSize.zw;
    float2 t  = gBloom.texelSize.xy;

    float3 a = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-2.0, -2.0) * t, 0.0).rgb);
    float3 b = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 0.0, -2.0) * t, 0.0).rgb);
    float3 c = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 2.0, -2.0) * t, 0.0).rgb);
    float3 d = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-1.0, -1.0) * t, 0.0).rgb);
    float3 e = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 1.0, -1.0) * t, 0.0).rgb);
    float3 f = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-2.0,  0.0) * t, 0.0).rgb);
    float3 g = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv,                            0.0).rgb);
    float3 h = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 2.0,  0.0) * t, 0.0).rgb);
    float3 i = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-1.0,  1.0) * t, 0.0).rgb);
    float3 j = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 1.0,  1.0) * t, 0.0).rgb);
    float3 k = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-2.0,  2.0) * t, 0.0).rgb);
    float3 l = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 0.0,  2.0) * t, 0.0).rgb);
    float3 m = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 2.0,  2.0) * t, 0.0).rgb);

    float3 res = g * 0.125;
    res += (a + c + k + m) * 0.03125;
    res += (b + f + h + l) * 0.0625;
    res += (d + e + i + j) * 0.125;
    return float4(ClampFp16(res), 1.0);
}

// Wide horizontal 9-tap separable Gaussian streak for 65mm anamorphic lens glare.
float4 FSAnamorphicBlur(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy * gBloom.texelSize.zw;
    float  dx = gBloom.texelSize.x * gBloom.exposure.w;

    float3 sum = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv, 0.0).rgb) * 0.20;
    sum += (SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-1.4 * dx, 0.0), 0.0).rgb) +
            SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 1.4 * dx, 0.0), 0.0).rgb)) * 0.16;
    sum += (SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-3.3 * dx, 0.0), 0.0).rgb) +
            SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 3.3 * dx, 0.0), 0.0).rgb)) * 0.12;
    sum += (SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-5.3 * dx, 0.0), 0.0).rgb) +
            SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 5.3 * dx, 0.0), 0.0).rgb)) * 0.08;
    sum += (SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-7.3 * dx, 0.0), 0.0).rgb) +
            SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( 7.3 * dx, 0.0), 0.0).rgb)) * 0.04;
    return float4(ClampFp16(sum), 1.0);
}

// 9-tap 3x3 tent filter upsample with energy-conserving scatter blend.
float4 FSUpsample(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy * gBloom.texelSize.zw;
    float2 t  = gBloom.texelSize.xy;

    float3 coarse = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv, 0.0).rgb) * (4.0 / 16.0);
    coarse += (SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-t.x, 0.0), 0.0).rgb) +
               SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( t.x, 0.0), 0.0).rgb) +
               SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(0.0, -t.y), 0.0).rgb) +
               SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(0.0,  t.y), 0.0).rgb)) * (2.0 / 16.0);
    coarse += (SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-t.x, -t.y), 0.0).rgb) +
               SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( t.x, -t.y), 0.0).rgb) +
               SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2(-t.x,  t.y), 0.0).rgb) +
               SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv + float2( t.x,  t.y), 0.0).rgb)) * (1.0 / 16.0);

    float3 fine = SanitizeHdr(gBloomSecondary.SampleLevel(gBloomSampler, uv, 0.0).rgb);
    return float4(ClampFp16(lerp(fine, coarse, gBloom.params.x)), 1.0);
}

// Combine isotropic bloom with tinted horizontal anamorphic streak.
float4 FSAnamorphicCombine(float4 position : SV_Position) : SV_Target
{
    float2 uv     = position.xy * gBloom.texelSize.zw;
    float3 iso    = SanitizeHdr(gBloomSource.SampleLevel(gBloomSampler, uv, 0.0).rgb);
    float3 streak = SanitizeHdr(gBloomSecondary.SampleLevel(gBloomSampler, uv, 0.0).rgb);
    float  ratio  = saturate(gBloom.params.w);
    float3 outRgb = iso * (1.0 - 0.30 * ratio) + streak * gBloom.anamorphicTint.rgb * (ratio * 1.45);
    return float4(ClampFp16(outRgb), 1.0);
}

// Add post-exposure bloom back into pre-exposure HDR scene color prior to ToneMap (RGBA16F path).
float4 FSComposite(float4 position : SV_Position) : SV_Target
{
    float2 uv    = position.xy * gBloom.texelSize.zw;
    float4 hdr   = gBloomSource.Load(int3(int2(position.xy), 0));
    float3 bloom = SanitizeHdr(gBloomSecondary.SampleLevel(gBloomSampler, uv, 0.0).rgb);
    float3 rgb   = ClampFp16(SanitizeHdr(hdr.rgb) + bloom * (gBloom.params.y * gBloom.exposure.y));
    return float4(rgb, hdr.a);
}

// Sampler-free composite for RGBA32F HDR targets (avoids float32 filtering restrictions across backends).
float4 FSComposite32F(float4 position : SV_Position) : SV_Target
{
    float2 uv       = position.xy * gBloom.texelSize.zw;
    int2   bloomDim = max(int2(round(1.0 / max(gBloom.texelSize.xy, float2(1e-6, 1e-6)))), int2(1, 1));
    float4 hdr      = gBloomSource.Load(int3(int2(position.xy), 0));
    float3 bloom    = SampleBilinearLoad(gBloomSecondary, bloomDim, uv);
    float3 rgb      = SanitizeHdr(SanitizeHdr(hdr.rgb) + bloom * (gBloom.params.y * gBloom.exposure.y));
    return float4(rgb, hdr.a);
}
