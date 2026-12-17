#include <particle/assets/ParticleReflection.h>

#include <framework/serialization/PropertyCommon.h>
#include <particle/ParticleGpuContract.h>
#include <particle/ParticleState.h>

namespace sky::particle {
    namespace {
        constexpr uint32_t kMin      = static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN);
        constexpr uint32_t kMax      = static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX);
        constexpr uint32_t kAsset    = static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE);
        constexpr uint32_t kReadOnly = static_cast<uint32_t>(CommonPropertyKey::READONLY);
    } // namespace

#define SKY_PF(Struct, Field) .Member<&Struct::Field>(#Field)
#define SKY_PE(EnumType, Val) .Enum(EnumType::Val, #Val)

    bool RegisterParticleReflection(SerializationContext *ctx)
    {
        if (!ctx)
            return false;
        bool ok = true;
        auto &cat = *ParticleOpCatalog::Get();
        cat.Clear();

        // ---- Enums (all bounded with exclusive END upper bound) ----
        ok = ctx->Register<ParticleSimTarget>("ParticleSimTarget")
                 SKY_PE(ParticleSimTarget, CPU)
                 SKY_PE(ParticleSimTarget, GPU)
                 .EnumRange(ParticleSimTarget::CPU, ParticleSimTarget::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleSimSpace>("ParticleSimSpace")
                 SKY_PE(ParticleSimSpace, WORLD)
                 SKY_PE(ParticleSimSpace, LOCAL)
                 .EnumRange(ParticleSimSpace::WORLD, ParticleSimSpace::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleStage>("ParticleStage")
                 SKY_PE(ParticleStage, EMITTER_INIT)
                 SKY_PE(ParticleStage, EMITTER_UPDATE)
                 SKY_PE(ParticleStage, PARTICLE_SPAWN)
                 SKY_PE(ParticleStage, SOLVER_UPDATE)
                 SKY_PE(ParticleStage, RENDER)
                 .EnumRange(ParticleStage::EMITTER_INIT, ParticleStage::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleLoopMode>("ParticleLoopMode")
                 SKY_PE(ParticleLoopMode, INFINITE)
                 SKY_PE(ParticleLoopMode, ONCE)
                 SKY_PE(ParticleLoopMode, COUNT)
                 .EnumRange(ParticleLoopMode::INFINITE, ParticleLoopMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleCompletionMode>("ParticleCompletionMode")
                 SKY_PE(ParticleCompletionMode, COMPLETE_WHEN_EMPTY)
                 SKY_PE(ParticleCompletionMode, KILL_IMMEDIATELY)
                 .EnumRange(ParticleCompletionMode::COMPLETE_WHEN_EMPTY, ParticleCompletionMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleSeedMode>("ParticleSeedMode")
                 SKY_PE(ParticleSeedMode, AUTO)
                 SKY_PE(ParticleSeedMode, FIXED)
                 .EnumRange(ParticleSeedMode::AUTO, ParticleSeedMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleParamMode>("ParticleParamMode")
                 SKY_PE(ParticleParamMode, CONSTANT)
                 SKY_PE(ParticleParamMode, RANGE)
                 SKY_PE(ParticleParamMode, CURVE)
                 SKY_PE(ParticleParamMode, USER_PARAM)
                 .EnumRange(ParticleParamMode::CONSTANT, ParticleParamMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleColorParamMode>("ParticleColorParamMode")
                 SKY_PE(ParticleColorParamMode, CONSTANT)
                 SKY_PE(ParticleColorParamMode, RANDOM_BETWEEN)
                 SKY_PE(ParticleColorParamMode, GRADIENT)
                 SKY_PE(ParticleColorParamMode, USER_PARAM)
                 .EnumRange(ParticleColorParamMode::CONSTANT, ParticleColorParamMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleUserParamType>("ParticleUserParamType")
                 SKY_PE(ParticleUserParamType, FLOAT)
                 SKY_PE(ParticleUserParamType, VEC3)
                 SKY_PE(ParticleUserParamType, COLOR)
                 SKY_PE(ParticleUserParamType, BOOL)
                 .EnumRange(ParticleUserParamType::FLOAT, ParticleUserParamType::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleModifierMode>("ParticleModifierMode")
                 SKY_PE(ParticleModifierMode, MULTIPLY_INITIAL)
                 SKY_PE(ParticleModifierMode, OVERRIDE)
                 SKY_PE(ParticleModifierMode, ADD)
                 SKY_PE(ParticleModifierMode, MULTIPLY_CURRENT)
                 .EnumRange(ParticleModifierMode::MULTIPLY_INITIAL, ParticleModifierMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleSubUvMode>("ParticleSubUvMode")
                 SKY_PE(ParticleSubUvMode, LINEAR_OVER_LIFE)
                 SKY_PE(ParticleSubUvMode, CURVE)
                 SKY_PE(ParticleSubUvMode, FPS_LOOP)
                 SKY_PE(ParticleSubUvMode, RANDOM_STATIC)
                 .EnumRange(ParticleSubUvMode::LINEAR_OVER_LIFE, ParticleSubUvMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleRendererType>("ParticleRendererType")
                 SKY_PE(ParticleRendererType, SPRITE)
                 SKY_PE(ParticleRendererType, RIBBON)
                 SKY_PE(ParticleRendererType, MESH)
                 .EnumRange(ParticleRendererType::SPRITE, ParticleRendererType::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleSpriteAlignment>("ParticleSpriteAlignment")
                 SKY_PE(ParticleSpriteAlignment, CAMERA_FACING)
                 SKY_PE(ParticleSpriteAlignment, VELOCITY_STRETCHED)
                 SKY_PE(ParticleSpriteAlignment, AXIS_LOCKED)
                 SKY_PE(ParticleSpriteAlignment, CUSTOM_AXIS)
                 .EnumRange(ParticleSpriteAlignment::CAMERA_FACING, ParticleSpriteAlignment::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleRingDistribution>("ParticleRingDistribution")
                 SKY_PE(ParticleRingDistribution, RANDOM)
                 SKY_PE(ParticleRingDistribution, UNIFORM)
                 SKY_PE(ParticleRingDistribution, SWEEP_OVER_LIFE)
                 .EnumRange(ParticleRingDistribution::RANDOM, ParticleRingDistribution::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleEventTrigger>("ParticleEventTrigger")
                 SKY_PE(ParticleEventTrigger, ON_BIRTH)
                 SKY_PE(ParticleEventTrigger, ON_DEATH)
                 SKY_PE(ParticleEventTrigger, ON_COLLIDE)
                 .EnumRange(ParticleEventTrigger::ON_BIRTH, ParticleEventTrigger::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleRibbonUvMode>("ParticleRibbonUvMode")
                 SKY_PE(ParticleRibbonUvMode, STRETCH)
                 SKY_PE(ParticleRibbonUvMode, TILE_WORLD)
                 SKY_PE(ParticleRibbonUvMode, TILE_SEGMENT)
                 .EnumRange(ParticleRibbonUvMode::STRETCH, ParticleRibbonUvMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleMeshPrimitive>("ParticleMeshPrimitive")
                 SKY_PE(ParticleMeshPrimitive, CUBE)
                 SKY_PE(ParticleMeshPrimitive, SPHERE)
                 SKY_PE(ParticleMeshPrimitive, PYRAMID)
                 SKY_PE(ParticleMeshPrimitive, RING_DISC)
                 SKY_PE(ParticleMeshPrimitive, ASSET)
                 .EnumRange(ParticleMeshPrimitive::CUBE, ParticleMeshPrimitive::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleBlendMode>("ParticleBlendMode")
                 SKY_PE(ParticleBlendMode, ALPHA)
                 SKY_PE(ParticleBlendMode, ADDITIVE)
                 SKY_PE(ParticleBlendMode, PREMULTIPLIED)
                 .EnumRange(ParticleBlendMode::ALPHA, ParticleBlendMode::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleEmitterLifecycleState>("ParticleEmitterLifecycleState")
                 SKY_PE(ParticleEmitterLifecycleState, DELAYED)
                 SKY_PE(ParticleEmitterLifecycleState, ACTIVE)
                 SKY_PE(ParticleEmitterLifecycleState, COMPLETING)
                 SKY_PE(ParticleEmitterLifecycleState, COMPLETE)
                 SKY_PE(ParticleEmitterLifecycleState, INACTIVE)
                 .EnumRange(ParticleEmitterLifecycleState::DELAYED, ParticleEmitterLifecycleState::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticlePresetKind>("ParticlePresetKind")
                 SKY_PE(ParticlePresetKind, SPARKS)
                 SKY_PE(ParticlePresetKind, CAMPFIRE_FLAME)
                 SKY_PE(ParticlePresetKind, SOFT_SMOKE)
                 SKY_PE(ParticlePresetKind, RADIAL_BURST)
                 SKY_PE(ParticlePresetKind, PRECIPITATION)
                 SKY_PE(ParticlePresetKind, VORTEX_SWIRL)
                 .EnumRange(ParticlePresetKind::SPARKS, ParticlePresetKind::END)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleOpCode>("ParticleOpCode")
                 SKY_PE(ParticleOpCode, EMITTER_LIFECYCLE)
                 SKY_PE(ParticleOpCode, EMITTER_WARMUP)
                 SKY_PE(ParticleOpCode, EMITTER_SEED)
                 SKY_PE(ParticleOpCode, EMITTER_BOUNDS)
                 SKY_PE(ParticleOpCode, SPAWN_RATE)
                 SKY_PE(ParticleOpCode, SPAWN_BURST)
                 SKY_PE(ParticleOpCode, SPAWN_PER_UNIT)
                 SKY_PE(ParticleOpCode, EMITTER_RATE_SCALE)
                 SKY_PE(ParticleOpCode, INIT_ATTRIBUTES)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_POINT)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_BOX)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_SPHERE)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_CONE)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_CYLINDER)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_RING)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_LINE)
                 SKY_PE(ParticleOpCode, SPAWN_SHAPE_TORUS)
                 SKY_PE(ParticleOpCode, INIT_VELOCITY_LINEAR)
                 SKY_PE(ParticleOpCode, INIT_VELOCITY_RADIAL)
                 SKY_PE(ParticleOpCode, INIT_VELOCITY_CONE)
                 SKY_PE(ParticleOpCode, INHERIT_EMITTER_VELOCITY)
                 SKY_PE(ParticleOpCode, INIT_VELOCITY_TANGENTIAL)
                 SKY_PE(ParticleOpCode, FORCE_GRAVITY)
                 SKY_PE(ParticleOpCode, FORCE_WIND)
                 SKY_PE(ParticleOpCode, FORCE_POINT_ATTRACTOR)
                 SKY_PE(ParticleOpCode, FORCE_VORTEX)
                 SKY_PE(ParticleOpCode, FORCE_CURL_NOISE)
                 SKY_PE(ParticleOpCode, FORCE_ACCELERATION)
                 SKY_PE(ParticleOpCode, FORCE_RADIAL_SPRING)
                 SKY_PE(ParticleOpCode, SOLVE_FORCES_AND_VELOCITY)
                 SKY_PE(ParticleOpCode, MOD_SIZE_OVER_LIFE)
                 SKY_PE(ParticleOpCode, MOD_COLOR_OVER_LIFE)
                 SKY_PE(ParticleOpCode, MOD_ROTATION_OVER_LIFE)
                 SKY_PE(ParticleOpCode, MOD_VELOCITY_SCALE_OVER_LIFE)
                 SKY_PE(ParticleOpCode, MOD_COLOR_BY_SPEED)
                 SKY_PE(ParticleOpCode, MOD_SUB_UV)
                 SKY_PE(ParticleOpCode, MOD_FLICKER)
                 SKY_PE(ParticleOpCode, CONSTRAINT_KILL_BOX)
                 SKY_PE(ParticleOpCode, CONSTRAINT_KILL_SPHERE)
                 SKY_PE(ParticleOpCode, CONSTRAINT_PLANAR_COLLISION)
                 SKY_PE(ParticleOpCode, CONSTRAINT_SPHERE_COLLISION)
                 .EnumRange(ParticleOpCode::EMITTER_LIFECYCLE, ParticleOpCode::END)
                 .GetStatus() && ok;

        // ---- Canonical Per-Particle Private Attributes (ParticleState, 96B GPU-aligned) ----
        ok = ctx->Register<ParticleState>("ParticleState")
                 SKY_PF(ParticleState, position)
                 SKY_PF(ParticleState, age)
                 SKY_PF(ParticleState, velocity)
                 SKY_PF(ParticleState, lifetime)
                 SKY_PF(ParticleState, color)
                 SKY_PF(ParticleState, size)
                 SKY_PF(ParticleState, rotation)
                 SKY_PF(ParticleState, angularVelocity)
                 SKY_PF(ParticleState, subUv)
                 SKY_PF(ParticleState, initialSize)
                 SKY_PF(ParticleState, invMass)
                 SKY_PF(ParticleState, custom0)
                 SKY_PF(ParticleState, seed)
                 SKY_PF(ParticleState, initialColorPacked)
                 SKY_PF(ParticleState, flags)
                 SKY_PF(ParticleState, custom1)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        // ---- Curves, Gradients, Distributions & System Types ----
        ok = ctx->Register<ParticleBounds>("ParticleBounds")
                 SKY_PF(ParticleBounds, min)
                 SKY_PF(ParticleBounds, max)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<FloatCurveKey>("FloatCurveKey")
                 SKY_PF(FloatCurveKey, time).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(FloatCurveKey, value)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        ok = ctx->Register<FloatCurve>("FloatCurve")
                 SKY_PF(FloatCurve, keys)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<Vec3CurveKey>("Vec3CurveKey")
                 SKY_PF(Vec3CurveKey, time).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(Vec3CurveKey, value)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        ok = ctx->Register<Vec3Curve>("Vec3Curve")
                 SKY_PF(Vec3Curve, keys)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ColorGradientKey>("ColorGradientKey")
                 SKY_PF(ColorGradientKey, time).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(ColorGradientKey, color)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        ok = ctx->Register<ColorGradient>("ColorGradient")
                 SKY_PF(ColorGradient, keys)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<FloatParam>("FloatParam")
                 SKY_PF(FloatParam, mode)
                 SKY_PF(FloatParam, constant)
                 SKY_PF(FloatParam, min)
                 SKY_PF(FloatParam, max)
                 SKY_PF(FloatParam, curve)
                 SKY_PF(FloatParam, userParam)
                 SKY_PF(FloatParam, scale)
                 SKY_PF(FloatParam, bias)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<Vec3Param>("Vec3Param")
                 SKY_PF(Vec3Param, mode)
                 SKY_PF(Vec3Param, constant)
                 SKY_PF(Vec3Param, min)
                 SKY_PF(Vec3Param, max)
                 SKY_PF(Vec3Param, curve)
                 SKY_PF(Vec3Param, userParam)
                 SKY_PF(Vec3Param, scale)
                 SKY_PF(Vec3Param, bias)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ColorParam>("ColorParam")
                 SKY_PF(ColorParam, mode)
                 SKY_PF(ColorParam, constant)
                 SKY_PF(ColorParam, min)
                 SKY_PF(ColorParam, max)
                 SKY_PF(ColorParam, gradient)
                 SKY_PF(ColorParam, userParam)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleUserParamDesc>("ParticleUserParamDesc")
                 SKY_PF(ParticleUserParamDesc, name)
                 SKY_PF(ParticleUserParamDesc, type)
                 SKY_PF(ParticleUserParamDesc, floatDefault)
                 SKY_PF(ParticleUserParamDesc, vec3Default)
                 SKY_PF(ParticleUserParamDesc, colorDefault)
                 SKY_PF(ParticleUserParamDesc, boolDefault)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleUserParamValue>("ParticleUserParamValue")
                 SKY_PF(ParticleUserParamValue, name)
                 SKY_PF(ParticleUserParamValue, type)
                 SKY_PF(ParticleUserParamValue, floatValue)
                 SKY_PF(ParticleUserParamValue, vec3Value)
                 SKY_PF(ParticleUserParamValue, colorValue)
                 SKY_PF(ParticleUserParamValue, boolValue)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleLodPolicy>("ParticleLodPolicy")
                 SKY_PF(ParticleLodPolicy, startDistance).Property(kMin, Any(0.f))
                 SKY_PF(ParticleLodPolicy, endDistance).Property(kMin, Any(0.f))
                 SKY_PF(ParticleLodPolicy, minRateScale).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(ParticleLodPolicy, cullDistance).Property(kMin, Any(0.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleSystemSettings>("ParticleSystemSettings")
                 SKY_PF(ParticleSystemSettings, fixedBounds)
                 SKY_PF(ParticleSystemSettings, lod)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        // ---- Stage 1: Emitter Init Ops ----
        ok = ctx->Register<EmitterLifecycleOp>("EmitterLifecycleOp")
                 SKY_PF(EmitterLifecycleOp, duration).Property(kMin, Any(0.001f))
                 SKY_PF(EmitterLifecycleOp, startDelay).Property(kMin, Any(0.f))
                 SKY_PF(EmitterLifecycleOp, loopMode)
                 SKY_PF(EmitterLifecycleOp, loopCount)
                 SKY_PF(EmitterLifecycleOp, completionMode)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<EmitterLifecycleOp>(ctx, ParticleOpCode::EMITTER_LIFECYCLE, ParticleStage::EMITTER_INIT, true);

        ok = ctx->Register<EmitterWarmupOp>("EmitterWarmupOp")
                 SKY_PF(EmitterWarmupOp, warmupSeconds).Property(kMin, Any(0.f)).Property(kMax, Any(MAX_PARTICLE_WARMUP_SECONDS))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<EmitterWarmupOp>(ctx, ParticleOpCode::EMITTER_WARMUP, ParticleStage::EMITTER_INIT, true);

        ok = ctx->Register<EmitterSeedOp>("EmitterSeedOp")
                 SKY_PF(EmitterSeedOp, seedMode)
                 SKY_PF(EmitterSeedOp, fixedSeed)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<EmitterSeedOp>(ctx, ParticleOpCode::EMITTER_SEED, ParticleStage::EMITTER_INIT, true);

        ok = ctx->Register<EmitterBoundsOp>("EmitterBoundsOp")
                 SKY_PF(EmitterBoundsOp, localBounds)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<EmitterBoundsOp>(ctx, ParticleOpCode::EMITTER_BOUNDS, ParticleStage::EMITTER_INIT, true);

        // ---- Stage 2: Emitter Update Ops ----
        ok = ctx->Register<SpawnRateOp>("SpawnRateOp")
                 SKY_PF(SpawnRateOp, rate)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnRateOp>(ctx, ParticleOpCode::SPAWN_RATE, ParticleStage::EMITTER_UPDATE, true);

        ok = ctx->Register<SpawnBurstOp>("SpawnBurstOp")
                 SKY_PF(SpawnBurstOp, time).Property(kMin, Any(0.f))
                 SKY_PF(SpawnBurstOp, countMin)
                 SKY_PF(SpawnBurstOp, countMax)
                 SKY_PF(SpawnBurstOp, cycles)
                 SKY_PF(SpawnBurstOp, interval).Property(kMin, Any(0.f))
                 SKY_PF(SpawnBurstOp, probability).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnBurstOp>(ctx, ParticleOpCode::SPAWN_BURST, ParticleStage::EMITTER_UPDATE, true);

        ok = ctx->Register<SpawnPerUnitOp>("SpawnPerUnitOp")
                 SKY_PF(SpawnPerUnitOp, ratePerMeter)
                 SKY_PF(SpawnPerUnitOp, minSpeed).Property(kMin, Any(0.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnPerUnitOp>(ctx, ParticleOpCode::SPAWN_PER_UNIT, ParticleStage::EMITTER_UPDATE, true);

        ok = ctx->Register<EmitterRateScaleOp>("EmitterRateScaleOp")
                 SKY_PF(EmitterRateScaleOp, rateScale)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<EmitterRateScaleOp>(ctx, ParticleOpCode::EMITTER_RATE_SCALE, ParticleStage::EMITTER_UPDATE, true);

        // ---- Stage 3: Particle Spawn Ops ----
        ok = ctx->Register<InitAttributesOp>("InitAttributesOp")
                 SKY_PF(InitAttributesOp, lifetime)
                 SKY_PF(InitAttributesOp, mass)
                 SKY_PF(InitAttributesOp, size)
                 SKY_PF(InitAttributesOp, sizeScale2D)
                 SKY_PF(InitAttributesOp, color)
                 SKY_PF(InitAttributesOp, rotation)
                 SKY_PF(InitAttributesOp, angularVelocity)
                 SKY_PF(InitAttributesOp, initialSubUv)
                 SKY_PF(InitAttributesOp, randomSubUvCell)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<InitAttributesOp>(ctx, ParticleOpCode::INIT_ATTRIBUTES, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapePointOp>("SpawnShapePointOp")
                 SKY_PF(SpawnShapePointOp, offset)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapePointOp>(ctx, ParticleOpCode::SPAWN_SHAPE_POINT, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeBoxOp>("SpawnShapeBoxOp")
                 SKY_PF(SpawnShapeBoxOp, offset)
                 SKY_PF(SpawnShapeBoxOp, rotationEuler)
                 SKY_PF(SpawnShapeBoxOp, halfExtent)
                 SKY_PF(SpawnShapeBoxOp, surfaceOnly)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeBoxOp>(ctx, ParticleOpCode::SPAWN_SHAPE_BOX, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeSphereOp>("SpawnShapeSphereOp")
                 SKY_PF(SpawnShapeSphereOp, offset)
                 SKY_PF(SpawnShapeSphereOp, radius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeSphereOp, shellThickness).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(SpawnShapeSphereOp, surfaceOnly)
                 SKY_PF(SpawnShapeSphereOp, hemisphere)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeSphereOp>(ctx, ParticleOpCode::SPAWN_SHAPE_SPHERE, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeConeOp>("SpawnShapeConeOp")
                 SKY_PF(SpawnShapeConeOp, offset)
                 SKY_PF(SpawnShapeConeOp, rotationEuler)
                 SKY_PF(SpawnShapeConeOp, radius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeConeOp, coneAngleDeg).Property(kMin, Any(0.f)).Property(kMax, Any(90.f))
                 SKY_PF(SpawnShapeConeOp, height).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeConeOp, surfaceOnly)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeConeOp>(ctx, ParticleOpCode::SPAWN_SHAPE_CONE, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeCylinderOp>("SpawnShapeCylinderOp")
                 SKY_PF(SpawnShapeCylinderOp, offset)
                 SKY_PF(SpawnShapeCylinderOp, rotationEuler)
                 SKY_PF(SpawnShapeCylinderOp, radius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeCylinderOp, height).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeCylinderOp, surfaceOnly)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeCylinderOp>(ctx, ParticleOpCode::SPAWN_SHAPE_CYLINDER, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeRingOp>("SpawnShapeRingOp")
                 SKY_PF(SpawnShapeRingOp, offset)
                 SKY_PF(SpawnShapeRingOp, rotationEuler)
                 SKY_PF(SpawnShapeRingOp, innerRadius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeRingOp, outerRadius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeRingOp, startAngleDeg)
                 SKY_PF(SpawnShapeRingOp, arcAngleDeg).Property(kMin, Any(0.f)).Property(kMax, Any(360.f))
                 SKY_PF(SpawnShapeRingOp, distribution)
                 SKY_PF(SpawnShapeRingOp, radiusScale)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeRingOp>(ctx, ParticleOpCode::SPAWN_SHAPE_RING, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeLineOp>("SpawnShapeLineOp")
                 SKY_PF(SpawnShapeLineOp, start)
                 SKY_PF(SpawnShapeLineOp, end)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeLineOp>(ctx, ParticleOpCode::SPAWN_SHAPE_LINE, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<SpawnShapeTorusOp>("SpawnShapeTorusOp")
                 SKY_PF(SpawnShapeTorusOp, offset)
                 SKY_PF(SpawnShapeTorusOp, rotationEuler)
                 SKY_PF(SpawnShapeTorusOp, majorRadius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeTorusOp, minorRadius).Property(kMin, Any(0.f))
                 SKY_PF(SpawnShapeTorusOp, arcAngleDeg).Property(kMin, Any(0.f)).Property(kMax, Any(360.f))
                 SKY_PF(SpawnShapeTorusOp, surfaceOnly)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SpawnShapeTorusOp>(ctx, ParticleOpCode::SPAWN_SHAPE_TORUS, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<InitVelocityLinearOp>("InitVelocityLinearOp")
                 SKY_PF(InitVelocityLinearOp, velocity)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<InitVelocityLinearOp>(ctx, ParticleOpCode::INIT_VELOCITY_LINEAR, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<InitVelocityRadialOp>("InitVelocityRadialOp")
                 SKY_PF(InitVelocityRadialOp, speed)
                 SKY_PF(InitVelocityRadialOp, originOffset)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<InitVelocityRadialOp>(ctx, ParticleOpCode::INIT_VELOCITY_RADIAL, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<InitVelocityConeOp>("InitVelocityConeOp")
                 SKY_PF(InitVelocityConeOp, speed)
                 SKY_PF(InitVelocityConeOp, coneAngleDeg).Property(kMin, Any(0.f)).Property(kMax, Any(180.f))
                 SKY_PF(InitVelocityConeOp, axis)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<InitVelocityConeOp>(ctx, ParticleOpCode::INIT_VELOCITY_CONE, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<InheritEmitterVelocityOp>("InheritEmitterVelocityOp")
                 SKY_PF(InheritEmitterVelocityOp, ratio).Property(kMin, Any(0.f)).Property(kMax, Any(10.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<InheritEmitterVelocityOp>(ctx, ParticleOpCode::INHERIT_EMITTER_VELOCITY, ParticleStage::PARTICLE_SPAWN, true);

        ok = ctx->Register<InitVelocityTangentialOp>("InitVelocityTangentialOp")
                 SKY_PF(InitVelocityTangentialOp, origin)
                 SKY_PF(InitVelocityTangentialOp, axis)
                 SKY_PF(InitVelocityTangentialOp, tangentialSpeed)
                 SKY_PF(InitVelocityTangentialOp, radialSpeed)
                 SKY_PF(InitVelocityTangentialOp, axialSpeed)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<InitVelocityTangentialOp>(ctx, ParticleOpCode::INIT_VELOCITY_TANGENTIAL, ParticleStage::PARTICLE_SPAWN, true);

        // ---- Stage 4: Solver Update Ops ----
        ok = ctx->Register<GravityForceOp>("GravityForceOp")
                 SKY_PF(GravityForceOp, acceleration)
                 SKY_PF(GravityForceOp, strength)
                 SKY_PF(GravityForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<GravityForceOp>(ctx, ParticleOpCode::FORCE_GRAVITY, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<WindForceOp>("WindForceOp")
                 SKY_PF(WindForceOp, velocity)
                 SKY_PF(WindForceOp, strength)
                 SKY_PF(WindForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<WindForceOp>(ctx, ParticleOpCode::FORCE_WIND, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<PointAttractorForceOp>("PointAttractorForceOp")
                 SKY_PF(PointAttractorForceOp, center)
                 SKY_PF(PointAttractorForceOp, radius).Property(kMin, Any(0.001f))
                 SKY_PF(PointAttractorForceOp, falloff).Property(kMin, Any(0.f))
                 SKY_PF(PointAttractorForceOp, killRadius).Property(kMin, Any(0.f))
                 SKY_PF(PointAttractorForceOp, strength)
                 SKY_PF(PointAttractorForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<PointAttractorForceOp>(ctx, ParticleOpCode::FORCE_POINT_ATTRACTOR, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<VortexForceOp>("VortexForceOp")
                 SKY_PF(VortexForceOp, origin)
                 SKY_PF(VortexForceOp, axis)
                 SKY_PF(VortexForceOp, radius).Property(kMin, Any(0.001f))
                 SKY_PF(VortexForceOp, tangentialStrength)
                 SKY_PF(VortexForceOp, radialPull)
                 SKY_PF(VortexForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<VortexForceOp>(ctx, ParticleOpCode::FORCE_VORTEX, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<CurlNoiseForceOp>("CurlNoiseForceOp")
                 SKY_PF(CurlNoiseForceOp, frequency).Property(kMin, Any(0.001f))
                 SKY_PF(CurlNoiseForceOp, amplitude)
                 SKY_PF(CurlNoiseForceOp, scrollSpeed)
                 SKY_PF(CurlNoiseForceOp, octaves).Property(kMin, Any(1u)).Property(kMax, Any(3u))
                 SKY_PF(CurlNoiseForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<CurlNoiseForceOp>(ctx, ParticleOpCode::FORCE_CURL_NOISE, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<AccelerationForceOp>("AccelerationForceOp")
                 SKY_PF(AccelerationForceOp, acceleration)
                 SKY_PF(AccelerationForceOp, strength)
                 SKY_PF(AccelerationForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<AccelerationForceOp>(ctx, ParticleOpCode::FORCE_ACCELERATION, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<RadialSpringForceOp>("RadialSpringForceOp")
                 SKY_PF(RadialSpringForceOp, origin)
                 SKY_PF(RadialSpringForceOp, axis)
                 SKY_PF(RadialSpringForceOp, targetRadius)
                 SKY_PF(RadialSpringForceOp, stiffness)
                 SKY_PF(RadialSpringForceOp, damping).Property(kMin, Any(0.f))
                 SKY_PF(RadialSpringForceOp, axialStiffness).Property(kMin, Any(0.f))
                 SKY_PF(RadialSpringForceOp, cylindrical)
                 SKY_PF(RadialSpringForceOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<RadialSpringForceOp>(ctx, ParticleOpCode::FORCE_RADIAL_SPRING, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<SolveForcesOp>("SolveForcesOp")
                 SKY_PF(SolveForcesOp, linearDrag)
                 SKY_PF(SolveForcesOp, quadraticDrag).Property(kMin, Any(0.f))
                 SKY_PF(SolveForcesOp, angularDrag).Property(kMin, Any(0.f))
                 SKY_PF(SolveForcesOp, maxSpeed).Property(kMin, Any(0.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SolveForcesOp>(ctx, ParticleOpCode::SOLVE_FORCES_AND_VELOCITY, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<SizeOverLifeOp>("SizeOverLifeOp")
                 SKY_PF(SizeOverLifeOp, mode)
                 SKY_PF(SizeOverLifeOp, curve)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SizeOverLifeOp>(ctx, ParticleOpCode::MOD_SIZE_OVER_LIFE, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<ColorOverLifeOp>("ColorOverLifeOp")
                 SKY_PF(ColorOverLifeOp, mode)
                 SKY_PF(ColorOverLifeOp, gradient)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<ColorOverLifeOp>(ctx, ParticleOpCode::MOD_COLOR_OVER_LIFE, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<RotationOverLifeOp>("RotationOverLifeOp")
                 SKY_PF(RotationOverLifeOp, mode)
                 SKY_PF(RotationOverLifeOp, curve)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<RotationOverLifeOp>(ctx, ParticleOpCode::MOD_ROTATION_OVER_LIFE, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<VelocityScaleOverLifeOp>("VelocityScaleOverLifeOp")
                 SKY_PF(VelocityScaleOverLifeOp, curve)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<VelocityScaleOverLifeOp>(ctx, ParticleOpCode::MOD_VELOCITY_SCALE_OVER_LIFE, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<ColorBySpeedOp>("ColorBySpeedOp")
                 SKY_PF(ColorBySpeedOp, mode)
                 SKY_PF(ColorBySpeedOp, minSpeed).Property(kMin, Any(0.f))
                 SKY_PF(ColorBySpeedOp, maxSpeed).Property(kMin, Any(0.001f))
                 SKY_PF(ColorBySpeedOp, gradient)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<ColorBySpeedOp>(ctx, ParticleOpCode::MOD_COLOR_BY_SPEED, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<SubUvAnimationOp>("SubUvAnimationOp")
                 SKY_PF(SubUvAnimationOp, mode)
                 SKY_PF(SubUvAnimationOp, columns).Property(kMin, Any(1u)).Property(kMax, Any(MAX_PARTICLE_SUB_UV_DIMENSION))
                 SKY_PF(SubUvAnimationOp, rows).Property(kMin, Any(1u)).Property(kMax, Any(MAX_PARTICLE_SUB_UV_DIMENSION))
                 SKY_PF(SubUvAnimationOp, fps).Property(kMin, Any(0.f))
                 SKY_PF(SubUvAnimationOp, frameCurve)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SubUvAnimationOp>(ctx, ParticleOpCode::MOD_SUB_UV, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<FlickerOverLifeOp>("FlickerOverLifeOp")
                 SKY_PF(FlickerOverLifeOp, frequency).Property(kMin, Any(0.f))
                 SKY_PF(FlickerOverLifeOp, amplitude).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(FlickerOverLifeOp, phaseJitter).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(FlickerOverLifeOp, affectAlpha)
                 SKY_PF(FlickerOverLifeOp, affectSize)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<FlickerOverLifeOp>(ctx, ParticleOpCode::MOD_FLICKER, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<KillBoxConstraintOp>("KillBoxConstraintOp")
                 SKY_PF(KillBoxConstraintOp, min)
                 SKY_PF(KillBoxConstraintOp, max)
                 SKY_PF(KillBoxConstraintOp, invert)
                 SKY_PF(KillBoxConstraintOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<KillBoxConstraintOp>(ctx, ParticleOpCode::CONSTRAINT_KILL_BOX, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<KillSphereConstraintOp>("KillSphereConstraintOp")
                 SKY_PF(KillSphereConstraintOp, center)
                 SKY_PF(KillSphereConstraintOp, radius).Property(kMin, Any(0.f))
                 SKY_PF(KillSphereConstraintOp, invert)
                 SKY_PF(KillSphereConstraintOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<KillSphereConstraintOp>(ctx, ParticleOpCode::CONSTRAINT_KILL_SPHERE, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<PlanarCollisionConstraintOp>("PlanarCollisionConstraintOp")
                 SKY_PF(PlanarCollisionConstraintOp, planeNormal)
                 SKY_PF(PlanarCollisionConstraintOp, planeDistance)
                 SKY_PF(PlanarCollisionConstraintOp, bounce).Property(kMin, Any(0.f)).Property(kMax, Any(2.f))
                 SKY_PF(PlanarCollisionConstraintOp, friction).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(PlanarCollisionConstraintOp, particleRadius).Property(kMin, Any(0.f))
                 SKY_PF(PlanarCollisionConstraintOp, killOnCollide)
                 SKY_PF(PlanarCollisionConstraintOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<PlanarCollisionConstraintOp>(ctx, ParticleOpCode::CONSTRAINT_PLANAR_COLLISION, ParticleStage::SOLVER_UPDATE, true);

        ok = ctx->Register<SphereCollisionConstraintOp>("SphereCollisionConstraintOp")
                 SKY_PF(SphereCollisionConstraintOp, center)
                 SKY_PF(SphereCollisionConstraintOp, radius).Property(kMin, Any(0.001f))
                 SKY_PF(SphereCollisionConstraintOp, bounce).Property(kMin, Any(0.f)).Property(kMax, Any(2.f))
                 SKY_PF(SphereCollisionConstraintOp, friction).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(SphereCollisionConstraintOp, particleRadius).Property(kMin, Any(0.f))
                 SKY_PF(SphereCollisionConstraintOp, inside)
                 SKY_PF(SphereCollisionConstraintOp, killOnCollide)
                 SKY_PF(SphereCollisionConstraintOp, space)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindOp<SphereCollisionConstraintOp>(ctx, ParticleOpCode::CONSTRAINT_SPHERE_COLLISION, ParticleStage::SOLVER_UPDATE, true);

        // ---- Stage 5: Pluggable Renderer Configs ----
        ok = ctx->Register<SpriteRendererConfig>("SpriteRendererConfig")
                 SKY_PF(SpriteRendererConfig, alignment)
                 SKY_PF(SpriteRendererConfig, blend)
                 SKY_PF(SpriteRendererConfig, texture).Property(kAsset, Any(std::string("AuroraTexture")))
                 SKY_PF(SpriteRendererConfig, pivotOffset)
                 SKY_PF(SpriteRendererConfig, facingAxis)
                 SKY_PF(SpriteRendererConfig, velocityStretch).Property(kMin, Any(0.f)).Property(kMax, Any(10.f))
                 SKY_PF(SpriteRendererConfig, stretchMinLength).Property(kMin, Any(0.f))
                 SKY_PF(SpriteRendererConfig, stretchMaxLength).Property(kMin, Any(0.f))
                 SKY_PF(SpriteRendererConfig, emissiveScale).Property(kMin, Any(0.f))
                 SKY_PF(SpriteRendererConfig, softParticles)
                 SKY_PF(SpriteRendererConfig, softFadeDistance).Property(kMin, Any(0.001f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindRenderer<SpriteRendererConfig>(ctx, ParticleRendererType::SPRITE);

        ok = ctx->Register<RibbonRendererConfig>("RibbonRendererConfig")
                 SKY_PF(RibbonRendererConfig, blend)
                 SKY_PF(RibbonRendererConfig, texture).Property(kAsset, Any(std::string("AuroraTexture")))
                 SKY_PF(RibbonRendererConfig, width).Property(kMin, Any(0.001f))
                 SKY_PF(RibbonRendererConfig, tessellation).Property(kMin, Any(1u)).Property(kMax, Any(32u))
                 SKY_PF(RibbonRendererConfig, faceCamera)
                 SKY_PF(RibbonRendererConfig, uvMode)
                 SKY_PF(RibbonRendererConfig, uvTileLength).Property(kMin, Any(0.01f))
                 SKY_PF(RibbonRendererConfig, uvScrollSpeed)
                 SKY_PF(RibbonRendererConfig, widthTaper).Property(kMin, Any(0.f))
                 SKY_PF(RibbonRendererConfig, alphaTaper).Property(kMin, Any(0.f))
                 SKY_PF(RibbonRendererConfig, minSegmentDistance).Property(kMin, Any(0.0001f))
                 SKY_PF(RibbonRendererConfig, emissiveScale).Property(kMin, Any(0.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindRenderer<RibbonRendererConfig>(ctx, ParticleRendererType::RIBBON);

        ok = ctx->Register<MeshRendererConfig>("MeshRendererConfig")
                 SKY_PF(MeshRendererConfig, primitive)
                 SKY_PF(MeshRendererConfig, mesh).Property(kAsset, Any(std::string("AuroraMesh")))
                 SKY_PF(MeshRendererConfig, texture).Property(kAsset, Any(std::string("AuroraTexture")))
                 SKY_PF(MeshRendererConfig, blend)
                 SKY_PF(MeshRendererConfig, meshScale)
                 SKY_PF(MeshRendererConfig, emissiveScale).Property(kMin, Any(0.f))
                 SKY_PF(MeshRendererConfig, velocityAlign)
                 SKY_PF(MeshRendererConfig, doubleSided)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;
        cat.BindRenderer<MeshRendererConfig>(ctx, ParticleRendererType::MESH);

        ok = ctx->Register<ParticleSubEmitterRule>("ParticleSubEmitterRule")
                 SKY_PF(ParticleSubEmitterRule, targetEmitter)
                 SKY_PF(ParticleSubEmitterRule, trigger)
                 SKY_PF(ParticleSubEmitterRule, spawnCount).Property(kMin, Any(1u)).Property(kMax, Any(64u))
                 SKY_PF(ParticleSubEmitterRule, probability).Property(kMin, Any(0.f)).Property(kMax, Any(1.f))
                 SKY_PF(ParticleSubEmitterRule, inheritVelocity).Property(kMin, Any(0.f)).Property(kMax, Any(4.f))
                 SKY_PF(ParticleSubEmitterRule, inheritColor)
                 SKY_PF(ParticleSubEmitterRule, inheritSizeScale).Property(kMin, Any(0.f))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        // ---- System / Emitter / Stage Nodes ----
        ok = ctx->Register<ParticleStageOpNode>("ParticleStageOpNode")
                 SKY_PF(ParticleStageOpNode, name)
                 SKY_PF(ParticleStageOpNode, enabled)
                 .ExpectMemberCount(2u)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleRendererNode>("ParticleRendererNode")
                 SKY_PF(ParticleRendererNode, name)
                 SKY_PF(ParticleRendererNode, enabled)
                 .ExpectMemberCount(2u)
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleEmitterDesc>("ParticleEmitterDesc")
                 SKY_PF(ParticleEmitterDesc, name)
                 SKY_PF(ParticleEmitterDesc, enabled)
                 SKY_PF(ParticleEmitterDesc, simTarget)
                 SKY_PF(ParticleEmitterDesc, simSpace)
                 SKY_PF(ParticleEmitterDesc, capacity).Property(kMin, Any(1u)).Property(kMax, Any(MAX_PARTICLE_CAPACITY))
                 SKY_PF(ParticleEmitterDesc, emitterInit)
                 SKY_PF(ParticleEmitterDesc, emitterUpdate)
                 SKY_PF(ParticleEmitterDesc, particleSpawn)
                 SKY_PF(ParticleEmitterDesc, solverUpdate)
                 SKY_PF(ParticleEmitterDesc, renderers)
                 SKY_PF(ParticleEmitterDesc, subEmitters)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleSystemDesc>("ParticleSystemDesc")
                 SKY_PF(ParticleSystemDesc, schemaVersion).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleSystemDesc, settings)
                 SKY_PF(ParticleSystemDesc, userParameters)
                 SKY_PF(ParticleSystemDesc, emitters)
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        // ---- Runtime Telemetry Types ----
        ok = ctx->Register<ParticleRuntimeEmitterTelemetry>("ParticleRuntimeEmitterTelemetry")
                 SKY_PF(ParticleRuntimeEmitterTelemetry, name).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, lifecycleState).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, requestedSimTarget).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, actualSimTarget).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, aliveCount).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, capacity).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, emitterAge).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, loopIndex).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, enabled).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, culled).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, lodRateScale).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, cpuSimMs).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, effectiveSpawnBudget).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, budgetStarved).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeEmitterTelemetry, fallbackReason).Property(kReadOnly, Any(true))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        ok = ctx->Register<ParticleRuntimeInstanceTelemetry>("ParticleRuntimeInstanceTelemetry")
                 SKY_PF(ParticleRuntimeInstanceTelemetry, actorUuid).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeInstanceTelemetry, actorName).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeInstanceTelemetry, effectUuid).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeInstanceTelemetry, viewUuid).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeInstanceTelemetry, visible).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeInstanceTelemetry, culled).Property(kReadOnly, Any(true))
                 SKY_PF(ParticleRuntimeInstanceTelemetry, emitters).Property(kReadOnly, Any(true))
                 .VerifyAllMembersRegistered()
                 .GetStatus() && ok;

        return ok;
    }

#undef SKY_PF
#undef SKY_PE

} // namespace sky::particle
