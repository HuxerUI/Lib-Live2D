#pragma once

#include <metal_stdlib>
#include <metal_math>
#include <metal_common>

using namespace metal;

constant int kColorBlendMode [[function_constant(0)]];
constant int kAlphaBlendMode [[function_constant(1)]];

static inline float4 ConvertPremultipliedToStraight(float4 source)
{
    if (abs(source.a) < 0.00001)
    {
        source.rgb = float3(0.0, 0.0, 0.0);
    }
    else
    {
        source.rgb /= source.a;
    }
    return source;
}

static inline float4 OverlapRgba(float3 color, float3 colorSource, float3 colorDestination, float3 parameter)
{
    float3 rgb = color * parameter.x + colorSource * parameter.y + colorDestination * parameter.z;
    float alpha = parameter.x + parameter.y + parameter.z;
    return float4(rgb, alpha);
}

static inline float4 AlphaBlend(float3 color, float4 colorSource, float4 colorDestination)
{
    if (kAlphaBlendMode == 0)
    {
        float3 parameter = float3(
            colorSource.a * colorDestination.a,
            colorSource.a * (1.0 - colorDestination.a),
            colorDestination.a * (1.0 - colorSource.a));
        return OverlapRgba(color, colorSource.rgb, colorDestination.rgb, parameter);
    }
    else if (kAlphaBlendMode == 1)
    {
        float3 parameter = float3(
            colorSource.a * colorDestination.a,
            0.0,
            colorDestination.a * (1.0 - colorSource.a));
        return OverlapRgba(color, colorSource.rgb, colorDestination.rgb, parameter);
    }
    else if (kAlphaBlendMode == 2)
    {
        float3 parameter = float3(
            0.0,
            0.0,
            colorDestination.a * (1.0 - colorSource.a));
        return OverlapRgba(color, colorSource.rgb, colorDestination.rgb, parameter);
    }
    else if (kAlphaBlendMode == 3)
    {
        float3 parameter = float3(
            min(colorSource.a, colorDestination.a),
            max(colorSource.a - colorDestination.a, 0.0),
            max(colorDestination.a - colorSource.a, 0.0));
        return OverlapRgba(color, colorSource.rgb, colorDestination.rgb, parameter);
    }
    else
    {
        float3 parameter = float3(
            max(colorSource.a + colorDestination.a - 1.0, 0.0),
            min(colorSource.a, 1.0 - colorDestination.a),
            min(colorDestination.a, 1.0 - colorSource.a));
        return OverlapRgba(color, colorSource.rgb, colorDestination.rgb, parameter);
    }
}

static inline float ColorBurnChannel(float colorSource, float colorDestination)
{
    if (abs(colorDestination - 1.0) < 0.000001) return 1.0;
    if (abs(colorSource) < 0.000001) return 0.0;
    return 1.0 - min(1.0, (1.0 - colorDestination) / colorSource);
}

static inline float ColorDodgeChannel(float colorSource, float colorDestination)
{
    if (colorDestination <= 0.0) return 0.0;
    if (colorSource == 1.0) return 1.0;
    return min(1.0, colorDestination / (1.0 - colorSource));
}

static inline float OverlayChannel(float colorSource, float colorDestination)
{
    float mul = 2.0 * colorSource * colorDestination;
    float scr = 1.0 - 2.0 * (1.0 - colorSource) * (1.0 - colorDestination);
    return colorDestination < 0.5 ? mul : scr;
}

static inline float SoftLightChannel(float colorSource, float colorDestination)
{
    float val1 = colorDestination - (1.0 - 2.0 * colorSource) * colorDestination * (1.0 - colorDestination);
    float val2 = colorDestination + (2.0 * colorSource - 1.0) * colorDestination * ((16.0 * colorDestination - 12.0) * colorDestination + 3.0);
    float val3 = colorDestination + (2.0 * colorSource - 1.0) * (sqrt(colorDestination) - colorDestination);
    if (colorSource <= 0.5) return val1;
    if (colorDestination <= 0.25) return val2;
    return val3;
}

static inline float HardLightChannel(float colorSource, float colorDestination)
{
    float mul = 2.0 * colorSource * colorDestination;
    float scr = 1.0 - 2.0 * (1.0 - colorSource) * (1.0 - colorDestination);
    return colorSource < 0.5 ? mul : scr;
}

static inline float LinearLightChannel(float colorSource, float colorDestination)
{
    float burn = max(0.0, 2.0 * colorSource + colorDestination - 1.0);
    float dodge = min(1.0, 2.0 * (colorSource - 0.5) + colorDestination);
    return colorSource < 0.5 ? burn : dodge;
}

static inline float BlendGetMax(float3 rgbC) { return max(rgbC.r, max(rgbC.g, rgbC.b)); }
static inline float BlendGetMin(float3 rgbC) { return min(rgbC.r, min(rgbC.g, rgbC.b)); }
static inline float BlendSaturation(float3 rgbC) { return BlendGetMax(rgbC) - BlendGetMin(rgbC); }
static inline float BlendLuma(float3 rgbC) { return 0.30 * rgbC.r + 0.59 * rgbC.g + 0.11 * rgbC.b; }

static inline float3 BlendClipColor(float3 rgbC)
{
    float luma = BlendLuma(rgbC);
    float maxv = BlendGetMax(rgbC);
    float minv = BlendGetMin(rgbC);
    float3 out = rgbC;
    out = minv < 0.0 ? luma + (out - luma) * luma / (luma - minv) : out;
    out = maxv > 1.0 ? luma + (out - luma) * (1.0 - luma) / (maxv - luma) : out;
    return out;
}

static inline float3 BlendSetLuma(float3 rgbC, float luma)
{
    return BlendClipColor(rgbC + (luma - BlendLuma(rgbC)));
}

static inline float3 BlendSetSaturation(float3 rgbC, float saturation)
{
    float maxv = BlendGetMax(rgbC);
    float minv = BlendGetMin(rgbC);
    float medv = rgbC.r + rgbC.g + rgbC.b - maxv - minv;
    float outputMax = minv < maxv ? saturation : 0.0;
    float outputMed = minv < maxv ? (medv - minv) * saturation / (maxv - minv) : 0.0;
    float outputMin = 0.0;
    if (rgbC.r == maxv)
        return rgbC.b < rgbC.g ? float3(outputMax, outputMed, outputMin) : float3(outputMax, outputMin, outputMed);
    if (rgbC.g == maxv)
        return rgbC.r < rgbC.b ? float3(outputMin, outputMax, outputMed) : float3(outputMed, outputMax, outputMin);
    return rgbC.g < rgbC.r ? float3(outputMed, outputMin, outputMax) : float3(outputMin, outputMed, outputMax);
}

static inline float3 ColorBlend(float3 colorSource, float3 colorDestination)
{
    if (kColorBlendMode == 0) return colorSource;
    if (kColorBlendMode == 1) return min(colorSource + colorDestination, 1.0);
    if (kColorBlendMode == 2) return colorSource + colorDestination;
    if (kColorBlendMode == 3) return min(colorSource, colorDestination);
    if (kColorBlendMode == 4) return colorSource * colorDestination;
    if (kColorBlendMode == 5)
        return float3(ColorBurnChannel(colorSource.r, colorDestination.r),
                      ColorBurnChannel(colorSource.g, colorDestination.g),
                      ColorBurnChannel(colorSource.b, colorDestination.b));
    if (kColorBlendMode == 6) return max(float3(0.0), colorSource + colorDestination - 1.0);
    if (kColorBlendMode == 7) return max(colorSource, colorDestination);
    if (kColorBlendMode == 8) return colorSource + colorDestination - colorSource * colorDestination;
    if (kColorBlendMode == 9)
        return float3(ColorDodgeChannel(colorSource.r, colorDestination.r),
                      ColorDodgeChannel(colorSource.g, colorDestination.g),
                      ColorDodgeChannel(colorSource.b, colorDestination.b));
    if (kColorBlendMode == 10)
        return float3(OverlayChannel(colorSource.r, colorDestination.r),
                      OverlayChannel(colorSource.g, colorDestination.g),
                      OverlayChannel(colorSource.b, colorDestination.b));
    if (kColorBlendMode == 11)
        return float3(SoftLightChannel(colorSource.r, colorDestination.r),
                      SoftLightChannel(colorSource.g, colorDestination.g),
                      SoftLightChannel(colorSource.b, colorDestination.b));
    if (kColorBlendMode == 12)
        return float3(HardLightChannel(colorSource.r, colorDestination.r),
                      HardLightChannel(colorSource.g, colorDestination.g),
                      HardLightChannel(colorSource.b, colorDestination.b));
    if (kColorBlendMode == 13)
        return float3(LinearLightChannel(colorSource.r, colorDestination.r),
                      LinearLightChannel(colorSource.g, colorDestination.g),
                      LinearLightChannel(colorSource.b, colorDestination.b));
    if (kColorBlendMode == 14)
        return BlendSetLuma(BlendSetSaturation(colorSource, BlendSaturation(colorDestination)),
                            BlendLuma(colorDestination));
    return BlendSetLuma(colorSource, BlendLuma(colorDestination));
}
