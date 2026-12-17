#include <particle/ParticleTypes.h>
#include <particle/ParticleSystemDesc.h>

#include <algorithm>
#include <cmath>

namespace sky::particle {
    namespace {
        bool Finite(float v) noexcept
        {
            return std::isfinite(v);
        }

        bool Finite(const Vector3 &v) noexcept
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool Finite(const Color &c) noexcept
        {
            return std::isfinite(c.r) && std::isfinite(c.g) && std::isfinite(c.b) && std::isfinite(c.a);
        }

        bool Fail(std::string &error, const char *message)
        {
            error = message;
            return false;
        }
    } // namespace

    bool ParticleBounds::Valid() const noexcept
    {
        return Finite(min) && Finite(max) && min.x <= max.x && min.y <= max.y && min.z <= max.z;
    }

    bool ParticleBounds::NonEmpty() const noexcept
    {
        return Valid() && (min.x < max.x || min.y < max.y || min.z < max.z);
    }

    float FloatCurve::Evaluate(float time) const noexcept
    {
        if (keys.empty())
            return 1.f;
        if (keys.size() == 1 || time <= keys.front().time)
            return keys.front().value;
        if (time >= keys.back().time)
            return keys.back().value;
        const auto upper = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const FloatCurveKey &k) { return t < k.time; });
        const auto &b    = *upper;
        const auto &a    = *(upper - 1);
        const float span = b.time - a.time;
        const float u    = span > 0.f ? (time - a.time) / span : 0.f;
        return a.value + (b.value - a.value) * u;
    }

    Vector3 Vec3Curve::Evaluate(float time) const noexcept
    {
        if (keys.empty())
            return {0.f, 0.f, 0.f};
        if (keys.size() == 1 || time <= keys.front().time)
            return keys.front().value;
        if (time >= keys.back().time)
            return keys.back().value;
        const auto upper = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const Vec3CurveKey &k) { return t < k.time; });
        const auto &b    = *upper;
        const auto &a    = *(upper - 1);
        const float span = b.time - a.time;
        const float u    = span > 0.f ? (time - a.time) / span : 0.f;
        return a.value + (b.value - a.value) * u;
    }

    Color ColorGradient::Evaluate(float time) const noexcept
    {
        if (keys.empty())
            return {1.f, 1.f, 1.f, 1.f};
        if (keys.size() == 1 || time <= keys.front().time)
            return keys.front().color;
        if (time >= keys.back().time)
            return keys.back().color;
        const auto upper = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const ColorGradientKey &k) { return t < k.time; });
        const auto &b    = *upper;
        const auto &a    = *(upper - 1);
        const float span = b.time - a.time;
        const float u    = span > 0.f ? (time - a.time) / span : 0.f;
        return Color{
            a.color.r + (b.color.r - a.color.r) * u,
            a.color.g + (b.color.g - a.color.g) * u,
            a.color.b + (b.color.b - a.color.b) * u,
            a.color.a + (b.color.a - a.color.a) * u,
        };
    }

    bool ParticleUserParamValue::operator==(const ParticleUserParamValue &rhs) const noexcept
    {
        return name == rhs.name && type == rhs.type && floatValue == rhs.floatValue && vec3Value == rhs.vec3Value &&
               colorValue.r == rhs.colorValue.r && colorValue.g == rhs.colorValue.g && colorValue.b == rhs.colorValue.b &&
               colorValue.a == rhs.colorValue.a && boolValue == rhs.boolValue;
    }

    bool ValidateFloatCurve(const FloatCurve &curve, std::string &error)
    {
        if (curve.keys.size() > MAX_PARTICLE_KEYS)
            return Fail(error, "FloatCurve exceeds maximum key count");
        float prev = -1.f;
        for (const auto &key : curve.keys) {
            if (!Finite(key.time) || key.time < 0.f || key.time > 1.f || key.time <= prev || !Finite(key.value))
                return Fail(error, "FloatCurve keys must be finite and strictly ordered in [0, 1]");
            prev = key.time;
        }
        return true;
    }

    bool ValidateVec3Curve(const Vec3Curve &curve, std::string &error)
    {
        if (curve.keys.size() > MAX_PARTICLE_KEYS)
            return Fail(error, "Vec3Curve exceeds maximum key count");
        float prev = -1.f;
        for (const auto &key : curve.keys) {
            if (!Finite(key.time) || key.time < 0.f || key.time > 1.f || key.time <= prev || !Finite(key.value))
                return Fail(error, "Vec3Curve keys must be finite and strictly ordered in [0, 1]");
            prev = key.time;
        }
        return true;
    }

    bool ValidateColorGradient(const ColorGradient &gradient, std::string &error)
    {
        if (gradient.keys.size() > MAX_PARTICLE_KEYS)
            return Fail(error, "ColorGradient exceeds maximum key count");
        float prev = -1.f;
        for (const auto &key : gradient.keys) {
            if (!Finite(key.time) || key.time < 0.f || key.time > 1.f || key.time <= prev || !Finite(key.color))
                return Fail(error, "ColorGradient keys must be finite and strictly ordered in [0, 1]");
            prev = key.time;
        }
        return true;
    }

    bool ValidateFloatParam(const FloatParam &param, std::string &error)
    {
        if (!IsValidParticleEnum(param.mode) || !Finite(param.constant) || !Finite(param.min) || !Finite(param.max) ||
            !Finite(param.scale) || !Finite(param.bias))
            return Fail(error, "FloatParam contains invalid mode or non-finite values");
        if (param.mode == ParticleParamMode::RANGE && param.min > param.max)
            return Fail(error, "FloatParam range min exceeds max");
        if (!ValidateFloatCurve(param.curve, error))
            return false;
        if (param.mode == ParticleParamMode::CURVE && param.curve.keys.empty())
            return Fail(error, "FloatParam CURVE mode requires at least one key");
        if (param.mode == ParticleParamMode::USER_PARAM && param.userParam.GetStr().empty())
            return Fail(error, "FloatParam USER_PARAM mode requires a user parameter name");
        return true;
    }

    bool ValidateVec3Param(const Vec3Param &param, std::string &error)
    {
        if (!IsValidParticleEnum(param.mode) || !Finite(param.constant) || !Finite(param.min) || !Finite(param.max) ||
            !Finite(param.scale) || !Finite(param.bias))
            return Fail(error, "Vec3Param contains invalid mode or non-finite values");
        if (param.mode == ParticleParamMode::RANGE &&
            (param.min.x > param.max.x || param.min.y > param.max.y || param.min.z > param.max.z))
            return Fail(error, "Vec3Param range min exceeds max");
        if (!ValidateVec3Curve(param.curve, error))
            return false;
        if (param.mode == ParticleParamMode::CURVE && param.curve.keys.empty())
            return Fail(error, "Vec3Param CURVE mode requires at least one key");
        if (param.mode == ParticleParamMode::USER_PARAM && param.userParam.GetStr().empty())
            return Fail(error, "Vec3Param USER_PARAM mode requires a user parameter name");
        return true;
    }

    bool ValidateColorParam(const ColorParam &param, std::string &error)
    {
        if (!IsValidParticleEnum(param.mode) || !Finite(param.constant) || !Finite(param.min) || !Finite(param.max))
            return Fail(error, "ColorParam contains invalid mode or non-finite values");
        if (!ValidateColorGradient(param.gradient, error))
            return false;
        if (param.mode == ParticleColorParamMode::GRADIENT && param.gradient.keys.empty())
            return Fail(error, "ColorParam GRADIENT mode requires at least one key");
        if (param.mode == ParticleColorParamMode::USER_PARAM && param.userParam.GetStr().empty())
            return Fail(error, "ColorParam USER_PARAM mode requires a user parameter name");
        return true;
    }

    bool ValidateLodPolicy(const ParticleLodPolicy &lod, std::string &error)
    {
        if (!Finite(lod.startDistance) || !Finite(lod.endDistance) || !Finite(lod.minRateScale) || !Finite(lod.cullDistance) ||
            lod.startDistance < 0.f || lod.endDistance < lod.startDistance || lod.cullDistance < lod.endDistance ||
            lod.minRateScale < 0.f || lod.minRateScale > 1.f)
            return Fail(error, "ParticleLodPolicy distances or rate scale are invalid");
        return true;
    }

    ParticleEmitterDesc MakeParticleEmitterPreset(ParticlePresetKind preset, Name emitterName)
    {
        ParticleEmitterDesc e;
        e.enabled   = true;
        e.simTarget = ParticleSimTarget::CPU;
        e.simSpace  = ParticleSimSpace::WORLD;
        e.capacity  = 512u;

        const auto pushOp = [](std::vector<ParticleStageOpNode> &stage, const char *name, ParticleOpPayload payload) {
            stage.push_back(ParticleStageOpNode{Name(name), true, std::move(payload)});
        };

        switch (preset) {
        case ParticlePresetKind::CAMPFIRE_FLAME: {
            e.name     = emitterName.GetStr().empty() ? Name("campfire_flame") : emitterName;
            e.simSpace = ParticleSimSpace::LOCAL;
            e.capacity = 256u;
            pushOp(e.emitterInit, "lifecycle", EmitterLifecycleOp{2.f, 0.f, ParticleLoopMode::INFINITE, 1u});
            pushOp(e.emitterInit, "warmup", EmitterWarmupOp{0.5f});
            pushOp(e.emitterUpdate, "spawn_rate", SpawnRateOp{MakeFloatConst(45.f)});
            InitAttributesOp init;
            init.lifetime        = MakeFloatRange(0.45f, 0.85f);
            init.size            = MakeFloatRange(0.35f, 0.65f);
            init.rotation        = MakeFloatRange(-3.14159f, 3.14159f);
            init.angularVelocity = MakeFloatRange(-1.5f, 1.5f);
            pushOp(e.particleSpawn, "init_attributes", init);
            pushOp(e.particleSpawn, "cone_shape", SpawnShapeConeOp{{0, 0, 0}, {0, 0, 0}, 0.25f, 18.f, 0.f, false});
            pushOp(e.particleSpawn, "rise_vel", InitVelocityLinearOp{MakeVec3Range({-0.25f, 1.4f, -0.25f}, {0.25f, 2.2f, 0.25f})});
            pushOp(e.solverUpdate, "buoyancy", GravityForceOp{MakeVec3Const({0.f, 1.2f, 0.f}), MakeFloatConst(1.f), ParticleSimSpace::LOCAL});
            pushOp(e.solverUpdate, "turbulence", CurlNoiseForceOp{1.8f, MakeFloatConst(0.5f), {0.f, 0.8f, 0.f}, 1u, ParticleSimSpace::LOCAL});
            pushOp(e.solverUpdate, "solve_motion", SolveForcesOp{MakeFloatConst(0.4f), 0.1f, 6.f, true});
            pushOp(e.solverUpdate, "size_life",
                   SizeOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, 0.6f}, {0.3f, 1.15f}, {1.f, 0.15f}}}});
            pushOp(e.solverUpdate, "color_life",
                   ColorOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL,
                                   {{{0.f, {1.f, 0.95f, 0.75f, 0.f}},
                                     {0.15f, {1.f, 0.65f, 0.2f, 0.95f}},
                                     {0.7f, {0.9f, 0.22f, 0.04f, 0.6f}},
                                     {1.f, {0.3f, 0.05f, 0.01f, 0.f}}}}});
            SpriteRendererConfig r;
            r.blend = ParticleBlendMode::ADDITIVE;
            e.renderers.push_back(ParticleRendererNode{Name("sprite"), true, r});
            break;
        }
        case ParticlePresetKind::SOFT_SMOKE: {
            e.name     = emitterName.GetStr().empty() ? Name("soft_smoke") : emitterName;
            e.capacity = 256u;
            pushOp(e.emitterInit, "lifecycle", EmitterLifecycleOp{4.f, 0.f, ParticleLoopMode::INFINITE, 1u});
            pushOp(e.emitterUpdate, "spawn_rate", SpawnRateOp{MakeFloatConst(16.f)});
            InitAttributesOp init;
            init.lifetime        = MakeFloatRange(2.2f, 3.8f);
            init.size            = MakeFloatRange(0.4f, 0.75f);
            init.rotation        = MakeFloatRange(-3.14159f, 3.14159f);
            init.angularVelocity = MakeFloatRange(-0.5f, 0.5f);
            pushOp(e.particleSpawn, "init_attributes", init);
            pushOp(e.particleSpawn, "sphere_shape", SpawnShapeSphereOp{{0.f, 0.4f, 0.f}, 0.3f, 1.f, false, false});
            pushOp(e.particleSpawn, "rise_vel", InitVelocityLinearOp{MakeVec3Range({-0.2f, 0.7f, -0.2f}, {0.2f, 1.3f, 0.2f})});
            pushOp(e.solverUpdate, "buoyancy", GravityForceOp{MakeVec3Const({0.f, 0.25f, 0.f}), MakeFloatConst(1.f), ParticleSimSpace::WORLD});
            pushOp(e.solverUpdate, "curl", CurlNoiseForceOp{0.9f, MakeFloatConst(0.45f), {0.f, 0.35f, 0.f}, 1u, ParticleSimSpace::WORLD});
            pushOp(e.solverUpdate, "solve_motion", SolveForcesOp{MakeFloatConst(0.6f), 0.2f, 4.f, true});
            pushOp(e.solverUpdate, "size_life",
                   SizeOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, 0.6f}, {0.5f, 1.6f}, {1.f, 2.5f}}}});
            pushOp(e.solverUpdate, "color_life",
                   ColorOverLifeOp{ParticleModifierMode::OVERRIDE,
                                   {{{0.f, {0.35f, 0.35f, 0.38f, 0.f}},
                                     {0.2f, {0.35f, 0.35f, 0.38f, 0.45f}},
                                     {1.f, {0.2f, 0.2f, 0.22f, 0.f}}}}});
            SpriteRendererConfig r;
            r.blend = ParticleBlendMode::ALPHA;
            e.renderers.push_back(ParticleRendererNode{Name("sprite"), true, r});
            break;
        }
        case ParticlePresetKind::RADIAL_BURST: {
            e.name     = emitterName.GetStr().empty() ? Name("radial_burst") : emitterName;
            e.capacity = 512u;
            pushOp(e.emitterInit, "lifecycle", EmitterLifecycleOp{1.5f, 0.f, ParticleLoopMode::INFINITE, 1u});
            pushOp(e.emitterUpdate, "burst", SpawnBurstOp{0.f, 80u, 100u, 1u, 0.f, 1.f});
            InitAttributesOp init;
            init.lifetime = MakeFloatRange(0.5f, 1.1f);
            init.size     = MakeFloatRange(0.05f, 0.12f);
            pushOp(e.particleSpawn, "init_attributes", init);
            pushOp(e.particleSpawn, "sphere_shell", SpawnShapeSphereOp{{0.f, 0.f, 0.f}, 0.15f, 0.1f, true, false});
            pushOp(e.particleSpawn, "radial_vel", InitVelocityRadialOp{MakeFloatRange(3.f, 7.f), {0.f, 0.f, 0.f}});
            pushOp(e.solverUpdate, "gravity", GravityForceOp{MakeVec3Const({0.f, -9.81f, 0.f}), MakeFloatConst(1.f), ParticleSimSpace::WORLD});
            pushOp(e.solverUpdate, "solve_motion", SolveForcesOp{MakeFloatConst(1.8f), 0.f, 20.f, true});
            pushOp(e.solverUpdate, "size_life", SizeOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, 1.f}, {1.f, 0.1f}}}});
            pushOp(e.solverUpdate, "color_life",
                   ColorOverLifeOp{ParticleModifierMode::OVERRIDE,
                                   {{{0.f, {1.f, 0.9f, 0.5f, 1.f}}, {0.6f, {1.f, 0.35f, 0.05f, 0.8f}}, {1.f, {0.4f, 0.05f, 0.f, 0.f}}}}});
            SpriteRendererConfig r;
            r.alignment       = ParticleSpriteAlignment::VELOCITY_STRETCHED;
            r.blend           = ParticleBlendMode::ADDITIVE;
            r.velocityStretch = 0.08f;
            e.renderers.push_back(ParticleRendererNode{Name("sprite"), true, r});
            break;
        }
        case ParticlePresetKind::PRECIPITATION: {
            e.name     = emitterName.GetStr().empty() ? Name("precipitation") : emitterName;
            e.capacity = 2048u;
            pushOp(e.emitterInit, "lifecycle", EmitterLifecycleOp{2.f, 0.f, ParticleLoopMode::INFINITE, 1u});
            pushOp(e.emitterUpdate, "spawn_rate", SpawnRateOp{MakeFloatConst(256.f)});
            pushOp(e.emitterUpdate, "weather_input", ExternalInputOp{ParticleExternalInputMode::WORLD_PROVIDER});
            InitAttributesOp init;
            init.lifetime = MakeFloatRange(1.5f, 2.2f);
            init.size     = MakeFloatConst(0.06f);
            pushOp(e.particleSpawn, "init_attributes", init);
            pushOp(e.particleSpawn, "fall_vel", InitVelocityLinearOp{MakeVec3Const({0.f, -12.f, 0.f})});
            pushOp(e.solverUpdate, "solve_motion", SolveForcesOp{MakeFloatConst(0.f), 0.f, 0.f, true});
            SpriteRendererConfig r;
            r.alignment       = ParticleSpriteAlignment::VELOCITY_STRETCHED;
            r.blend           = ParticleBlendMode::ALPHA;
            r.velocityStretch = 0.04f;
            e.renderers.push_back(ParticleRendererNode{Name("sprite"), true, r});
            break;
        }
        case ParticlePresetKind::VORTEX_SWIRL: {
            e.name     = emitterName.GetStr().empty() ? Name("vortex_swirl") : emitterName;
            e.capacity = 1024u;
            pushOp(e.emitterInit, "lifecycle", EmitterLifecycleOp{3.f, 0.f, ParticleLoopMode::INFINITE, 1u});
            pushOp(e.emitterUpdate, "spawn_rate", SpawnRateOp{MakeFloatConst(80.f)});
            InitAttributesOp init;
            init.lifetime = MakeFloatRange(1.5f, 2.8f);
            init.size     = MakeFloatRange(0.05f, 0.14f);
            pushOp(e.particleSpawn, "init_attributes", init);
            pushOp(e.particleSpawn, "ring_shape", SpawnShapeRingOp{{0.f, 0.f, 0.f}, {0.f, 0.f, 0.f}, 0.6f, 1.2f});
            pushOp(e.particleSpawn, "up_vel", InitVelocityLinearOp{MakeVec3Range({-0.1f, 0.4f, -0.1f}, {0.1f, 0.9f, 0.1f})});
            pushOp(e.solverUpdate, "vortex",
                   VortexForceOp{{0.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, 4.f, MakeFloatConst(5.f), MakeFloatConst(1.2f), ParticleSimSpace::LOCAL});
            pushOp(e.solverUpdate, "solve_motion", SolveForcesOp{MakeFloatConst(0.45f), 0.f, 10.f, true});
            pushOp(e.solverUpdate, "color_life",
                   ColorOverLifeOp{ParticleModifierMode::OVERRIDE,
                                   {{{0.f, {0.3f, 0.8f, 1.f, 0.f}}, {0.2f, {0.4f, 0.9f, 1.f, 1.f}}, {1.f, {0.1f, 0.3f, 0.9f, 0.f}}}}});
            SpriteRendererConfig r;
            r.blend = ParticleBlendMode::ADDITIVE;
            e.renderers.push_back(ParticleRendererNode{Name("sprite"), true, r});
            break;
        }
        case ParticlePresetKind::SPARKS:
        default: {
            e.name     = emitterName.GetStr().empty() ? Name("sparks") : emitterName;
            e.capacity = 512u;
            pushOp(e.emitterInit, "lifecycle", EmitterLifecycleOp{2.f, 0.f, ParticleLoopMode::INFINITE, 1u});
            pushOp(e.emitterUpdate, "spawn_rate", SpawnRateOp{MakeFloatConst(40.f)});
            InitAttributesOp init;
            init.lifetime = MakeFloatRange(0.8f, 1.8f);
            init.size     = MakeFloatRange(0.04f, 0.1f);
            pushOp(e.particleSpawn, "init_attributes", init);
            pushOp(e.particleSpawn, "sphere_shape", SpawnShapeSphereOp{{0.f, 0.f, 0.f}, 0.2f, 1.f, false, false});
            pushOp(e.particleSpawn, "init_vel", InitVelocityLinearOp{MakeVec3Range({-0.8f, 1.2f, -0.8f}, {0.8f, 2.6f, 0.8f})});
            pushOp(e.solverUpdate, "gravity", GravityForceOp{MakeVec3Const({0.f, -2.5f, 0.f}), MakeFloatConst(1.f), ParticleSimSpace::WORLD});
            pushOp(e.solverUpdate, "solve_motion", SolveForcesOp{MakeFloatConst(0.15f), 0.f, 15.f, true});
            pushOp(e.solverUpdate, "size_life",
                   SizeOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, 0.8f}, {0.4f, 1.1f}, {1.f, 0.15f}}}});
            pushOp(e.solverUpdate, "color_life",
                   ColorOverLifeOp{ParticleModifierMode::OVERRIDE,
                                   {{{0.f, {1.f, 0.85f, 0.45f, 1.f}},
                                     {0.5f, {1.f, 0.4f, 0.08f, 0.9f}},
                                     {1.f, {0.4f, 0.05f, 0.f, 0.f}}}}});
            SpriteRendererConfig r;
            r.alignment       = ParticleSpriteAlignment::VELOCITY_STRETCHED;
            r.blend           = ParticleBlendMode::ADDITIVE;
            r.velocityStretch = 0.06f;
            e.renderers.push_back(ParticleRendererNode{Name("sprite"), true, r});
            break;
        }
        }
        return e;
    }

} // namespace sky::particle
