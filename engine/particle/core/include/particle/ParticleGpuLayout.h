#pragma once

#include <core/math/Matrix4.h>
#include <core/math/Vector4.h>
#include <particle/ParticleOps.h>
#include <particle/ParticleState.h>

#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>
#include <vector>

namespace sky::particle {

    // All GPU ABI structs strictly use 16-byte aligned float4/uint4/Matrix4 fields for Vulkan/DX12/Metal layout parity.

    struct alignas(16) GpuStageOp {
        uint32_t opCode      = 0u;
        uint32_t flags       = 0u;
        uint32_t paramOffset = 0u; // Float4 index into ParamArena.
        uint32_t dynamicSlot = INVALID_PARTICLE_SLOT;
    };
    static_assert(sizeof(GpuStageOp) == 16 && alignof(GpuStageOp) == 16);
    static_assert(std::is_standard_layout_v<GpuStageOp> && std::is_trivially_copyable_v<GpuStageOp>);

    struct alignas(16) GpuEmitterFrameHeader {
        Matrix4  emitterToWorld = Matrix4::Identity();
        Matrix4  worldToEmitter = Matrix4::Identity();
        Vector4  emitterVelocityDt{0.f, 0.f, 0.f, 0.f};     // xyz=emitterVel, w=dt
        Vector4  advectionEmitterAge{0.f, 0.f, 0.f, 0.f};   // xyz=advectionVel, w=emitterNormAge
        Vector4  spawnHalfExtentPad{0.f, 0.f, 0.f, 0.f};    // xyz=cameraRelativeHalfExtent, w=emitterElapsedTime
        uint32_t spawnOpOffset  = 0u;
        uint32_t spawnOpCount   = 0u;
        uint32_t solverOpOffset = 0u;
        uint32_t solverOpCount  = 0u;
        uint32_t spawnCount     = 0u;
        uint32_t frameSeed      = 1u;
        uint32_t capacity       = 0u;
        uint32_t simSpace       = 0u;
        uint32_t lutWidth       = PARTICLE_LUT_WIDTH;
        uint32_t lutRows        = 0u;
        uint32_t subUvCols      = 1u;
        uint32_t subUvRows      = 1u;
    };
    static_assert(sizeof(GpuEmitterFrameHeader) == 224 && alignof(GpuEmitterFrameHeader) == 16);
    static_assert(std::is_standard_layout_v<GpuEmitterFrameHeader> && std::is_trivially_copyable_v<GpuEmitterFrameHeader>);

    // Matches Aurora CmdDispatch (offset 16) and CmdDrawLinear (offset 32).
    struct alignas(16) GpuEmitterCounterBlock {
        uint32_t freeCount     = 0u;
        uint32_t aliveCountIn  = 0u;
        uint32_t aliveCountOut = 0u;
        uint32_t totalSpawned  = 0u;

        uint32_t dispatchX   = 0u;
        uint32_t dispatchY   = 1u;
        uint32_t dispatchZ   = 1u;
        uint32_t dispatchPad = 0u;

        uint32_t vertexCount   = 6u;
        uint32_t instanceCount = 0u;
        uint32_t firstVertex   = 0u;
        uint32_t firstInstance = 0u;

        uint32_t killedCount   = 0u;
        uint32_t overflowDrops = 0u;
        uint32_t reserved0     = 0u;
        uint32_t reserved1     = 0u;
    };
    static_assert(sizeof(GpuEmitterCounterBlock) == 64 && alignof(GpuEmitterCounterBlock) == 16);
    static_assert(offsetof(GpuEmitterCounterBlock, dispatchX) == 16);
    static_assert(offsetof(GpuEmitterCounterBlock, vertexCount) == 32);
    static_assert(std::is_standard_layout_v<GpuEmitterCounterBlock> && std::is_trivially_copyable_v<GpuEmitterCounterBlock>);

    // ---- Stage Op GPU Parameter Blocks (each 16B-multiple, packed into variable-length float4 ParamArena) ----

    // Flags for GpuStageOp::flags:
    inline constexpr uint32_t GPU_OP_FLAG_WORLD_SPACE      = 1u << 0u;
    inline constexpr uint32_t GPU_OP_FLAG_SURFACE_ONLY     = 1u << 1u;
    inline constexpr uint32_t GPU_OP_FLAG_HEMISPHERE       = 1u << 2u;
    inline constexpr uint32_t GPU_OP_FLAG_INVERT_VOLUME    = 1u << 3u;
    inline constexpr uint32_t GPU_OP_FLAG_KILL_ON_COLLIDE  = 1u << 4u;
    inline constexpr uint32_t GPU_OP_FLAG_RANDOM_SUB_UV    = 1u << 5u;
    inline constexpr uint32_t GPU_OP_FLAG_APPLY_ADVECTION  = 1u << 6u;
    // Bits [8..11]: modifier/sub-mode enum value.
    inline constexpr uint32_t GPU_OP_MODE_SHIFT            = 8u;
    inline constexpr uint32_t GPU_OP_MODE_MASK             = 0xfu << GPU_OP_MODE_SHIFT;
    // Bits [12..15]: color mode or dynamic field mask.
    inline constexpr uint32_t GPU_OP_DYN_MASK_SHIFT        = 12u;

    struct alignas(16) GpuInitAttributesParams {
        Vector4 lifetimeSizeRange{1.f, 1.f, 0.25f, 0.25f}; // [lifeMin, lifeMax, sizeMin, sizeMax]
        Vector4 rotAngVelRange{0.f, 0.f, 0.f, 0.f};        // [rotMin, rotMax, angVelMin, angVelMax]
        Vector4 massSubUvRange{1.f, 1.f, 0.f, 0.f};        // [massMin, massMax, subUvMin, subUvMax]
        Vector4 sizeScale2DAndColorLut{1.f, 1.f, 0.f, 0.f}; // [scaleX, scaleY, colorLutRow, colorMode]
        Vector4 colorMin{1.f, 1.f, 1.f, 1.f};
        Vector4 colorMax{1.f, 1.f, 1.f, 1.f};
    };

    struct alignas(16) GpuShapePointParams {
        Vector4 offset{0.f, 0.f, 0.f, 0.f};
    };

    struct alignas(16) GpuShapeBoxParams {
        Matrix4 localTransform = Matrix4::Identity();
        Vector4 halfExtentPad{0.5f, 0.5f, 0.5f, 0.f};
    };

    struct alignas(16) GpuShapeSphereParams {
        Vector4 offsetRadius{0.f, 0.f, 0.f, 0.5f};      // xyz=offset, w=radius
        Vector4 shellAndFlags{1.f, 0.f, 0.f, 0.f};      // x=shellThickness
    };

    struct alignas(16) GpuShapeConeParams {
        Matrix4 localTransform = Matrix4::Identity();
        Vector4 geom{0.25f, 0.436332f, 0.f, 0.f};       // x=radius, y=coneHalfAngleRad, z=height
    };

    struct alignas(16) GpuShapeCylinderParams {
        Matrix4 localTransform = Matrix4::Identity();
        Vector4 geom{0.5f, 1.f, 0.f, 0.f};              // x=radius, y=height
    };

    struct alignas(16) GpuShapeRingParams {
        Matrix4 localTransform = Matrix4::Identity();
        Vector4 geom{0.3f, 0.5f, 0.f, 0.f};             // x=innerRadius, y=outerRadius
    };

    struct alignas(16) GpuShapeLineParams {
        Vector4 startPad{0.f, 0.f, 0.f, 0.f};
        Vector4 endPad{1.f, 0.f, 0.f, 0.f};
    };

    struct alignas(16) GpuVelocityLinearParams {
        Vector4 velMin{0.f, 1.f, 0.f, 0.f};             // xyz=min, w=isRange(0/1)
        Vector4 velMax{0.f, 1.f, 0.f, 0.f};
    };

    struct alignas(16) GpuVelocityRadialParams {
        Vector4 originAndSpeedMin{0.f, 0.f, 0.f, 1.f};  // xyz=originOffset, w=speedMin
        Vector4 speedMaxPad{1.f, 0.f, 0.f, 0.f};        // x=speedMax
    };

    struct alignas(16) GpuVelocityConeParams {
        Vector4 axisAndAngle{0.f, 1.f, 0.f, 0.349066f}; // xyz=unitAxis, w=coneAngleRad
        Vector4 speedRange{2.f, 2.f, 0.f, 0.f};         // x=min, y=max
    };

    struct alignas(16) GpuInheritVelocityParams {
        Vector4 ratioPad{0.5f, 0.f, 0.f, 0.f};
    };

    struct alignas(16) GpuVectorForceParams {
        Vector4 vectorAndStrength{0.f, -9.81f, 0.f, 1.f}; // xyz=accel/wind, w=strength
    };

    struct alignas(16) GpuPointAttractorParams {
        Vector4 centerRadius{0.f, 0.f, 0.f, 5.f};
        Vector4 falloffKillStrength{1.f, 0.f, 5.f, 0.f};  // x=falloff, y=killRadius, z=strength
    };

    struct alignas(16) GpuVortexParams {
        Vector4 originRadius{0.f, 0.f, 0.f, 4.f};
        Vector4 axisTangential{0.f, 1.f, 0.f, 3.f};       // xyz=unitAxis, w=tangentialStrength
        Vector4 radialPullPad{0.5f, 0.f, 0.f, 0.f};       // x=radialPull
    };

    struct alignas(16) GpuCurlNoiseParams {
        Vector4 freqAmpOctaves{1.5f, 1.f, 1.f, 0.f};      // x=freq, y=amp, z=octaves
        Vector4 scrollSpeedPad{0.f, 0.5f, 0.f, 0.f};
    };

    struct alignas(16) GpuSolveForcesParams {
        Vector4 dragAndLimits{0.f, 0.f, 0.f, 0.f};        // x=linearDrag, y=angularDrag, z=maxSpeed
    };

    struct alignas(16) GpuLutModifierParams {
        uint32_t lutRow      = 0u;
        uint32_t lutChannel  = 0u; // 0..3 for scalar channel, 0xF for RGBA
        uint32_t mode        = 0u; // ParticleModifierMode
        float    scale       = 1.f;
    };

    struct alignas(16) GpuColorBySpeedParams {
        uint32_t lutRow     = 0u;
        uint32_t mode       = 0u;
        float    minSpeed   = 0.f;
        float    invSpan    = 0.1f;
    };

    struct alignas(16) GpuSubUvParams {
        Vector4 gridAndFps{1.f, 1.f, 12.f, 0.f}; // x=cols, y=rows, z=fps, w=subUvMode
        uint32_t lutRow     = INVALID_PARTICLE_SLOT;
        uint32_t lutChannel = 0u;
        uint32_t pad0       = 0u;
        uint32_t pad1       = 0u;
    };

    struct alignas(16) GpuKillBoxParams {
        Vector4 minPad{-10.f, -10.f, -10.f, 0.f};
        Vector4 maxPad{10.f, 10.f, 10.f, 0.f};
    };

    struct alignas(16) GpuKillSphereParams {
        Vector4 centerRadius{0.f, 0.f, 0.f, 10.f};
    };

    struct alignas(16) GpuPlanarCollisionParams {
        Vector4 plane{0.f, 1.f, 0.f, 0.f};       // xyz=unitNormal, w=planeDistance
        Vector4 response{0.5f, 0.2f, 0.f, 0.f};  // x=bounce, y=friction, z=particleRadius
    };

    // ---- Pluggable Renderer 16B GPU Parameter Blocks ----

    struct alignas(16) GpuSpriteRenderParams {
        Vector4 pivotStretch{0.f, 0.f, 0.f, 0.f};         // x=pivotX, y=pivotY, z=velocityStretch, w=alignment
        Vector4 stretchLimitsSoft{0.f, 0.f, 0.5f, 0.f};   // x=minLen, y=maxLen, z=softFadeDistance, w=pad
    };

    struct alignas(16) GpuMeshRenderParams {
        Vector4 scaleCastShadow{1.f, 1.f, 1.f, 0.f};      // xyz=meshScale, w=castShadow
    };

    struct alignas(16) GpuRibbonRenderParams {
        Vector4 widthTessFace{0.1f, 1.f, 1.f, 0.f};       // x=width, y=tessellation, z=faceCamera
    };

    template <typename T>
    constexpr bool IsValidGpuParamBlock() noexcept
    {
        return (sizeof(T) % 16 == 0) && (alignof(T) == 16) && std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>;
    }

    static_assert(IsValidGpuParamBlock<GpuSpriteRenderParams>());
    static_assert(IsValidGpuParamBlock<GpuMeshRenderParams>());
    static_assert(IsValidGpuParamBlock<GpuRibbonRenderParams>());

    static_assert(IsValidGpuParamBlock<GpuInitAttributesParams>());
    static_assert(IsValidGpuParamBlock<GpuShapePointParams>());
    static_assert(IsValidGpuParamBlock<GpuShapeBoxParams>());
    static_assert(IsValidGpuParamBlock<GpuShapeSphereParams>());
    static_assert(IsValidGpuParamBlock<GpuShapeConeParams>());
    static_assert(IsValidGpuParamBlock<GpuShapeCylinderParams>());
    static_assert(IsValidGpuParamBlock<GpuShapeRingParams>());
    static_assert(IsValidGpuParamBlock<GpuShapeLineParams>());
    static_assert(IsValidGpuParamBlock<GpuVelocityLinearParams>());
    static_assert(IsValidGpuParamBlock<GpuVelocityRadialParams>());
    static_assert(IsValidGpuParamBlock<GpuVelocityConeParams>());
    static_assert(IsValidGpuParamBlock<GpuInheritVelocityParams>());
    static_assert(IsValidGpuParamBlock<GpuVectorForceParams>());
    static_assert(IsValidGpuParamBlock<GpuPointAttractorParams>());
    static_assert(IsValidGpuParamBlock<GpuVortexParams>());
    static_assert(IsValidGpuParamBlock<GpuCurlNoiseParams>());
    static_assert(IsValidGpuParamBlock<GpuSolveForcesParams>());
    static_assert(IsValidGpuParamBlock<GpuLutModifierParams>());
    static_assert(IsValidGpuParamBlock<GpuColorBySpeedParams>());
    static_assert(IsValidGpuParamBlock<GpuSubUvParams>());
    static_assert(IsValidGpuParamBlock<GpuKillBoxParams>());
    static_assert(IsValidGpuParamBlock<GpuKillSphereParams>());
    static_assert(IsValidGpuParamBlock<GpuPlanarCollisionParams>());

    template <typename T>
    uint32_t AppendGpuParamBlock(std::vector<Vector4> &arena, const T &block)
    {
        static_assert(IsValidGpuParamBlock<T>());
        constexpr uint32_t count  = static_cast<uint32_t>(sizeof(T) / sizeof(Vector4));
        const uint32_t     offset = static_cast<uint32_t>(arena.size());
        arena.resize(offset + count);
        std::memcpy(arena.data() + offset, &block, sizeof(T));
        return offset;
    }

    template <typename T>
    bool ReadGpuParamBlock(std::span<const Vector4> arena, uint32_t offset, T &out) noexcept
    {
        static_assert(IsValidGpuParamBlock<T>());
        constexpr uint32_t count = static_cast<uint32_t>(sizeof(T) / sizeof(Vector4));
        if (offset > arena.size() || count > arena.size() - offset)
            return false;
        std::memcpy(&out, arena.data() + offset, sizeof(T));
        return true;
    }

    inline uint32_t PackOpMode(uint32_t mode) noexcept
    {
        return (mode & 0xfu) << GPU_OP_MODE_SHIFT;
    }

    inline uint32_t UnpackOpMode(uint32_t flags) noexcept
    {
        return (flags & GPU_OP_MODE_MASK) >> GPU_OP_MODE_SHIFT;
    }

} // namespace sky::particle
