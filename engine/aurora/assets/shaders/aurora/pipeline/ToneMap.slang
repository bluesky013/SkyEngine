/*
ACES fit adapted from Stephen Hill's implementation in BakingLab/ACES.hlsl:
https://github.com/TheRealMJP/BakingLab/blob/master/BakingLab/ACES.hlsl

MIT License
Copyright (c) 2016 MJP

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

#include <aurora/pipeline/ToneMapPass.slangh>

// Input and output are linear Rec.709; display encoding follows the transform.
float3 ACESFitted(float3 color)
{
    const float3x3 inputMatrix = float3x3(
        .59719, .35458, .04823,
        .07600, .90834, .01566,
        .02840, .13383, .83777);
    const float3x3 outputMatrix = float3x3(
        1.60475, -.53108, -.07367,
        -.10208, 1.10813, -.00605,
        -.00327, -.07276, 1.07602);
    float3 v = mul(inputMatrix, color);
    // Scale the rational polynomial before squaring to preserve extreme HDR highlights.
    float3 r = 1 / max(v, 1);
    float3 u = v * r;
    float3 a = u * u + .0245786 * u * r - .000090537 * r * r;
    float3 b = .983729 * u * u + .432951 * u * r + .238081 * r * r;
    return saturate(mul(outputMatrix, a / b));
}

float3 FilmicNeutralCurve(float3 color)
{
    // Fixed neutral-axis calibration: 18% scene gray maps to 18% display linear.
    // Log-domain joins and sigmoid slopes are derived in the Aurora display design.
    float3 stops = log2(max(color, 1e-10));
    float3 straight = 0.88 * (stops * 0.3010299957 + 0.9016408685);
    float3 toe = 0.9 / (1 + exp2(clamp(-1.698573974 * (stops + 1.296472902), -80, 80)));
    float3 shoulder = 1.04 - 1.56 / (1 + exp2(clamp(0.9799465233 * (stops + 2.013707377), -80, 80)));
    float3 low = select(stops < -1.296472902, toe, straight);
    float3 high = select(stops > -2.013707377, shoulder, straight);
    float3 blend = saturate((stops + 2.013707377) / 0.717234475);
    blend = blend * blend * (3 - 2 * blend);
    return max(lerp(low, high, blend), 0);
}

float3 FilmicCalibrated(float3 color)
{
    // Fixed Rec.709/D65 -> ACEScg/D60 display look; lighting stays in linear Rec.709.
    const float3x3 toAP1 = float3x3(
        .6130974024, .3395231461, .0473794514,
        .0701937225, .9163538791, .0134523986,
        .0206155929, .1095697729, .8698146341);
    const float3x3 expandAP1 = float3x3(
        1.3704123718, -.3292921877, -.0636831194,
        -.0834334917, 1.0970927480, -.0108613795,
        -.0257933209, -.0986257988, 1.2036949526);
    const float3x3 correctedAP0 = float3x3(
        .6698482121, .1263965000, .2037552880,
        .0431453900, .7723942803, .1844603298,
        -.0053224397, .0036165568, 1.0017058829);
    const float3x3 fromAP0 = float3x3(
        1.4514393161, -.2365107469, -.2149285693,
        -.0765537734, 1.1762296998, -.0996759264,
        .0083161484, -.0060324498, .9977163014);
    const float3x3 toOutput = float3x3(
        1.7719316184, -.6977724663, -.0741520006,
        -.1353659524, 1.2802088113, -.1448463805,
        -.0249448462, -.1447287480, 1.1696736207);
    const float3 luminanceAP1 = float3(.2722287168, .6740817658, .0536895174);
    float3 ap1 = mul(toAP1, color);
    float luminance = dot(ap1, luminanceAP1);
    float3 chroma = ap1 / max(luminance, 1e-10) - 1;
    float boundedLuminance = min(luminance, 16.0);
    float expansion = (1 - exp2(-4 * dot(chroma, chroma))) * (1 - exp2(-4 * boundedLuminance * boundedLuminance));
    float3 ap0 = mul(correctedAP0, lerp(ap1, mul(expandAP1, ap1), expansion));

    float peak = max(ap0.x, max(ap0.y, ap0.z));
    float low = min(ap0.x, min(ap0.y, ap0.z));
    float saturation = (max(peak, 1e-10) - max(low, 1e-10)) / max(peak, .01);
    float3 unit = ap0 / max(peak, 1e-10);
    float spread = sqrt(max(0, dot(unit, unit) - unit.x * unit.y - unit.y * unit.z - unit.z * unit.x));
    float yc = peak * (unit.x + unit.y + unit.z + 1.75 * spread) / 3;
    float x = (saturation - .4) * 5;
    float t = max(1 - abs(x * .5), 0);
    float glow = .025 * (1 + sign(x) * (1 - t * t)) * saturate(.08 / max(yc, 1e-10) - .5);
    ap0 *= 1 + glow;
    float hue = saturation > 1e-6 ? atan2(1.7320508076 * (unit.y - unit.z), 2 * unit.x - unit.y - unit.z) : 0;
    float redWeight = saturate(1 - abs(hue) / 1.1780972451);
    redWeight = redWeight * redWeight * (3 - 2 * redWeight);
    ap0.x += redWeight * redWeight * saturation * (.03 - ap0.x) * .18;

    ap1 = max(mul(fromAP0, ap0), 0);
    ap1 = lerp(float3(dot(ap1, luminanceAP1)), ap1, .96);
    float3 mapped = FilmicNeutralCurve(ap1);
    mapped = lerp(float3(dot(mapped, luminanceAP1)), mapped, .93);
    // The output matrix includes inverse blue correction; encode sRGB only after this conversion.
    return saturate(mul(toOutput, mapped));
}

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}

float4 FSMain(float4 position : SV_Position) : SV_Target
{
    float3 color = max(gHdrColor.SampleLevel(gHdrSampler, position.xy * gToneMap.display.xy, 0).rgb, 0);
    color *= exp2(gToneMap.display.z);
    color = gToneMap.mode == 2 ? FilmicCalibrated(color) : gToneMap.mode == 1 ? ACESFitted(color) : color / (1 + color);
    if (gToneMap.display.w > 0)
        color = select(color <= .0031308, color * 12.92, 1.055 * pow(color, 1 / 2.4) - .055);
    return float4(color, 1);
}
