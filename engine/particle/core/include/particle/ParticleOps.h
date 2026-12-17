#pragma once

#include <core/math/Vector2.h>
#include <particle/ParticleTypes.h>

#include <cstdint>
#include <variant>

namespace sky::particle {

    enum class ParticleOpCode : uint32_t {
        // Stage 1: EMITTER_INIT (CPU)
        EMITTER_LIFECYCLE = 0,
        EMITTER_WARMUP,
        EMITTER_SEED,
        EMITTER_BOUNDS,

        // Stage 2: EMITTER_UPDATE (CPU)
        SPAWN_RATE,
        SPAWN_BURST,
        SPAWN_PER_UNIT,
        EMITTER_RATE_SCALE,

        // Stage 3: PARTICLE_SPAWN (CPU / GPU)
        INIT_ATTRIBUTES,
        SPAWN_SHAPE_POINT,
        SPAWN_SHAPE_BOX,
        SPAWN_SHAPE_SPHERE,
        SPAWN_SHAPE_CONE,
        SPAWN_SHAPE_CYLINDER,
        SPAWN_SHAPE_RING,
        SPAWN_SHAPE_LINE,
        SPAWN_SHAPE_TORUS,
        INIT_VELOCITY_LINEAR,
        INIT_VELOCITY_RADIAL,
        INIT_VELOCITY_CONE,
        INHERIT_EMITTER_VELOCITY,
        INIT_VELOCITY_TANGENTIAL,

        // Stage 4: SOLVER_UPDATE (CPU / GPU)
        FORCE_GRAVITY,
        FORCE_WIND,
        FORCE_POINT_ATTRACTOR,
        FORCE_VORTEX,
        FORCE_CURL_NOISE,
        FORCE_ACCELERATION,
        FORCE_RADIAL_SPRING,
        SOLVE_FORCES_AND_VELOCITY,
        MOD_SIZE_OVER_LIFE,
        MOD_COLOR_OVER_LIFE,
        MOD_ROTATION_OVER_LIFE,
        MOD_VELOCITY_SCALE_OVER_LIFE,
        MOD_COLOR_BY_SPEED,
        MOD_SUB_UV,
        MOD_FLICKER,
        CONSTRAINT_KILL_BOX,
        CONSTRAINT_KILL_SPHERE,
        CONSTRAINT_PLANAR_COLLISION,
        CONSTRAINT_SPHERE_COLLISION,

        END
    };

    // ---- Stage 1: Emitter Init Ops (pure C++20 aggregates for reflection verification) ----

    struct EmitterLifecycleOp {
        float                  duration       = 2.f;
        float                  startDelay     = 0.f;
        ParticleLoopMode       loopMode       = ParticleLoopMode::INFINITE;
        uint32_t               loopCount      = 1u;
        ParticleCompletionMode completionMode = ParticleCompletionMode::COMPLETE_WHEN_EMPTY;
    };

    struct EmitterWarmupOp {
        float warmupSeconds = 0.f;
    };

    struct EmitterSeedOp {
        ParticleSeedMode seedMode  = ParticleSeedMode::AUTO;
        uint32_t         fixedSeed = 1u;
    };

    struct EmitterBoundsOp {
        ParticleBounds localBounds;
    };

    // ---- Stage 2: Emitter Update Ops ----

    struct SpawnRateOp {
        FloatParam rate = MakeFloatConst(10.f);
    };

    struct SpawnBurstOp {
        float    time        = 0.f;
        uint32_t countMin    = 10u;
        uint32_t countMax    = 10u;
        uint32_t cycles      = 1u;
        float    interval    = 0.f;
        float    probability = 1.f;
    };

    struct SpawnPerUnitOp {
        FloatParam ratePerMeter = MakeFloatConst(5.f);
        float      minSpeed     = 0.01f;
    };

    struct EmitterRateScaleOp {
        FloatParam rateScale = MakeFloatConst(1.f);
    };

    // ---- Stage 3: Particle Spawn Ops ----

    struct InitAttributesOp {
        FloatParam lifetime        = MakeFloatConst(1.f);
        FloatParam mass            = MakeFloatConst(1.f);
        FloatParam size            = MakeFloatConst(0.25f);
        Vector2    sizeScale2D{1.f, 1.f};
        ColorParam color           = MakeColorConst(Color{1.f, 1.f, 1.f, 1.f});
        FloatParam rotation        = MakeFloatConst(0.f);
        FloatParam angularVelocity = MakeFloatConst(0.f);
        FloatParam initialSubUv    = MakeFloatConst(0.f);
        bool       randomSubUvCell = false;
    };

    struct SpawnShapePointOp {
        Vector3 offset{0.f, 0.f, 0.f};
    };

    struct SpawnShapeBoxOp {
        Vector3 offset{0.f, 0.f, 0.f};
        Vector3 rotationEuler{0.f, 0.f, 0.f};
        Vector3 halfExtent{0.5f, 0.5f, 0.5f};
        bool    surfaceOnly = false;
    };

    struct SpawnShapeSphereOp {
        Vector3 offset{0.f, 0.f, 0.f};
        float   radius         = 0.5f;
        float   shellThickness = 1.f;
        bool    surfaceOnly    = false;
        bool    hemisphere     = false;
    };

    struct SpawnShapeConeOp {
        Vector3 offset{0.f, 0.f, 0.f};
        Vector3 rotationEuler{0.f, 0.f, 0.f};
        float   radius        = 0.25f;
        float   coneAngleDeg  = 25.f;
        float   height        = 0.f;
        bool    surfaceOnly   = false;
    };

    struct SpawnShapeCylinderOp {
        Vector3 offset{0.f, 0.f, 0.f};
        Vector3 rotationEuler{0.f, 0.f, 0.f};
        float   radius        = 0.5f;
        float   height        = 1.f;
        bool    surfaceOnly   = false;
    };

    struct SpawnShapeRingOp {
        Vector3                  offset{0.f, 0.f, 0.f};
        Vector3                  rotationEuler{0.f, 0.f, 0.f};
        float                    innerRadius   = 0.3f;
        float                    outerRadius   = 0.5f;
        float                    arcAngleDeg   = 360.f;
        float                    startAngleDeg = 0.f;
        ParticleRingDistribution distribution  = ParticleRingDistribution::RANDOM;
        FloatParam               radiusScale   = MakeFloatConst(1.f);
    };

    struct SpawnShapeLineOp {
        Vector3 start{0.f, 0.f, 0.f};
        Vector3 end{1.f, 0.f, 0.f};
    };

    struct SpawnShapeTorusOp {
        Vector3 offset{0.f, 0.f, 0.f};
        Vector3 rotationEuler{0.f, 0.f, 0.f};
        float   majorRadius = 1.f;
        float   minorRadius = 0.25f;
        float   arcAngleDeg = 360.f;
        bool    surfaceOnly = false;
    };

    struct InitVelocityLinearOp {
        Vec3Param velocity = MakeVec3Const(Vector3{0.f, 1.f, 0.f});
    };

    struct InitVelocityRadialOp {
        FloatParam speed = MakeFloatConst(1.f);
        Vector3    originOffset{0.f, 0.f, 0.f};
    };

    struct InitVelocityConeOp {
        FloatParam speed        = MakeFloatConst(2.f);
        float      coneAngleDeg = 20.f;
        Vector3    axis{0.f, 1.f, 0.f};
    };

    struct InheritEmitterVelocityOp {
        float ratio = 0.5f;
    };

    struct InitVelocityTangentialOp {
        Vector3    origin{0.f, 0.f, 0.f};
        Vector3    axis{0.f, 1.f, 0.f};
        FloatParam tangentialSpeed = MakeFloatConst(5.f);
        FloatParam radialSpeed     = MakeFloatConst(0.f);
        FloatParam axialSpeed      = MakeFloatConst(0.f);
    };

    // ---- Stage 4: Solver Update Ops ----

    struct GravityForceOp {
        Vec3Param        acceleration = MakeVec3Const(Vector3{0.f, -9.81f, 0.f});
        FloatParam       strength     = MakeFloatConst(1.f);
        ParticleSimSpace space        = ParticleSimSpace::WORLD;
    };

    struct WindForceOp {
        Vec3Param        velocity = MakeVec3Const(Vector3{1.f, 0.f, 0.f});
        FloatParam       strength = MakeFloatConst(1.f);
        ParticleSimSpace space    = ParticleSimSpace::WORLD;
    };

    struct PointAttractorForceOp {
        Vector3          center{0.f, 0.f, 0.f};
        float            radius     = 5.f;
        float            falloff    = 1.f;
        float            killRadius = 0.f;
        FloatParam       strength   = MakeFloatConst(5.f);
        ParticleSimSpace space      = ParticleSimSpace::LOCAL;
    };

    struct VortexForceOp {
        Vector3          origin{0.f, 0.f, 0.f};
        Vector3          axis{0.f, 1.f, 0.f};
        float            radius             = 4.f;
        FloatParam       tangentialStrength = MakeFloatConst(3.f);
        FloatParam       radialPull         = MakeFloatConst(0.5f);
        ParticleSimSpace space              = ParticleSimSpace::LOCAL;
    };

    struct CurlNoiseForceOp {
        float            frequency = 1.5f;
        FloatParam       amplitude = MakeFloatConst(1.f);
        Vector3          scrollSpeed{0.f, 0.5f, 0.f};
        uint32_t         octaves = 1u;
        ParticleSimSpace space   = ParticleSimSpace::WORLD;
    };

    struct AccelerationForceOp {
        Vec3Param        acceleration = MakeVec3Const(Vector3{0.f, 0.f, 0.f});
        FloatParam       strength     = MakeFloatConst(1.f);
        ParticleSimSpace space        = ParticleSimSpace::LOCAL;
    };

    struct RadialSpringForceOp {
        Vector3          origin{0.f, 0.f, 0.f};
        Vector3          axis{0.f, 1.f, 0.f};
        FloatParam       targetRadius   = MakeFloatConst(2.f);
        FloatParam       stiffness      = MakeFloatConst(25.f);
        float            damping        = 3.f;
        float            axialStiffness = 10.f;
        bool             cylindrical    = true;
        ParticleSimSpace space          = ParticleSimSpace::LOCAL;
    };

    struct SolveForcesOp {
        FloatParam linearDrag    = MakeFloatConst(0.f);
        float      angularDrag   = 0.f;
        float      maxSpeed      = 0.f;
        float      quadraticDrag = 0.f;
    };

    struct SizeOverLifeOp {
        ParticleModifierMode mode = ParticleModifierMode::MULTIPLY_INITIAL;
        FloatCurve           curve;
    };

    struct ColorOverLifeOp {
        ParticleModifierMode mode = ParticleModifierMode::MULTIPLY_INITIAL;
        ColorGradient        gradient;
    };

    struct RotationOverLifeOp {
        ParticleModifierMode mode = ParticleModifierMode::ADD;
        FloatCurve           curve;
    };

    struct VelocityScaleOverLifeOp {
        FloatCurve curve;
    };

    struct ColorBySpeedOp {
        ParticleModifierMode mode     = ParticleModifierMode::MULTIPLY_INITIAL;
        float                minSpeed = 0.f;
        float                maxSpeed = 10.f;
        ColorGradient        gradient;
    };

    struct SubUvAnimationOp {
        ParticleSubUvMode mode    = ParticleSubUvMode::LINEAR_OVER_LIFE;
        uint32_t          columns = 1u;
        uint32_t          rows    = 1u;
        float             fps     = 12.f;
        FloatCurve        frameCurve;
    };

    struct FlickerOverLifeOp {
        float frequency   = 12.f;
        float amplitude   = 0.5f;
        float phaseJitter = 1.f;
        bool  affectAlpha = true;
        bool  affectSize  = false;
    };

    struct KillBoxConstraintOp {
        Vector3          min{-10.f, -10.f, -10.f};
        Vector3          max{10.f, 10.f, 10.f};
        bool             invert = false;
        ParticleSimSpace space  = ParticleSimSpace::WORLD;
    };

    struct KillSphereConstraintOp {
        Vector3          center{0.f, 0.f, 0.f};
        float            radius = 10.f;
        bool             invert = false;
        ParticleSimSpace space  = ParticleSimSpace::WORLD;
    };

    struct PlanarCollisionConstraintOp {
        Vector3          planeNormal{0.f, 1.f, 0.f};
        float            planeDistance  = 0.f;
        float            bounce         = 0.5f;
        float            friction       = 0.2f;
        float            particleRadius = 0.f;
        bool             killOnCollide  = false;
        ParticleSimSpace space          = ParticleSimSpace::WORLD;
    };

    struct SphereCollisionConstraintOp {
        Vector3          center{0.f, 0.f, 0.f};
        float            radius         = 1.f;
        float            bounce         = 0.5f;
        float            friction       = 0.2f;
        float            particleRadius = 0.f;
        bool             inside         = false;
        bool             killOnCollide  = false;
        ParticleSimSpace space          = ParticleSimSpace::WORLD;
    };

    using ParticleOpPayload = std::variant<
        EmitterLifecycleOp,
        EmitterWarmupOp,
        EmitterSeedOp,
        EmitterBoundsOp,
        SpawnRateOp,
        SpawnBurstOp,
        SpawnPerUnitOp,
        EmitterRateScaleOp,
        InitAttributesOp,
        SpawnShapePointOp,
        SpawnShapeBoxOp,
        SpawnShapeSphereOp,
        SpawnShapeConeOp,
        SpawnShapeCylinderOp,
        SpawnShapeRingOp,
        SpawnShapeLineOp,
        SpawnShapeTorusOp,
        InitVelocityLinearOp,
        InitVelocityRadialOp,
        InitVelocityConeOp,
        InheritEmitterVelocityOp,
        InitVelocityTangentialOp,
        GravityForceOp,
        WindForceOp,
        PointAttractorForceOp,
        VortexForceOp,
        CurlNoiseForceOp,
        AccelerationForceOp,
        RadialSpringForceOp,
        SolveForcesOp,
        SizeOverLifeOp,
        ColorOverLifeOp,
        RotationOverLifeOp,
        VelocityScaleOverLifeOp,
        ColorBySpeedOp,
        SubUvAnimationOp,
        FlickerOverLifeOp,
        KillBoxConstraintOp,
        KillSphereConstraintOp,
        PlanarCollisionConstraintOp,
        SphereCollisionConstraintOp>;

    static_assert(std::variant_size_v<ParticleOpPayload> == static_cast<size_t>(ParticleOpCode::END));

    struct ParticleStageOpNode {
        Name              name;
        bool              enabled = true;
        ParticleOpPayload payload;
    };

    constexpr ParticleOpCode GetOpCode(const ParticleOpPayload &payload) noexcept
    {
        return static_cast<ParticleOpCode>(payload.index());
    }

    constexpr ParticleStage GetOpStage(ParticleOpCode code) noexcept
    {
        const auto raw = static_cast<uint32_t>(code);
        if (raw < static_cast<uint32_t>(ParticleOpCode::SPAWN_RATE))
            return ParticleStage::EMITTER_INIT;
        if (raw < static_cast<uint32_t>(ParticleOpCode::INIT_ATTRIBUTES))
            return ParticleStage::EMITTER_UPDATE;
        if (raw < static_cast<uint32_t>(ParticleOpCode::FORCE_GRAVITY))
            return ParticleStage::PARTICLE_SPAWN;
        if (raw < static_cast<uint32_t>(ParticleOpCode::END))
            return ParticleStage::SOLVER_UPDATE;
        return ParticleStage::END;
    }

    constexpr bool IsGpuSupportedOp(ParticleOpCode code) noexcept
    {
        const auto stage = GetOpStage(code);
        return stage == ParticleStage::EMITTER_INIT || stage == ParticleStage::EMITTER_UPDATE ||
               stage == ParticleStage::PARTICLE_SPAWN || stage == ParticleStage::SOLVER_UPDATE;
    }

} // namespace sky::particle
