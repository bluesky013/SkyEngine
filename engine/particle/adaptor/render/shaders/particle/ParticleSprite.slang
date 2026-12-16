#include <particle/ParticleSpritePass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE       gParticleTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE       gParticleCloudOpticalDepth
#define AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE gParticleMultipleScattering
#define AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE    gParticleCloudScattering
#include <aurora/MediumTransport.slang>

struct VSOut {
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
};

VSOut VSMain(uint id : SV_VertexID, float4 i0 : INSTANCE0, float4 i1 : INSTANCE1, float4 i2 : INSTANCE2, float4 i3 : INSTANCE3)
{
    const float2 corners[6] = {float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1)};
    float2       c          = corners[id];
    float2       velScreen  = float2(dot(i2.yzw, gParticleSprite.cameraRight.xyz), dot(i2.yzw, gParticleSprite.cameraUp.xyz));
    float        screenLen  = length(velScreen);
    float3       world;
    if (screenLen > 1e-4) {
        // Screen-plane velocity-aligned streak: head at i0.xyz (uv.y = 0) and tail trailing along -velocity (uv.y = 1).
        float2 dir2    = velScreen / screenLen;
        float3 axisY   = gParticleSprite.cameraRight.xyz * dir2.x + gParticleSprite.cameraUp.xyz * dir2.y;
        float3 axisX   = gParticleSprite.cameraRight.xyz * dir2.y - gParticleSprite.cameraUp.xyz * dir2.x;
        float  halfLen = i0.w + 0.5 * screenLen;
        world          = i0.xyz - axisY * (0.5 * screenLen) + axisX * (-c.x * i0.w) + axisY * (-c.y * halfLen);
    } else {
        float  s       = sin(i2.x);
        float  co      = cos(i2.x);
        float2 rotated = float2(c.x * co - c.y * s, c.x * s + c.y * co);
        world          = i0.xyz + (gParticleSprite.cameraRight.xyz * rotated.x + gParticleSprite.cameraUp.xyz * rotated.y) * i0.w;
    }
    VSOut result;
    result.position = mul(gParticleSprite.viewProjection, float4(world, 1));
    result.color    = i1;
    result.world    = world;
    result.uv       = i3.xy + (c * 0.5 + 0.5) * i3.zw;
    return result;
}

float4 FSMain(VSOut input) : SV_Target
{
    float4 color  = gSpriteTexture.Sample(gSpriteSampler, input.uv) * input.color;
    float3 origin = gParticleSprite.cameraPosition.xyz;
    if (gParticleSprite.cameraPosition.w > 0.5) {
        float3 offset = input.world - origin;
        origin += gParticleSprite.cameraRight.xyz * dot(offset, gParticleSprite.cameraRight.xyz) +
                  gParticleSprite.cameraUp.xyz * dot(offset, gParticleSprite.cameraUp.xyz);
    }
    MediumTransport medium =
        IntegrateMedium(DecodeMediumParameters(gParticleSprite.volume), origin, input.world, gParticleSprite.mediumColor.w < 1.5);
    float3 scattering = medium.scattering;
    color.rgb *= medium.transmittance;
    if (gParticleSprite.mediumColor.w < 0.5)
        color.rgb += scattering;
    else if (gParticleSprite.mediumColor.w < 1.5)
        color.rgb += scattering * color.a;
    return color;
}

float4 FSReactive(VSOut input) : SV_Target
{
    float4 color = gSpriteTexture.Sample(gSpriteSampler, input.uv) * input.color;
    bool premultiplied = gParticleSprite.mediumColor.w > .5 && gParticleSprite.mediumColor.w < 1.5;
    if (color.a <= 0 && (!premultiplied || all(color.rgb == 0))) discard;
    return 1;
}
