#include <particle/ParticleMeshPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE       gMeshTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE       gMeshCloudOpticalDepth
#define AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE gMeshMultipleScattering
#define AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE    gMeshCloudScattering
#include <aurora/MediumTransport.slang>

struct VSOut {
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
    float3 normal : TEXCOORD2;
};

float3 SafeNormMesh(float3 v, float3 fallback)
{
    float l2 = dot(v, v);
    return l2 > 1e-10 ? (v * rsqrt(l2)) : fallback;
}

VSOut VSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint pIdx = (gParticleMesh.meshFlags.y > 0.5) ? gAliveIndices[instanceId] : instanceId;
    uint base = pIdx * 6u;
    float4 w0 = gParticleStates[base + 0u]; // position.xyz, age
    float4 w1 = gParticleStates[base + 1u]; // velocity.xyz, lifetime
    float4 w2 = gParticleStates[base + 2u]; // color.rgba
    float4 w3 = gParticleStates[base + 3u]; // size, rotation, angularVelocity, subUv

    bool isLocal    = (gParticleMesh.meshFlags.x > 0.5);
    float3 worldPos = isLocal ? mul(gParticleMesh.emitterToWorld, float4(w0.xyz, 1.0)).xyz : w0.xyz;
    float3 worldVel = isLocal ? mul(gParticleMesh.emitterToWorld, float4(w1.xyz, 0.0)).xyz : w1.xyz;

    float4 v0 = gMeshVertices[vertexId * 2u + 0u]; // pos.xyz, u
    float4 v1 = gMeshVertices[vertexId * 2u + 1u]; // normal.xyz, v

    float3 basisX = float3(1, 0, 0);
    float3 basisY = float3(0, 1, 0);
    float3 basisZ = float3(0, 0, 1);

    float s       = sin(w3.y);
    float co      = cos(w3.y);
    float3 sc     = gParticleMesh.meshScaleEmissive.xyz * max(0.0, w3.x);
    float3 invSc  = float3(abs(sc.x) > 1e-5 ? (1.0 / sc.x) : 1.0,
                           abs(sc.y) > 1e-5 ? (1.0 / sc.y) : 1.0,
                           abs(sc.z) > 1e-5 ? (1.0 / sc.z) : 1.0);
    float3 lp     = v0.xyz * sc;
    float3 ln     = v1.xyz * invSc;
    float3 world;
    float3 wNorm;
    if (gParticleMesh.meshFlags.z > 0.5 && dot(worldVel, worldVel) > 1e-6) {
        // Right-handed basis aligned with +Y along velocity and rotated around velocity by particle rotation.
        basisY       = normalize(worldVel);
        float3 refAx = abs(basisY.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
        float3 rawX  = SafeNormMesh(cross(refAx, basisY), float3(1, 0, 0));
        float3 rawZ  = cross(rawX, basisY);
        basisX       = rawX * co + rawZ * s;
        basisZ       = -rawX * s + rawZ * co;
        world        = worldPos + basisX * lp.x + basisY * lp.y + basisZ * lp.z;
        wNorm        = SafeNormMesh(basisX * ln.x + basisY * ln.y + basisZ * ln.z, float3(0, 1, 0));
    } else {
        // Spin cleanly around Z (transformed by emitterToWorld when simulated in LOCAL space).
        basisX            = float3(co, s, 0);
        basisY            = float3(-s, co, 0);
        basisZ            = float3(0, 0, 1);
        float3 localOff   = basisX * lp.x + basisY * lp.y + basisZ * lp.z;
        float3 localNorm  = basisX * ln.x + basisY * ln.y + basisZ * ln.z;
        if (isLocal) {
            float3 c0 = mul(gParticleMesh.emitterToWorld, float4(1, 0, 0, 0)).xyz;
            float3 c1 = mul(gParticleMesh.emitterToWorld, float4(0, 1, 0, 0)).xyz;
            float3 c2 = mul(gParticleMesh.emitterToWorld, float4(0, 0, 1, 0)).xyz;
            world     = worldPos + c0 * localOff.x + c1 * localOff.y + c2 * localOff.z;
            float3 n0 = cross(c1, c2);
            float3 n1 = cross(c2, c0);
            float3 n2 = cross(c0, c1);
            float sgn = (dot(c0, n0) < 0.0) ? -1.0 : 1.0;
            wNorm     = SafeNormMesh((n0 * localNorm.x + n1 * localNorm.y + n2 * localNorm.z) * sgn, float3(0, 1, 0));
        } else {
            world = worldPos + localOff;
            wNorm = SafeNormMesh(localNorm, float3(0, 1, 0));
        }
    }

    VSOut result;
    result.position = mul(gParticleMesh.viewProjection, float4(world, 1.0));
    result.color    = w2;
    result.uv       = float2(v0.w, v1.w);
    result.world    = world;
    result.normal   = wNorm;
    return result;
}

float4 ShadeMesh(VSOut input)
{
    float4 tex   = gMeshTexture.Sample(gMeshSampler, input.uv);
    float4 color = tex * input.color;
    float3 n = SafeNormMesh(input.normal, float3(0, 1, 0));
    if (gParticleMesh.meshFlags.w > 0.5) {
        float3 toCam = (gParticleMesh.cameraPosition.w > 0.5) ? cross(gParticleMesh.cameraRight.xyz, gParticleMesh.cameraUp.xyz)
                                                              : (gParticleMesh.cameraPosition.xyz - input.world);
        if (dot(n, toCam) < 0.0)
            n = -n;
    }
    float3 lDir = SafeNormMesh(gParticleMesh.lightDir.xyz, normalize(float3(0.4, 0.85, 0.35)));
    float  ndl   = saturate(dot(n, lDir));
    float  hemi  = 0.45 + 0.55 * saturate(n.y * 0.5 + 0.5);
    float  emiss = max(0.0, gParticleMesh.meshScaleEmissive.w);

    if (gParticleMesh.mediumColor.w >= 1.5) {
        // Additive glowing shards/rings preserve 3D facet depth with HDR emissive boost.
        color.rgb *= emiss * (0.65 + 0.35 * hemi);
    } else {
        float lit = 0.35 * hemi + 0.65 * ndl;
        color.rgb *= (lit + max(0.0, emiss - 1.0));
    }
    return color;
}

float4 FSMain(VSOut input) : SV_Target
{
    float4 color  = ShadeMesh(input);
    float3 origin = gParticleMesh.cameraPosition.xyz;
    if (gParticleMesh.cameraPosition.w > 0.5) {
        float3 offset = input.world - origin;
        origin += gParticleMesh.cameraRight.xyz * dot(offset, gParticleMesh.cameraRight.xyz) +
                  gParticleMesh.cameraUp.xyz * dot(offset, gParticleMesh.cameraUp.xyz);
    }
    MediumTransport medium =
        IntegrateMedium(DecodeMediumParameters(gParticleMesh.volume), origin, input.world, gParticleMesh.mediumColor.w < 1.5);
    float3 scattering = medium.scattering;
    color.rgb *= medium.transmittance;
    if (gParticleMesh.mediumColor.w < 0.5)
        color.rgb += scattering;
    else if (gParticleMesh.mediumColor.w < 1.5)
        color.rgb += scattering * color.a;
    return color;
}

float4 FSReactive(VSOut input) : SV_Target
{
    float4 color       = gMeshTexture.Sample(gMeshSampler, input.uv) * input.color;
    bool premultiplied = gParticleMesh.mediumColor.w > 0.5 && gParticleMesh.mediumColor.w < 1.5;
    if (color.a <= 0.001 && (!premultiplied || all(color.rgb == 0.0)))
        discard;
    return 1.0;
}
