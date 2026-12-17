#include <particle/ParticleRibbonPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE       gRibbonTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE       gRibbonCloudOpticalDepth
#define AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE gRibbonMultipleScattering
#define AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE    gRibbonCloudScattering
#include <aurora/MediumTransport.slang>

struct VSOut {
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
};

// Segment layout (6 float4s/instance): [0]=(posA,hwA), [1]=(posB,hwB), [2]=(tanA,uA), [3]=(tanB,uB), [4]=colA, [5]=colB.
VSOut VSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint   base = instanceId * 6u;
    float4 s0   = gRibbonSegments[base + 0u];
    float4 s1   = gRibbonSegments[base + 1u];
    float4 s2   = gRibbonSegments[base + 2u];
    float4 s3   = gRibbonSegments[base + 3u];
    float4 s4   = gRibbonSegments[base + 4u];
    float4 s5   = gRibbonSegments[base + 5u];

    bool   isB  = (vertexId == 1u || vertexId == 2u || vertexId == 4u);
    float  side = (vertexId == 2u || vertexId == 4u || vertexId == 5u) ? 1.0 : -1.0;

    float3 pos     = isB ? s1.xyz : s0.xyz;
    float  halfW   = isB ? s1.w   : s0.w;
    float3 tangent = isB ? s3.xyz : s2.xyz;
    float  uCoord  = isB ? s3.w   : s2.w;
    float4 col     = isB ? s5     : s4;

    float3 right;
    if (gParticleRibbon.ribbonParams.x > 0.5) {
        float3 viewDir = gParticleRibbon.cameraPosition.xyz - pos;
        right          = cross(tangent, viewDir);
        float rLen     = length(right);
        right          = (rLen > 1e-5) ? (right / rLen) : gParticleRibbon.cameraRight.xyz;
    } else {
        float3 upAxis = abs(tangent.y) < 0.95 ? float3(0, 1, 0) : float3(1, 0, 0);
        right         = cross(tangent, upAxis);
        float rLen    = length(right);
        right         = (rLen > 1e-5) ? (right / rLen) : gParticleRibbon.cameraRight.xyz;
    }

    float3 world = pos + right * (side * halfW);
    VSOut  result;
    result.position = mul(gParticleRibbon.viewProjection, float4(world, 1.0));
    result.color    = col;
    result.world    = world;
    result.uv       = float2(uCoord, side * 0.5 + 0.5);
    return result;
}

float4 SampleRibbonColor(VSOut input)
{
    float4 tex   = gRibbonTexture.Sample(gRibbonSampler, input.uv);
    // Smooth cylindrical glow cross-section across ribbon width so trails look silky and luminous.
    float  edge         = saturate(1.0 - abs(input.uv.y * 2.0 - 1.0));
    float  crossProfile = (edge > 0.0) ? pow(edge, 1.35) : 0.0;
    float4 color        = tex * input.color;
    color.rgb *= (0.45 + 0.55 * crossProfile);
    color.a *= crossProfile;
    return color;
}

float4 FSMain(VSOut input) : SV_Target
{
    float4 color  = SampleRibbonColor(input);
    float3 origin = gParticleRibbon.cameraPosition.xyz;
    if (gParticleRibbon.cameraPosition.w > 0.5) {
        float3 offset = input.world - origin;
        origin += gParticleRibbon.cameraRight.xyz * dot(offset, gParticleRibbon.cameraRight.xyz) +
                  gParticleRibbon.cameraUp.xyz * dot(offset, gParticleRibbon.cameraUp.xyz);
    }
    MediumTransport medium =
        IntegrateMedium(DecodeMediumParameters(gParticleRibbon.volume), origin, input.world, gParticleRibbon.mediumColor.w < 1.5);
    float3 scattering = medium.scattering;
    color.rgb *= medium.transmittance;
    if (gParticleRibbon.mediumColor.w < 0.5)
        color.rgb += scattering;
    else if (gParticleRibbon.mediumColor.w < 1.5)
        color.rgb += scattering * color.a;
    return color;
}

float4 FSReactive(VSOut input) : SV_Target
{
    float4 color       = SampleRibbonColor(input);
    bool premultiplied = gParticleRibbon.mediumColor.w > 0.5 && gParticleRibbon.mediumColor.w < 1.5;
    if (color.a <= 0.001 && (!premultiplied || all(color.rgb == 0.0)))
        discard;
    return 1.0;
}
