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

float3 SafeNormSprite(float3 v, float3 fallback)
{
    float l2 = dot(v, v);
    return l2 > 1e-10 ? (v * rsqrt(l2)) : fallback;
}

bool TryLinearViewDepth(float rawDepth, float4 proj, out float forwardDepth)
{
    float w = proj.z * rawDepth + proj.w;
    if (!isfinite(w) || abs(w) < 1e-8) {
        forwardDepth = 0.0;
        return false;
    }
    forwardDepth = -(proj.x * rawDepth + proj.y) / w;
    return isfinite(forwardDepth);
}

float ComputeSoftFade(float4 svPos)
{
    float invFade = gParticleSprite.softParams.x;
    if (invFade <= 0.0)
        return 1.0;
    float2 depthUv = svPos.xy * gParticleSprite.softParams.zw;
    float sceneRaw = gSceneDepth.SampleLevel(gDepthSampler, depthUv, 0.0);
    bool revDepth  = (gParticleSprite.softParams.y > 0.5);
    if (!isfinite(sceneRaw) || (revDepth ? (sceneRaw <= 0.0) : (sceneRaw >= 1.0)))
        return 1.0;
    float sceneZ = 0.0;
    float partZ  = 0.0;
    if (!TryLinearViewDepth(sceneRaw, gParticleSprite.projParams, sceneZ) ||
        !TryLinearViewDepth(svPos.z, gParticleSprite.projParams, partZ))
        return 1.0;
    float t = saturate((sceneZ - partZ) * invFade);
    return t * t * (3.0 - 2.0 * t);
}

VSOut VSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    const float2 corners[6] = {
        float2(-1, -1), float2(1, -1), float2(1, 1),
        float2(-1, -1), float2(1, 1), float2(-1, 1)
    };
    float2 c = corners[vertexId];

    uint pIdx = (gParticleSprite.spriteParams1.w > 0.5) ? gAliveIndices[instanceId] : instanceId;
    uint base = pIdx * 6u;
    float4 w0 = gParticleStates[base + 0u]; // position.xyz, age
    float4 w1 = gParticleStates[base + 1u]; // velocity.xyz, lifetime
    float4 w2 = gParticleStates[base + 2u]; // color.rgba
    float4 w3 = gParticleStates[base + 3u]; // size, rotation, angularVelocity, subUv
    float4 w4 = gParticleStates[base + 4u]; // initialSize.xy, invMass, custom0

    bool isLocal = (gParticleSprite.spriteParams0.y > 0.5);
    float3 worldPos = isLocal ? mul(gParticleSprite.emitterToWorld, float4(w0.xyz, 1.0)).xyz : w0.xyz;
    float3 worldVel = isLocal ? mul(gParticleSprite.emitterToWorld, float4(w1.xyz, 0.0)).xyz : w1.xyz;

    float aspect = (w4.x > 1e-5) ? (w4.y / w4.x) : 1.0;
    float halfW  = w3.x;
    float halfH  = w3.x * aspect;
    float2 localCorner = c - gParticleSprite.spriteParams1.yz * 2.0;

    uint alignment      = uint(gParticleSprite.spriteParams0.x + 0.5);
    float velStretch    = max(0.0, gParticleSprite.spriteParams0.z);
    float2 rawVelScreen = float2(dot(worldVel, gParticleSprite.cameraRight.xyz), dot(worldVel, gParticleSprite.cameraUp.xyz));
    float rawScreenLen  = length(rawVelScreen);

    float3 world;
    if (alignment == 3u) {
        // World-space oriented plane perpendicular to facingAxis (e.g. eldritch runes, ground decals, portal rings).
        float3 n       = SafeNormSprite(gParticleSprite.facingAxis.xyz, float3(0, 0, 1));
        float3 refAxis = abs(n.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
        float3 axisX   = SafeNormSprite(cross(refAxis, n), float3(1, 0, 0));
        float3 axisY   = cross(n, axisX);
        float s        = sin(w3.y);
        float co       = cos(w3.y);
        float2 scaled  = float2(localCorner.x * halfW, localCorner.y * halfH);
        float2 rotated = float2(scaled.x * co - scaled.y * s, scaled.x * s + scaled.y * co);
        world          = worldPos + axisX * rotated.x + axisY * rotated.y;
    } else if (alignment == 2u) {
        float3 upAxis  = SafeNormSprite(gParticleSprite.facingAxis.xyz, float3(0, 1, 0));
        float3 viewDir = SafeNormSprite(gParticleSprite.cameraPosition.xyz - worldPos, float3(0, 0, 1));
        float3 side    = cross(upAxis, viewDir);
        float sideLen  = length(side);
        side           = sideLen > 1e-4 ? (side / sideLen) : gParticleSprite.cameraRight.xyz;
        world          = worldPos + side * (localCorner.x * halfW) + upAxis * (localCorner.y * halfH);
    } else if ((alignment == 1u || velStretch > 0.0) && rawScreenLen > 1e-4) {
        float stretchedLen = rawScreenLen * velStretch;
        float clampedLen   = max(stretchedLen, gParticleSprite.spriteParams0.w);
        if (gParticleSprite.spriteParams1.x > 0.0)
            clampedLen = min(clampedLen, gParticleSprite.spriteParams1.x);
        float2 dir2   = rawVelScreen / rawScreenLen;
        float3 axisY  = gParticleSprite.cameraRight.xyz * dir2.x + gParticleSprite.cameraUp.xyz * dir2.y;
        float3 axisX  = gParticleSprite.cameraRight.xyz * dir2.y - gParticleSprite.cameraUp.xyz * dir2.x;
        float halfLen = halfH + 0.5 * clampedLen;
        world         = worldPos - axisY * (0.5 * clampedLen) + axisX * (-localCorner.x * halfW) + axisY * (-localCorner.y * halfLen);
    } else {
        float s        = sin(w3.y);
        float co       = cos(w3.y);
        float2 scaled  = float2(localCorner.x * halfW, localCorner.y * halfH);
        float2 rotated = float2(scaled.x * co - scaled.y * s, scaled.x * s + scaled.y * co);
        world          = worldPos + gParticleSprite.cameraRight.xyz * rotated.x + gParticleSprite.cameraUp.xyz * rotated.y;
    }

    uint cols  = max(1u, uint(gParticleSprite.subUvParams.x + 0.5));
    uint rows  = max(1u, uint(gParticleSprite.subUvParams.y + 0.5));
    uint total = cols * rows;
    uint cell  = min(uint(max(0.0, floor(w3.w))), total - 1u);
    float2 cellOrigin = float2(float(cell % cols) / float(cols), float(cell / cols) / float(rows));
    float2 cellSize   = float2(1.0 / float(cols), 1.0 / float(rows));

    VSOut result;
    result.position = mul(gParticleSprite.viewProjection, float4(world, 1.0));
    result.color    = w2;
    result.world    = world;
    result.uv       = cellOrigin + (c * 0.5 + 0.5) * cellSize;
    return result;
}

float4 FSMain(VSOut input) : SV_Target
{
    float4 color  = gSpriteTexture.Sample(gSpriteSampler, input.uv) * input.color;
    color.rgb    *= max(0.0, gParticleSprite.facingAxis.w);

    float softFade = ComputeSoftFade(input.position);
    color.a       *= softFade;
    if (gParticleSprite.mediumColor.w > 0.5 && gParticleSprite.mediumColor.w < 1.5)
        color.rgb *= softFade;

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
    float4 color       = gSpriteTexture.Sample(gSpriteSampler, input.uv) * input.color;
    float softFade     = ComputeSoftFade(input.position);
    color.a           *= softFade;
    bool premultiplied = gParticleSprite.mediumColor.w > 0.5 && gParticleSprite.mediumColor.w < 1.5;
    if (premultiplied)
        color.rgb *= softFade;
    if (color.a <= 0.0 && (!premultiplied || all(color.rgb == 0.0)))
        discard;
    return 1.0;
}
