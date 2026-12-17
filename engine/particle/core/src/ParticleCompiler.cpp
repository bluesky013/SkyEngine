#include <particle/ParticleCompiler.h>

#include <core/hash/Fnv1a.h>
#include <core/math/Quaternion.h>
#include <particle/ParticleState.h>
#include <particle/ParticleSystemDesc.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>

namespace sky::particle {
    namespace {
        constexpr float kDegToRad = 3.14159265358979323846f / 180.f;

        bool Finite(float v) noexcept
        {
            return std::isfinite(v);
        }

        bool Finite(const Vector2 &v) noexcept
        {
            return std::isfinite(v.x) && std::isfinite(v.y);
        }

        bool Finite(const Vector3 &v) noexcept
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool Finite(const Vector4 &v) noexcept
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
        }

        Matrix4 BuildLocalTransform(const Vector3 &offset, const Vector3 &rotationEulerDeg)
        {
            Quaternion q;
            q.FromEulerYZX(rotationEulerDeg);
            Matrix4 m = q.ToMatrix();
            m.m[3][0] = offset.x;
            m.m[3][1] = offset.y;
            m.m[3][2] = offset.z;
            m.m[3][3] = 1.f;
            return m;
        }

        Vector3 SafeNormalize(const Vector3 &v, const Vector3 &fallback) noexcept
        {
            const float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
            if (!(lenSq > 1e-12f) || !std::isfinite(lenSq))
                return fallback;
            const float inv = 1.f / std::sqrt(lenSq);
            return {v.x * inv, v.y * inv, v.z * inv};
        }

        uint64_t HashBytes(uint64_t hash, const void *data, size_t size) noexcept
        {
            const auto *bytes = static_cast<const uint8_t *>(data);
            for (size_t i = 0; i < size; ++i) {
                hash ^= bytes[i];
                hash *= 1099511628211ull;
            }
            return hash;
        }

        struct LutBaker {
            ParticleLutAtlas &atlas;
            uint32_t          scalarRow     = INVALID_PARTICLE_SLOT;
            uint32_t          scalarChannel = 4u;

            explicit LutBaker(ParticleLutAtlas &target) : atlas(target)
            {
                atlas.width    = PARTICLE_LUT_WIDTH;
                atlas.rowCount = 0u;
                atlas.texels.clear();
            }

            uint32_t AllocateRow()
            {
                const uint32_t row = atlas.rowCount++;
                atlas.texels.resize(static_cast<size_t>(atlas.rowCount) * atlas.width, Vector4{0.f, 0.f, 0.f, 0.f});
                return row;
            }

            std::pair<uint32_t, uint32_t> BakeScalarCurve(const FloatCurve &curve)
            {
                if (scalarChannel >= 4u) {
                    scalarRow     = AllocateRow();
                    scalarChannel = 0u;
                }
                const uint32_t row = scalarRow;
                const uint32_t ch  = scalarChannel++;
                const float    inv = atlas.width > 1u ? 1.f / static_cast<float>(atlas.width - 1u) : 0.f;
                for (uint32_t i = 0; i < atlas.width; ++i) {
                    const float t                                            = static_cast<float>(i) * inv;
                    atlas.texels[static_cast<size_t>(row) * atlas.width + i].v[ch] = curve.Evaluate(t);
                }
                return {row, ch};
            }

            uint32_t BakeColorGradient(const ColorGradient &gradient)
            {
                const uint32_t row = AllocateRow();
                const float    inv = atlas.width > 1u ? 1.f / static_cast<float>(atlas.width - 1u) : 0.f;
                for (uint32_t i = 0; i < atlas.width; ++i) {
                    const Color c                                      = gradient.Evaluate(static_cast<float>(i) * inv);
                    atlas.texels[static_cast<size_t>(row) * atlas.width + i] = Vector4{c.r, c.g, c.b, c.a};
                }
                return row;
            }
        };

        uint32_t FindUserParamIndex(const std::vector<ParticleUserParamDesc> &params, const Name &name, ParticleUserParamType expectedType)
        {
            for (uint32_t i = 0; i < params.size(); ++i) {
                if (params[i].name == name)
                    return params[i].type == expectedType ? i : INVALID_PARTICLE_SLOT;
            }
            return INVALID_PARTICLE_SLOT;
        }

        uint32_t SpaceFlag(ParticleSimSpace space) noexcept
        {
            return space == ParticleSimSpace::WORLD ? GPU_OP_FLAG_WORLD_SPACE : 0u;
        }

    } // namespace

    Vector4 ParticleLutAtlas::Sample(uint32_t row, float t) const noexcept
    {
        if (width == 0u || row >= rowCount || texels.size() < static_cast<size_t>(rowCount) * width)
            return Vector4{1.f, 1.f, 1.f, 1.f};
        const float    clamped = std::isfinite(t) ? std::clamp(t, 0.f, 1.f) : 0.f;
        const float    u       = clamped * static_cast<float>(width - 1u);
        const uint32_t idx0    = std::min(static_cast<uint32_t>(u), width - 1u);
        const uint32_t idx1    = std::min(idx0 + 1u, width - 1u);
        const float    frac    = u - static_cast<float>(idx0);
        const size_t   base    = static_cast<size_t>(row) * width;
        const Vector4 &a       = texels[base + idx0];
        const Vector4 &b       = texels[base + idx1];
        return a + (b - a) * frac;
    }

    float ParticleLutAtlas::SampleChannel(uint32_t row, uint32_t channel, float t) const noexcept
    {
        const Vector4 v = Sample(row, t);
        return channel < 4u ? v.v[channel] : v.x;
    }

    uint64_t HashCompiledEmitter(const CompiledEmitterProgram &program) noexcept
    {
        uint64_t   hash = FNVOffsetBias64;
        const auto u64  = [&](uint64_t value) {
            for (uint32_t b = 0; b < 8; ++b) {
                const uint8_t byte = static_cast<uint8_t>(value >> (b * 8u));
                hash               = HashBytes(hash, &byte, 1u);
            }
        };
        const auto f32 = [&](float value) {
            const uint32_t bits = std::bit_cast<uint32_t>(value);
            u64(bits == 0x80000000u ? 0u : bits);
        };
        const auto vec3 = [&](const Vector3 &v) {
            f32(v.x);
            f32(v.y);
            f32(v.z);
        };
        const auto vec4 = [&](const Vector4 &v) {
            f32(v.x);
            f32(v.y);
            f32(v.z);
            f32(v.w);
        };
        const auto str = [&](std::string_view s) {
            u64(s.size());
            hash = HashBytes(hash, s.data(), s.size());
        };

        str(program.name.GetStr());
        u64(program.enabled ? 1u : 0u);
        u64(static_cast<uint32_t>(program.simTarget));
        u64(static_cast<uint32_t>(program.simSpace));
        u64(program.capacity);
        u64(program.spawnOpOffset);
        u64(program.spawnOpCount);
        u64(program.solverOpOffset);
        u64(program.solverOpCount);
        u64(program.subUvColumns);
        u64(program.subUvRows);
        u64(program.eventTriggerMask);
        u64(program.dynamicFloat4Count);

        const auto &c = program.control;
        f32(c.duration);
        f32(c.startDelay);
        u64(static_cast<uint32_t>(c.loopMode));
        u64(c.loopCount);
        u64(static_cast<uint32_t>(c.completionMode));
        f32(c.warmupSeconds);
        u64(static_cast<uint32_t>(c.seedMode));
        u64(c.fixedSeed);
        vec3(c.localBounds.min);
        vec3(c.localBounds.max);
        f32(c.spawnRateConstant);
        u64(c.spawnRateLutRow);
        u64(c.spawnRateLutChannel);
        u64(c.spawnRateUserParamIndex);
        f32(c.spawnRateScale);
        f32(c.spawnRateBias);
        f32(c.rateScaleConstant);
        u64(c.rateScaleUserParamIndex);
        f32(c.rateScaleScale);
        f32(c.rateScaleBias);
        f32(c.spawnPerUnitRate);
        f32(c.spawnPerUnitMinSpeed);
        u64(c.spawnPerUnitUserParamIndex);
        f32(c.spawnPerUnitScale);
        f32(c.spawnPerUnitBias);
        u64(c.bursts.size());
        for (const auto &b : c.bursts) {
            f32(b.time);
            u64(b.countMin);
            u64(b.countMax);
            u64(b.cycles);
            f32(b.interval);
            f32(b.probability);
        }

        u64(program.opStream.size());
        for (const auto &op : program.opStream) {
            u64(op.opCode);
            u64(op.flags);
            u64(op.paramOffset);
            u64(op.dynamicSlot);
        }
        u64(program.paramArena.size());
        for (const auto &slot : program.paramArena)
            vec4(slot);
        u64(program.dynamicBindings.size());
        for (const auto &b : program.dynamicBindings) {
            u64(b.userParamIndex);
            u64(b.dynamicFloat4Index);
            u64(b.channel);
            u64(static_cast<uint32_t>(b.kind));
            f32(b.scale);
            vec3(b.bias);
            u64(b.lutRow);
            u64(b.lutChannel);
        }
        u64(program.lutAtlas.width);
        u64(program.lutAtlas.rowCount);
        for (const auto &t : program.lutAtlas.texels)
            vec4(t);
        u64(program.renderers.size());
        for (const auto &r : program.renderers) {
            str(r.name.GetStr());
            u64(static_cast<uint32_t>(r.type));
            u64(static_cast<uint32_t>(r.blend));
            hash = HashBytes(hash, r.texture.data, sizeof(r.texture.data));
            hash = HashBytes(hash, r.mesh.data, sizeof(r.mesh.data));
            u64(r.variantKey);
            u64(r.paramBlock.size());
            for (const auto &slot : r.paramBlock)
                vec4(slot);
        }
        u64(program.subEmitters.size());
        for (const auto &s : program.subEmitters) {
            u64(s.targetEmitterIndex);
            u64(static_cast<uint32_t>(s.trigger));
            u64(s.spawnCount);
            f32(s.probability);
            f32(s.inheritVelocity);
            u64(s.inheritColor ? 1u : 0u);
            f32(s.inheritSizeScale);
        }
        return hash;
    }

    uint64_t HashCompiledSystem(const CompiledParticleSystem &system) noexcept
    {
        uint64_t   hash = FNVOffsetBias64;
        const auto u64  = [&](uint64_t value) {
            for (uint32_t b = 0; b < 8; ++b) {
                const uint8_t byte = static_cast<uint8_t>(value >> (b * 8u));
                hash               = HashBytes(hash, &byte, 1u);
            }
        };
        const auto f32 = [&](float value) {
            const uint32_t bits = std::bit_cast<uint32_t>(value);
            u64(bits == 0x80000000u ? 0u : bits);
        };
        u64(system.schemaVersion);
        f32(system.settings.fixedBounds.min.x);
        f32(system.settings.fixedBounds.min.y);
        f32(system.settings.fixedBounds.min.z);
        f32(system.settings.fixedBounds.max.x);
        f32(system.settings.fixedBounds.max.y);
        f32(system.settings.fixedBounds.max.z);
        f32(system.settings.lod.startDistance);
        f32(system.settings.lod.endDistance);
        f32(system.settings.lod.minRateScale);
        f32(system.settings.lod.cullDistance);
        u64(system.userParameters.size());
        for (const auto &p : system.userParameters) {
            const auto name = p.name.GetStr();
            u64(name.size());
            hash = HashBytes(hash, name.data(), name.size());
            u64(static_cast<uint32_t>(p.type));
            f32(p.floatDefault);
            f32(p.vec3Default.x);
            f32(p.vec3Default.y);
            f32(p.vec3Default.z);
            f32(p.colorDefault.r);
            f32(p.colorDefault.g);
            f32(p.colorDefault.b);
            f32(p.colorDefault.a);
            u64(p.boolDefault ? 1u : 0u);
        }
        u64(system.emitters.size());
        for (const auto &e : system.emitters)
            u64(e.hash);
        return hash;
    }

    bool ValidateCompiledEmitter(const CompiledEmitterProgram &program, std::string &error)
    {
        if (program.name.GetStr().empty() || program.name.GetStr().size() > 256u)
            return error = "Compiled emitter requires a bounded non-empty name", false;
        if (!IsValidParticleEnum(program.simTarget) || !IsValidParticleEnum(program.simSpace))
            return error = "Compiled emitter simTarget or simSpace is invalid", false;
        if (program.capacity == 0u || program.capacity > MAX_PARTICLE_CAPACITY)
            return error = "Compiled emitter capacity is out of range", false;
        if (program.opStream.size() > MAX_PARTICLE_OPS_PER_EMITTER || program.renderers.size() > MAX_PARTICLE_RENDERERS)
            return error = "Compiled emitter exceeds op or renderer limits", false;
        if (program.spawnOpOffset > program.opStream.size() || program.spawnOpCount > program.opStream.size() - program.spawnOpOffset ||
            program.solverOpOffset > program.opStream.size() || program.solverOpCount > program.opStream.size() - program.solverOpOffset)
            return error = "Compiled emitter stage op slices exceed opStream bounds", false;
        if (program.lutAtlas.width != PARTICLE_LUT_WIDTH ||
            program.lutAtlas.texels.size() != static_cast<size_t>(program.lutAtlas.rowCount) * program.lutAtlas.width)
            return error = "Compiled emitter LUT atlas dimensions are invalid", false;
        if (program.subUvColumns < 1u || program.subUvColumns > MAX_PARTICLE_SUB_UV_DIMENSION || program.subUvRows < 1u ||
            program.subUvRows > MAX_PARTICLE_SUB_UV_DIMENSION)
            return error = "Compiled emitter SubUV grid is invalid", false;
        const auto &c = program.control;
        if (!Finite(c.duration) || c.duration <= 0.f || !Finite(c.startDelay) || c.startDelay < 0.f ||
            !IsValidParticleEnum(c.loopMode) || (c.loopMode == ParticleLoopMode::COUNT && c.loopCount == 0u) ||
            !IsValidParticleEnum(c.completionMode) || !Finite(c.warmupSeconds) || c.warmupSeconds < 0.f ||
            c.warmupSeconds > MAX_PARTICLE_WARMUP_SECONDS || !IsValidParticleEnum(c.seedMode) || !c.localBounds.Valid() ||
            !Finite(c.spawnRateConstant) || c.spawnRateConstant < 0.f || !Finite(c.spawnRateScale) || !Finite(c.spawnRateBias) ||
            !Finite(c.rateScaleConstant) || c.rateScaleConstant < 0.f || !Finite(c.rateScaleScale) || !Finite(c.rateScaleBias) ||
            !Finite(c.spawnPerUnitRate) || c.spawnPerUnitRate < 0.f || !Finite(c.spawnPerUnitMinSpeed) || c.spawnPerUnitMinSpeed < 0.f ||
            !Finite(c.spawnPerUnitScale) || !Finite(c.spawnPerUnitBias))
            return error = "Compiled emitter control parameters are invalid", false;
        for (const auto &b : c.bursts) {
            if (!Finite(b.time) || b.time < 0.f || b.countMin > b.countMax || b.countMax > MAX_PARTICLE_CAPACITY ||
                !Finite(b.interval) || b.interval < 0.f || (b.interval > 0.f && b.interval < 1e-4f) || !Finite(b.probability) ||
                b.probability < 0.f || b.probability > 1.f)
                return error = "Compiled emitter burst schedule is invalid", false;
        }
        if (c.spawnRateLutRow != INVALID_PARTICLE_SLOT && c.spawnRateLutRow >= program.lutAtlas.rowCount)
            return error = "Compiled spawnRate LUT row is out of bounds", false;
        for (const auto &v : program.paramArena)
            if (!Finite(v))
                return error = "Compiled paramArena contains non-finite value", false;
        for (const auto &t : program.lutAtlas.texels)
            if (!Finite(t))
                return error = "Compiled LUT atlas contains non-finite value", false;
        for (const auto &op : program.opStream) {
            const auto code = static_cast<ParticleOpCode>(op.opCode);
            if (!IsValidParticleEnum(code) || op.paramOffset > program.paramArena.size())
                return error = "Compiled opStream entry is invalid", false;
            if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot >= program.dynamicFloat4Count)
                return error = "Compiled op dynamicSlot exceeds dynamicFloat4Count", false;
            if (code == ParticleOpCode::INIT_ATTRIBUTES && (((op.flags >> GPU_OP_DYN_MASK_SHIFT) & 8u) != 0u)) {
                if (op.dynamicSlot == INVALID_PARTICLE_SLOT || op.dynamicSlot + 1u >= program.dynamicFloat4Count)
                    return error = "Compiled INIT_ATTRIBUTES dynamic color slot is out of bounds", false;
            }
        }
        for (const auto &b : program.dynamicBindings) {
            if (!IsValidParticleEnum(b.kind) || b.dynamicFloat4Index >= program.dynamicFloat4Count || b.channel >= 4u || !Finite(b.scale) ||
                !Finite(b.bias))
                return error = "Compiled dynamic binding is out of bounds", false;
            if (b.kind == DynamicBindingKind::CURVE_SCALAR &&
                (b.lutRow >= program.lutAtlas.rowCount || b.lutChannel >= 4u))
                return error = "Compiled curve dynamic binding LUT index is out of bounds", false;
        }
        if (program.subEmitters.size() > MAX_PARTICLE_SUB_EMITTERS)
            return error = "Compiled emitter exceeds maximum sub-emitter rules", false;
        for (const auto &s : program.subEmitters) {
            if (!IsValidParticleEnum(s.trigger) || s.spawnCount == 0u || s.spawnCount > MAX_PARTICLE_CAPACITY || !Finite(s.probability) ||
                s.probability < 0.f || s.probability > 1.f || !Finite(s.inheritVelocity) || !Finite(s.inheritSizeScale) ||
                s.inheritSizeScale < 0.f)
                return error = "Compiled sub-emitter rule is invalid", false;
        }
        for (const auto &r : program.renderers) {
            if (!IsValidParticleEnum(r.type) || !IsValidParticleEnum(r.blend))
                return error = "Compiled renderer enum is invalid", false;
            for (const auto &slot : r.paramBlock)
                if (!Finite(slot))
                    return error = "Compiled renderer paramBlock contains non-finite value", false;
        }
        return true;
    }

    bool ValidateCompiledSystem(const CompiledParticleSystem &system, std::string &error)
    {
        if (system.schemaVersion != 1u || system.emitters.empty() || system.emitters.size() > MAX_PARTICLE_EMITTERS ||
            !system.settings.fixedBounds.Valid() || !ValidateLodPolicy(system.settings.lod, error) ||
            system.userParameters.size() > MAX_PARTICLE_USER_PARAMETERS)
            return error.empty() ? (error = "Compiled particle system header is invalid", false) : false;
        const size_t n = system.emitters.size();
        for (const auto &e : system.emitters) {
            if (!ValidateCompiledEmitter(e, error))
                return false;
            for (const auto &s : e.subEmitters) {
                if (s.targetEmitterIndex >= n)
                    return error = "Compiled sub-emitter target index is out of range", false;
            }
        }
        // Acyclic DAG check for sub-emitter links.
        std::vector<uint8_t> color(n, 0u);
        const auto           hasCycle = [&](auto &self, size_t u) -> bool {
            color[u] = 1u;
            for (const auto &s : system.emitters[u].subEmitters) {
                const size_t v = s.targetEmitterIndex;
                if (color[v] == 1u)
                    return true;
                if (color[v] == 0u && self(self, v))
                    return true;
            }
            color[u] = 2u;
            return false;
        };
        for (size_t i = 0; i < n; ++i) {
            if (color[i] == 0u && hasCycle(hasCycle, i))
                return error = "Compiled sub-emitter graph contains a cycle", false;
        }
        return true;
    }

    ParticleCompileResult CompileParticleSystem(const ParticleSystemDesc &desc)
    {
        ParticleCompileResult result;
        const auto            addDiag = [&](uint32_t emIdx, ParticleStage st, uint32_t opIdx, std::string msg) {
            result.diagnostics.push_back({emIdx, st, opIdx, std::move(msg)});
        };

        if (desc.schemaVersion != 1u) {
            addDiag(0u, ParticleStage::EMITTER_INIT, 0u, "Unsupported ParticleSystemDesc schemaVersion");
            return result;
        }
        if (!desc.settings.fixedBounds.Valid()) {
            addDiag(0u, ParticleStage::EMITTER_INIT, 0u, "System fixedBounds is invalid");
            return result;
        }
        std::string lodErr;
        if (!ValidateLodPolicy(desc.settings.lod, lodErr)) {
            addDiag(0u, ParticleStage::EMITTER_INIT, 0u, std::move(lodErr));
            return result;
        }
        if (desc.emitters.empty() || desc.emitters.size() > MAX_PARTICLE_EMITTERS) {
            addDiag(0u, ParticleStage::EMITTER_INIT, 0u, "Particle system requires between 1 and 64 emitters");
            return result;
        }
        if (desc.userParameters.size() > MAX_PARTICLE_USER_PARAMETERS) {
            addDiag(0u, ParticleStage::EMITTER_INIT, 0u, "Particle system exceeds maximum user parameters");
            return result;
        }

        std::unordered_set<std::string> seenUserParams;
        for (uint32_t i = 0; i < desc.userParameters.size(); ++i) {
            const auto &up   = desc.userParameters[i];
            const auto  name = up.name.GetStr();
            if (name.empty() || name.size() > 256u || !IsValidParticleEnum(up.type) || !Finite(up.floatDefault) ||
                !Finite(up.vec3Default) || !Finite(up.colorDefault.r) || !Finite(up.colorDefault.g) || !Finite(up.colorDefault.b) ||
                !Finite(up.colorDefault.a)) {
                addDiag(0u, ParticleStage::EMITTER_INIT, i, "Invalid user parameter descriptor");
                continue;
            }
            if (!seenUserParams.emplace(name).second) {
                addDiag(0u, ParticleStage::EMITTER_INIT, i, "Duplicate user parameter name: " + std::string(name));
            }
        }

        result.system.schemaVersion  = desc.schemaVersion;
        result.system.settings       = desc.settings;
        result.system.userParameters = desc.userParameters;

        std::unordered_set<std::string> seenEmitterNames;
        for (uint32_t emIdx = 0; emIdx < desc.emitters.size(); ++emIdx) {
            const auto &em   = desc.emitters[emIdx];
            const auto  name = em.name.GetStr();
            if (name.empty() || name.size() > 256u) {
                addDiag(emIdx, ParticleStage::EMITTER_INIT, 0u, "Emitter name must be non-empty and <= 256 characters");
                continue;
            }
            if (!seenEmitterNames.emplace(name).second) {
                addDiag(emIdx, ParticleStage::EMITTER_INIT, 0u, "Duplicate emitter name: " + std::string(name));
                continue;
            }
            if (!IsValidParticleEnum(em.simTarget) || !IsValidParticleEnum(em.simSpace)) {
                addDiag(emIdx, ParticleStage::EMITTER_INIT, 0u, "Emitter simTarget or simSpace is invalid");
                continue;
            }
            if (em.capacity == 0u || em.capacity > MAX_PARTICLE_CAPACITY) {
                addDiag(emIdx, ParticleStage::EMITTER_INIT, 0u, "Emitter capacity must be in [1, MAX_PARTICLE_CAPACITY]");
                continue;
            }
            if (em.emitterInit.size() > MAX_PARTICLE_OPS_PER_STAGE || em.emitterUpdate.size() > MAX_PARTICLE_OPS_PER_STAGE ||
                em.particleSpawn.size() > MAX_PARTICLE_OPS_PER_STAGE || em.solverUpdate.size() > MAX_PARTICLE_OPS_PER_STAGE) {
                addDiag(emIdx, ParticleStage::EMITTER_INIT, 0u, "Emitter stage exceeds maximum op count");
                continue;
            }
            if (em.particleSpawn.size() + em.solverUpdate.size() > MAX_PARTICLE_OPS_PER_EMITTER) {
                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, 0u, "Emitter exceeds maximum combined spawn/solver op count");
                continue;
            }
            if (em.renderers.size() > MAX_PARTICLE_RENDERERS) {
                addDiag(emIdx, ParticleStage::RENDER, 0u, "Emitter exceeds maximum renderer count");
                continue;
            }

            CompiledEmitterProgram program;
            program.name                = em.name;
            program.enabled             = em.enabled;
            program.simTarget           = em.simTarget;
            program.simSpace            = em.simSpace;
            program.capacity            = em.capacity;
            program.control.localBounds = desc.settings.fixedBounds;
            LutBaker baker(program.lutAtlas);

            const size_t diagCountBefore = result.diagnostics.size();

            // Bind optional FloatParam (USER_PARAM or emitter-age CURVE) into dynamicArena.
            const auto resolveFloatStaticAndBind = [&](const FloatParam &p, ParticleStage st, uint32_t opIdx, uint32_t dynSlot, uint32_t ch,
                                                       uint32_t dynBit, uint32_t &dynMask, float &outMin, float &outMax, bool allowRange) {
                std::string err;
                if (!ValidateFloatParam(p, err)) {
                    addDiag(emIdx, st, opIdx, err);
                    return;
                }
                if (p.mode == ParticleParamMode::CONSTANT) {
                    outMin = outMax = p.constant;
                } else if (p.mode == ParticleParamMode::RANGE) {
                    if (!allowRange) {
                        addDiag(emIdx, st, opIdx, "RANGE mode is not supported on this scalar parameter");
                        return;
                    }
                    outMin = p.min;
                    outMax = p.max;
                } else if (p.mode == ParticleParamMode::USER_PARAM) {
                    const uint32_t idx = FindUserParamIndex(desc.userParameters, p.userParam, ParticleUserParamType::FLOAT);
                    if (idx == INVALID_PARTICLE_SLOT) {
                        addDiag(emIdx, st, opIdx, "Unresolved or mismatched FLOAT user parameter: " + std::string(p.userParam.GetStr()));
                        return;
                    }
                    const float defVal = desc.userParameters[idx].floatDefault * p.scale + p.bias;
                    outMin = outMax = defVal;
                    dynMask |= dynBit;
                    program.dynamicBindings.push_back(
                        {idx, dynSlot, ch, DynamicBindingKind::FLOAT_SCALAR, p.scale, Vector3{p.bias, 0.f, 0.f}});
                } else if (p.mode == ParticleParamMode::CURVE) {
                    if (p.curve.keys.empty()) {
                        addDiag(emIdx, st, opIdx, "CURVE scalar parameter requires at least one key");
                        return;
                    }
                    const auto [row, lutCh] = baker.BakeScalarCurve(p.curve);
                    const float defVal      = p.curve.Evaluate(0.f);
                    outMin = outMax = defVal;
                    dynMask |= dynBit;
                    program.dynamicBindings.push_back(
                        {INVALID_PARTICLE_SLOT, dynSlot, ch, DynamicBindingKind::CURVE_SCALAR, 1.f, {}, row, lutCh});
                } else {
                    addDiag(emIdx, st, opIdx, "Unsupported scalar parameter mode");
                }
            };

            const auto resolveVec3StaticAndBind = [&](const Vec3Param &p, ParticleStage st, uint32_t opIdx, uint32_t dynSlot, uint32_t dynBit,
                                                uint32_t &dynMask, Vector3 &outMin, Vector3 &outMax, bool allowRange) {
                std::string err;
                if (!ValidateVec3Param(p, err)) {
                    addDiag(emIdx, st, opIdx, err);
                    return;
                }
                if (p.mode == ParticleParamMode::CONSTANT) {
                    outMin = outMax = p.constant;
                } else if (p.mode == ParticleParamMode::RANGE) {
                    if (!allowRange) {
                        addDiag(emIdx, st, opIdx, "RANGE mode is not supported on this vector force parameter");
                        return;
                    }
                    outMin = p.min;
                    outMax = p.max;
                } else if (p.mode == ParticleParamMode::USER_PARAM) {
                    const uint32_t idx = FindUserParamIndex(desc.userParameters, p.userParam, ParticleUserParamType::VEC3);
                    if (idx == INVALID_PARTICLE_SLOT) {
                        addDiag(emIdx, st, opIdx, "Unresolved or mismatched VEC3 user parameter: " + std::string(p.userParam.GetStr()));
                        return;
                    }
                    outMin = outMax = desc.userParameters[idx].vec3Default * p.scale + p.bias;
                    dynMask |= dynBit;
                    program.dynamicBindings.push_back({idx, dynSlot, 0u, DynamicBindingKind::VEC3_XYZ, p.scale, p.bias});
                } else {
                    addDiag(emIdx, st, opIdx, "CURVE mode is not supported on this vector parameter");
                }
            };

            // ---- Stage 1: Emitter Init ----
            for (uint32_t opIdx = 0; opIdx < em.emitterInit.size(); ++opIdx) {
                const auto &node = em.emitterInit[opIdx];
                if (!node.enabled)
                    continue;
                const auto code = GetOpCode(node.payload);
                if (GetOpStage(code) != ParticleStage::EMITTER_INIT) {
                    addDiag(emIdx, ParticleStage::EMITTER_INIT, opIdx, "Op does not belong to EMITTER_INIT stage");
                    continue;
                }
                std::visit(
                    [&](const auto &cfg) {
                        using T = std::decay_t<decltype(cfg)>;
                        if constexpr (std::is_same_v<T, EmitterLifecycleOp>) {
                            if (!Finite(cfg.duration) || cfg.duration <= 0.f || !Finite(cfg.startDelay) || cfg.startDelay < 0.f ||
                                !IsValidParticleEnum(cfg.loopMode) || (cfg.loopMode == ParticleLoopMode::COUNT && cfg.loopCount == 0u) ||
                                !IsValidParticleEnum(cfg.completionMode)) {
                                addDiag(emIdx, ParticleStage::EMITTER_INIT, opIdx, "EmitterLifecycleOp has invalid values");
                                return;
                            }
                            program.control.duration       = cfg.duration;
                            program.control.startDelay     = cfg.startDelay;
                            program.control.loopMode       = cfg.loopMode;
                            program.control.loopCount      = cfg.loopCount;
                            program.control.completionMode = cfg.completionMode;
                        } else if constexpr (std::is_same_v<T, EmitterWarmupOp>) {
                            if (!Finite(cfg.warmupSeconds) || cfg.warmupSeconds < 0.f || cfg.warmupSeconds > MAX_PARTICLE_WARMUP_SECONDS) {
                                addDiag(emIdx, ParticleStage::EMITTER_INIT, opIdx, "EmitterWarmupOp warmupSeconds out of [0, 60]");
                                return;
                            }
                            program.control.warmupSeconds = cfg.warmupSeconds;
                        } else if constexpr (std::is_same_v<T, EmitterSeedOp>) {
                            if (!IsValidParticleEnum(cfg.seedMode)) {
                                addDiag(emIdx, ParticleStage::EMITTER_INIT, opIdx, "EmitterSeedOp seedMode invalid");
                                return;
                            }
                            program.control.seedMode  = cfg.seedMode;
                            program.control.fixedSeed = cfg.fixedSeed;
                        } else if constexpr (std::is_same_v<T, EmitterBoundsOp>) {
                            if (!cfg.localBounds.Valid()) {
                                addDiag(emIdx, ParticleStage::EMITTER_INIT, opIdx, "EmitterBoundsOp localBounds invalid");
                                return;
                            }
                            program.control.localBounds = cfg.localBounds;
                        }
                    },
                    node.payload);
            }

            // ---- Stage 2: Emitter Update ----
            for (uint32_t opIdx = 0; opIdx < em.emitterUpdate.size(); ++opIdx) {
                const auto &node = em.emitterUpdate[opIdx];
                if (!node.enabled)
                    continue;
                const auto code = GetOpCode(node.payload);
                if (GetOpStage(code) != ParticleStage::EMITTER_UPDATE) {
                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "Op does not belong to EMITTER_UPDATE stage");
                    continue;
                }
                std::visit(
                    [&](const auto &cfg) {
                        using T = std::decay_t<decltype(cfg)>;
                        if constexpr (std::is_same_v<T, SpawnRateOp>) {
                            std::string err;
                            if (!ValidateFloatParam(cfg.rate, err)) {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, err);
                                return;
                            }
                            if (cfg.rate.mode == ParticleParamMode::CONSTANT) {
                                if (cfg.rate.constant < 0.f) {
                                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnRate must be non-negative");
                                    return;
                                }
                                program.control.spawnRateConstant += cfg.rate.constant;
                            } else if (cfg.rate.mode == ParticleParamMode::CURVE) {
                                const auto [row, ch]               = baker.BakeScalarCurve(cfg.rate.curve);
                                program.control.spawnRateLutRow     = row;
                                program.control.spawnRateLutChannel = ch;
                            } else if (cfg.rate.mode == ParticleParamMode::USER_PARAM) {
                                const uint32_t idx = FindUserParamIndex(desc.userParameters, cfg.rate.userParam, ParticleUserParamType::FLOAT);
                                if (idx == INVALID_PARTICLE_SLOT) {
                                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnRateOp references unknown FLOAT user parameter");
                                    return;
                                }
                                program.control.spawnRateUserParamIndex = idx;
                                program.control.spawnRateScale          = cfg.rate.scale;
                                program.control.spawnRateBias           = cfg.rate.bias;
                            } else {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnRateOp does not support RANGE mode");
                            }
                        } else if constexpr (std::is_same_v<T, SpawnBurstOp>) {
                            if (!Finite(cfg.time) || cfg.time < 0.f || cfg.countMin > cfg.countMax || cfg.countMax > MAX_PARTICLE_CAPACITY ||
                                !Finite(cfg.interval) || cfg.interval < 0.f || (cfg.interval > 0.f && cfg.interval < 1e-4f) ||
                                !Finite(cfg.probability) || cfg.probability < 0.f || cfg.probability > 1.f) {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnBurstOp has invalid values");
                                return;
                            }
                            program.control.bursts.push_back(
                                {cfg.time, cfg.countMin, cfg.countMax, cfg.cycles, cfg.interval, cfg.probability});
                        } else if constexpr (std::is_same_v<T, SpawnPerUnitOp>) {
                            std::string err;
                            if (!ValidateFloatParam(cfg.ratePerMeter, err) || !Finite(cfg.minSpeed) || cfg.minSpeed < 0.f) {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnPerUnitOp has invalid values");
                                return;
                            }
                            program.control.spawnPerUnitMinSpeed = cfg.minSpeed;
                            if (cfg.ratePerMeter.mode == ParticleParamMode::CONSTANT) {
                                if (cfg.ratePerMeter.constant < 0.f) {
                                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnPerUnit rate must be non-negative");
                                    return;
                                }
                                program.control.spawnPerUnitRate += cfg.ratePerMeter.constant;
                            } else if (cfg.ratePerMeter.mode == ParticleParamMode::USER_PARAM) {
                                const uint32_t idx =
                                    FindUserParamIndex(desc.userParameters, cfg.ratePerMeter.userParam, ParticleUserParamType::FLOAT);
                                if (idx == INVALID_PARTICLE_SLOT) {
                                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnPerUnitOp references unknown FLOAT user parameter");
                                    return;
                                }
                                program.control.spawnPerUnitUserParamIndex = idx;
                                program.control.spawnPerUnitScale          = cfg.ratePerMeter.scale;
                                program.control.spawnPerUnitBias           = cfg.ratePerMeter.bias;
                            } else {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "SpawnPerUnitOp supports CONSTANT or USER_PARAM only");
                            }
                        } else if constexpr (std::is_same_v<T, EmitterRateScaleOp>) {
                            std::string err;
                            if (!ValidateFloatParam(cfg.rateScale, err)) {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, err);
                                return;
                            }
                            if (cfg.rateScale.mode == ParticleParamMode::CONSTANT) {
                                if (cfg.rateScale.constant < 0.f) {
                                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "EmitterRateScale must be non-negative");
                                    return;
                                }
                                program.control.rateScaleConstant *= cfg.rateScale.constant;
                            } else if (cfg.rateScale.mode == ParticleParamMode::USER_PARAM) {
                                const uint32_t idx = FindUserParamIndex(desc.userParameters, cfg.rateScale.userParam, ParticleUserParamType::FLOAT);
                                if (idx == INVALID_PARTICLE_SLOT) {
                                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "EmitterRateScaleOp references unknown FLOAT user parameter");
                                    return;
                                }
                                program.control.rateScaleUserParamIndex = idx;
                                program.control.rateScaleScale          = cfg.rateScale.scale;
                                program.control.rateScaleBias           = cfg.rateScale.bias;
                            } else {
                                addDiag(emIdx, ParticleStage::EMITTER_UPDATE, opIdx, "EmitterRateScaleOp supports CONSTANT or USER_PARAM only");
                            }
                        }
                    },
                    node.payload);
            }

            // ---- Stage 3: Particle Spawn (lowers to variable-length GpuStageOp + 16B ParamArena) ----
            program.spawnOpOffset = static_cast<uint32_t>(program.opStream.size());
            for (uint32_t opIdx = 0; opIdx < em.particleSpawn.size(); ++opIdx) {
                const auto &node = em.particleSpawn[opIdx];
                if (!node.enabled)
                    continue;
                const auto code = GetOpCode(node.payload);
                if (GetOpStage(code) != ParticleStage::PARTICLE_SPAWN) {
                    addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "Op does not belong to PARTICLE_SPAWN stage");
                    continue;
                }
                std::visit(
                    [&](const auto &cfg) {
                        using T = std::decay_t<decltype(cfg)>;
                        GpuStageOp gpuOp;
                        gpuOp.opCode = static_cast<uint32_t>(code);

                        if constexpr (std::is_same_v<T, InitAttributesOp>) {
                            GpuInitAttributesParams p;
                            const uint32_t          candSlot = program.dynamicFloat4Count;
                            uint32_t                dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.lifetime, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 0u, 1u, dynMask,
                                                      p.lifetimeSizeRange.x, p.lifetimeSizeRange.y, true);
                            resolveFloatStaticAndBind(cfg.mass, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 1u, 2u, dynMask,
                                                      p.massSubUvRange.x, p.massSubUvRange.y, true);
                            resolveFloatStaticAndBind(cfg.size, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 2u, 4u, dynMask,
                                                      p.lifetimeSizeRange.z, p.lifetimeSizeRange.w, true);
                            std::string err;
                            if (!ValidateFloatParam(cfg.rotation, err) || !ValidateFloatParam(cfg.angularVelocity, err) ||
                                !ValidateFloatParam(cfg.initialSubUv, err) || !ValidateColorParam(cfg.color, err) || !Finite(cfg.sizeScale2D) ||
                                cfg.sizeScale2D.x < 0.f || cfg.sizeScale2D.y < 0.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, err.empty() ? "InitAttributesOp invalid parameter" : err);
                                return;
                            }
                            if (p.lifetimeSizeRange.x <= 0.f || p.massSubUvRange.x <= 0.f || p.lifetimeSizeRange.z < 0.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "InitAttributesOp lifetime/mass must be > 0 and size >= 0");
                                return;
                            }
                            const auto readSimpleRange = [&](const FloatParam &fp, float &mn, float &mx) {
                                if (fp.mode == ParticleParamMode::CONSTANT) {
                                    mn = mx = fp.constant;
                                } else if (fp.mode == ParticleParamMode::RANGE) {
                                    mn = fp.min;
                                    mx = fp.max;
                                } else {
                                    addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx,
                                            "InitAttributesOp rotation/angularVelocity/initialSubUv support CONSTANT or RANGE only");
                                }
                            };
                            readSimpleRange(cfg.rotation, p.rotAngVelRange.x, p.rotAngVelRange.y);
                            readSimpleRange(cfg.angularVelocity, p.rotAngVelRange.z, p.rotAngVelRange.w);
                            readSimpleRange(cfg.initialSubUv, p.massSubUvRange.z, p.massSubUvRange.w);
                            p.sizeScale2DAndColorLut.x = cfg.sizeScale2D.x;
                            p.sizeScale2DAndColorLut.y = cfg.sizeScale2D.y;
                            p.sizeScale2DAndColorLut.w = static_cast<float>(static_cast<uint32_t>(cfg.color.mode));

                            if (cfg.color.mode == ParticleColorParamMode::CONSTANT) {
                                p.colorMin = p.colorMax = {cfg.color.constant.r, cfg.color.constant.g, cfg.color.constant.b, cfg.color.constant.a};
                            } else if (cfg.color.mode == ParticleColorParamMode::RANDOM_BETWEEN) {
                                p.colorMin = {cfg.color.min.r, cfg.color.min.g, cfg.color.min.b, cfg.color.min.a};
                                p.colorMax = {cfg.color.max.r, cfg.color.max.g, cfg.color.max.b, cfg.color.max.a};
                            } else if (cfg.color.mode == ParticleColorParamMode::GRADIENT) {
                                const uint32_t row         = baker.BakeColorGradient(cfg.color.gradient);
                                p.sizeScale2DAndColorLut.z = static_cast<float>(row);
                            } else if (cfg.color.mode == ParticleColorParamMode::USER_PARAM) {
                                const uint32_t idx = FindUserParamIndex(desc.userParameters, cfg.color.userParam, ParticleUserParamType::COLOR);
                                if (idx == INVALID_PARTICLE_SLOT) {
                                    addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "InitAttributesOp references unknown COLOR user parameter");
                                    return;
                                }
                                const Color c = desc.userParameters[idx].colorDefault;
                                p.colorMin = p.colorMax = {c.r, c.g, c.b, c.a};
                                dynMask |= 8u;
                                program.dynamicBindings.push_back({idx, candSlot + 1u, 0u, DynamicBindingKind::COLOR_RGBA, 1.f, {}});
                            }
                            if (cfg.randomSubUvCell)
                                gpuOp.flags |= GPU_OP_FLAG_RANDOM_SUB_UV;
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                program.dynamicFloat4Count += (dynMask & 8u) ? 2u : 1u;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapePointOp>) {
                            if (!Finite(cfg.offset)) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapePointOp offset non-finite");
                                return;
                            }
                            GpuShapePointParams p{{cfg.offset.x, cfg.offset.y, cfg.offset.z, 0.f}};
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeBoxOp>) {
                            if (!Finite(cfg.offset) || !Finite(cfg.rotationEuler) || !Finite(cfg.halfExtent) || cfg.halfExtent.x < 0.f ||
                                cfg.halfExtent.y < 0.f || cfg.halfExtent.z < 0.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeBoxOp invalid values");
                                return;
                            }
                            GpuShapeBoxParams p{BuildLocalTransform(cfg.offset, cfg.rotationEuler),
                                                {cfg.halfExtent.x, cfg.halfExtent.y, cfg.halfExtent.z, 0.f}};
                            if (cfg.surfaceOnly)
                                gpuOp.flags |= GPU_OP_FLAG_SURFACE_ONLY;
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeSphereOp>) {
                            if (!Finite(cfg.offset) || !Finite(cfg.radius) || cfg.radius < 0.f || !Finite(cfg.shellThickness) ||
                                cfg.shellThickness < 0.f || cfg.shellThickness > 1.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeSphereOp invalid values");
                                return;
                            }
                            GpuShapeSphereParams p{{cfg.offset.x, cfg.offset.y, cfg.offset.z, cfg.radius}, {cfg.shellThickness, 0.f, 0.f, 0.f}};
                            if (cfg.surfaceOnly)
                                gpuOp.flags |= GPU_OP_FLAG_SURFACE_ONLY;
                            if (cfg.hemisphere)
                                gpuOp.flags |= GPU_OP_FLAG_HEMISPHERE;
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeConeOp>) {
                            if (!Finite(cfg.offset) || !Finite(cfg.rotationEuler) || !Finite(cfg.radius) || cfg.radius < 0.f ||
                                !Finite(cfg.coneAngleDeg) || cfg.coneAngleDeg < 0.f || cfg.coneAngleDeg > 89.5f || !Finite(cfg.height) ||
                                cfg.height < 0.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeConeOp invalid values");
                                return;
                            }
                            GpuShapeConeParams p{BuildLocalTransform(cfg.offset, cfg.rotationEuler),
                                                 {cfg.radius, cfg.coneAngleDeg * kDegToRad, cfg.height, 0.f}};
                            if (cfg.surfaceOnly)
                                gpuOp.flags |= GPU_OP_FLAG_SURFACE_ONLY;
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeCylinderOp>) {
                            if (!Finite(cfg.offset) || !Finite(cfg.rotationEuler) || !Finite(cfg.radius) || cfg.radius < 0.f ||
                                !Finite(cfg.height) || cfg.height < 0.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeCylinderOp invalid values");
                                return;
                            }
                            GpuShapeCylinderParams p{BuildLocalTransform(cfg.offset, cfg.rotationEuler), {cfg.radius, cfg.height, 0.f, 0.f}};
                            if (cfg.surfaceOnly)
                                gpuOp.flags |= GPU_OP_FLAG_SURFACE_ONLY;
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeRingOp>) {
                            if (!Finite(cfg.offset) || !Finite(cfg.rotationEuler) || !Finite(cfg.innerRadius) || !Finite(cfg.outerRadius) ||
                                cfg.innerRadius < 0.f || cfg.outerRadius < cfg.innerRadius || !Finite(cfg.arcAngleDeg) || cfg.arcAngleDeg <= 0.f ||
                                cfg.arcAngleDeg > 360.f || !Finite(cfg.startAngleDeg) || !IsValidParticleEnum(cfg.distribution)) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeRingOp invalid values");
                                return;
                            }
                            float          rMin = 1.f, rMax = 1.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.radiusScale, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 0u, 1u, dynMask, rMin, rMax,
                                                      false);
                            if (rMin < 0.f || rMax < 0.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeRingOp radiusScale must be non-negative");
                                return;
                            }
                            GpuShapeRingParams p{BuildLocalTransform(cfg.offset, cfg.rotationEuler),
                                                 {cfg.innerRadius, cfg.outerRadius, cfg.startAngleDeg * kDegToRad, cfg.arcAngleDeg * kDegToRad},
                                                 {rMin, static_cast<float>(static_cast<uint32_t>(cfg.distribution)), 0.f, 0.f}};
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeLineOp>) {
                            if (!Finite(cfg.start) || !Finite(cfg.end)) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeLineOp non-finite endpoints");
                                return;
                            }
                            GpuShapeLineParams p{{cfg.start.x, cfg.start.y, cfg.start.z, 0.f}, {cfg.end.x, cfg.end.y, cfg.end.z, 0.f}};
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SpawnShapeTorusOp>) {
                            if (!Finite(cfg.offset) || !Finite(cfg.rotationEuler) || !Finite(cfg.majorRadius) || cfg.majorRadius < 0.f ||
                                !Finite(cfg.minorRadius) || cfg.minorRadius < 0.f || !Finite(cfg.arcAngleDeg) || cfg.arcAngleDeg <= 0.f ||
                                cfg.arcAngleDeg > 360.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "SpawnShapeTorusOp invalid values");
                                return;
                            }
                            GpuShapeTorusParams p{BuildLocalTransform(cfg.offset, cfg.rotationEuler),
                                                  {cfg.majorRadius, cfg.minorRadius, cfg.arcAngleDeg * kDegToRad, 0.f}};
                            if (cfg.surfaceOnly)
                                gpuOp.flags |= GPU_OP_FLAG_SURFACE_ONLY;
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, InitVelocityLinearOp>) {
                            Vector3        mn{}, mx{};
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveVec3StaticAndBind(cfg.velocity, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 1u, dynMask, mn, mx, true);
                            GpuVelocityLinearParams p{{mn.x, mn.y, mn.z, cfg.velocity.mode == ParticleParamMode::RANGE ? 1.f : 0.f},
                                                      {mx.x, mx.y, mx.z, 0.f}};
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, InitVelocityRadialOp>) {
                            if (!Finite(cfg.originOffset)) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "InitVelocityRadialOp originOffset non-finite");
                                return;
                            }
                            float          sMin = 0.f, sMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.speed, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 3u, 2u, dynMask, sMin, sMax, true);
                            GpuVelocityRadialParams p{{cfg.originOffset.x, cfg.originOffset.y, cfg.originOffset.z, sMin}, {sMax, 0.f, 0.f, 0.f}};
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, InitVelocityConeOp>) {
                            if (!Finite(cfg.axis) || !Finite(cfg.coneAngleDeg) || cfg.coneAngleDeg < 0.f || cfg.coneAngleDeg > 180.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "InitVelocityConeOp invalid axis or angle");
                                return;
                            }
                            float          sMin = 0.f, sMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.speed, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 3u, 2u, dynMask, sMin, sMax, true);
                            const Vector3         axis = SafeNormalize(cfg.axis, {0.f, 1.f, 0.f});
                            GpuVelocityConeParams p{{axis.x, axis.y, axis.z, cfg.coneAngleDeg * kDegToRad}, {sMin, sMax, 0.f, 0.f}};
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, InheritEmitterVelocityOp>) {
                            if (!Finite(cfg.ratio) || cfg.ratio < 0.f || cfg.ratio > 10.f) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "InheritEmitterVelocityOp ratio out of [0, 10]");
                                return;
                            }
                            GpuInheritVelocityParams p{{cfg.ratio, 0.f, 0.f, 0.f}};
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, InitVelocityTangentialOp>) {
                            if (!Finite(cfg.origin) || !Finite(cfg.axis)) {
                                addDiag(emIdx, ParticleStage::PARTICLE_SPAWN, opIdx, "InitVelocityTangentialOp non-finite origin or axis");
                                return;
                            }
                            float          tMin = 0.f, tMax = 0.f, rMin = 0.f, rMax = 0.f, aMin = 0.f, aMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.tangentialSpeed, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 0u, 1u, dynMask, tMin,
                                                      tMax, true);
                            resolveFloatStaticAndBind(cfg.radialSpeed, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 1u, 2u, dynMask, rMin, rMax,
                                                      true);
                            resolveFloatStaticAndBind(cfg.axialSpeed, ParticleStage::PARTICLE_SPAWN, opIdx, candSlot, 2u, 4u, dynMask, aMin, aMax,
                                                      true);
                            const Vector3               axis = SafeNormalize(cfg.axis, {0.f, 1.f, 0.f});
                            GpuVelocityTangentialParams p{{cfg.origin.x, cfg.origin.y, cfg.origin.z, tMin},
                                                          {axis.x, axis.y, axis.z, tMax},
                                                          {rMin, rMax, aMin, aMax}};
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        }
                    },
                    node.payload);
            }
            program.spawnOpCount = static_cast<uint32_t>(program.opStream.size()) - program.spawnOpOffset;

            // ---- Stage 4: Solver Update (variable-length op stream, zero fixed force/constraint limits) ----
            program.solverOpOffset = static_cast<uint32_t>(program.opStream.size());
            bool solverResetsColor = false;
            bool solverResetsSize  = false;
            for (uint32_t opIdx = 0; opIdx < em.solverUpdate.size(); ++opIdx) {
                const auto &node = em.solverUpdate[opIdx];
                if (!node.enabled)
                    continue;
                const auto code = GetOpCode(node.payload);
                if (GetOpStage(code) != ParticleStage::SOLVER_UPDATE) {
                    addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "Op does not belong to SOLVER_UPDATE stage");
                    continue;
                }
                std::visit(
                    [&](const auto &cfg) {
                        using T = std::decay_t<decltype(cfg)>;
                        GpuStageOp gpuOp;
                        gpuOp.opCode = static_cast<uint32_t>(code);

                        if constexpr (std::is_same_v<T, GravityForceOp> || std::is_same_v<T, WindForceOp> ||
                                      std::is_same_v<T, AccelerationForceOp>) {
                            if (!IsValidParticleEnum(cfg.space)) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "Force op space invalid");
                                return;
                            }
                            const auto    &vecParam = [&]() -> const Vec3Param & {
                                if constexpr (std::is_same_v<T, WindForceOp>)
                                    return cfg.velocity;
                                else
                                    return cfg.acceleration;
                            }();
                            Vector3        vMin{}, vMax{};
                            float          sMin = 1.f, sMax = 1.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveVec3StaticAndBind(vecParam, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 1u, dynMask, vMin, vMax, false);
                            resolveFloatStaticAndBind(cfg.strength, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 3u, 2u, dynMask, sMin, sMax,
                                                      false);
                            GpuVectorForceParams p{{vMin.x, vMin.y, vMin.z, sMin}};
                            gpuOp.flags |= SpaceFlag(cfg.space);
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, PointAttractorForceOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.center) || !Finite(cfg.radius) || cfg.radius <= 0.f ||
                                !Finite(cfg.falloff) || cfg.falloff < 0.f || !Finite(cfg.killRadius) || cfg.killRadius < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "PointAttractorForceOp invalid values");
                                return;
                            }
                            float          sMin = 0.f, sMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.strength, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 3u, 2u, dynMask, sMin, sMax,
                                                      false);
                            GpuPointAttractorParams p{{cfg.center.x, cfg.center.y, cfg.center.z, cfg.radius},
                                                      {cfg.falloff, cfg.killRadius, sMin, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space);
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, VortexForceOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.origin) || !Finite(cfg.axis) || !Finite(cfg.radius) ||
                                cfg.radius <= 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "VortexForceOp invalid values");
                                return;
                            }
                            float          tMin = 0.f, tMax = 0.f, rMin = 0.f, rMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.tangentialStrength, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 0u, 1u, dynMask, tMin,
                                                      tMax, false);
                            resolveFloatStaticAndBind(cfg.radialPull, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 1u, 2u, dynMask, rMin, rMax,
                                                      false);
                            const Vector3   axis = SafeNormalize(cfg.axis, {0.f, 1.f, 0.f});
                            GpuVortexParams p{{cfg.origin.x, cfg.origin.y, cfg.origin.z, cfg.radius},
                                              {axis.x, axis.y, axis.z, tMin},
                                              {rMin, 0.f, 0.f, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space);
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, CurlNoiseForceOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.frequency) || cfg.frequency <= 0.f || !Finite(cfg.scrollSpeed) ||
                                cfg.octaves < 1u || cfg.octaves > 3u) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "CurlNoiseForceOp invalid values");
                                return;
                            }
                            float          aMin = 0.f, aMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.amplitude, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 3u, 2u, dynMask, aMin, aMax,
                                                      false);
                            GpuCurlNoiseParams p{{cfg.frequency, aMin, static_cast<float>(cfg.octaves), 0.f},
                                                 {cfg.scrollSpeed.x, cfg.scrollSpeed.y, cfg.scrollSpeed.z, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space);
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, RadialSpringForceOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.origin) || !Finite(cfg.axis) || !Finite(cfg.damping) ||
                                cfg.damping < 0.f || !Finite(cfg.axialStiffness) || cfg.axialStiffness < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "RadialSpringForceOp invalid values");
                                return;
                            }
                            float          rMin = 0.f, rMax = 0.f, kMin = 0.f, kMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.targetRadius, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 0u, 1u, dynMask, rMin, rMax,
                                                      false);
                            resolveFloatStaticAndBind(cfg.stiffness, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 1u, 2u, dynMask, kMin, kMax,
                                                      false);
                            if (rMin < 0.f || kMin < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "RadialSpringForceOp radius and stiffness must be >= 0");
                                return;
                            }
                            const Vector3         axis = SafeNormalize(cfg.axis, {0.f, 1.f, 0.f});
                            GpuRadialSpringParams p{{cfg.origin.x, cfg.origin.y, cfg.origin.z, rMin},
                                                    {axis.x, axis.y, axis.z, kMin},
                                                    {cfg.damping, cfg.axialStiffness, 0.f, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space) | (cfg.cylindrical ? GPU_OP_FLAG_CYLINDRICAL : 0u);
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SolveForcesOp>) {
                            if (!Finite(cfg.quadraticDrag) || cfg.quadraticDrag < 0.f || !Finite(cfg.angularDrag) || cfg.angularDrag < 0.f ||
                                !Finite(cfg.maxSpeed) || cfg.maxSpeed < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "SolveForcesOp invalid drag or maxSpeed");
                                return;
                            }
                            float          dMin = 0.f, dMax = 0.f;
                            const uint32_t candSlot = program.dynamicFloat4Count;
                            uint32_t       dynMask  = 0u;
                            resolveFloatStaticAndBind(cfg.linearDrag, ParticleStage::SOLVER_UPDATE, opIdx, candSlot, 3u, 2u, dynMask, dMin, dMax,
                                                      false);
                            if (dMin < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "SolveForcesOp linearDrag must be non-negative");
                                return;
                            }
                            GpuSolveForcesParams p{{dMin, cfg.angularDrag, cfg.maxSpeed, cfg.quadraticDrag}};
                            if (dynMask != 0u) {
                                gpuOp.dynamicSlot = candSlot;
                                gpuOp.flags |= (dynMask << GPU_OP_DYN_MASK_SHIFT);
                                ++program.dynamicFloat4Count;
                            }
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SizeOverLifeOp> || std::is_same_v<T, RotationOverLifeOp>) {
                            std::string err;
                            if (!IsValidParticleEnum(cfg.mode) || !ValidateFloatCurve(cfg.curve, err) || cfg.curve.keys.empty()) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, err.empty() ? "OverLife curve op invalid" : err);
                                return;
                            }
                            const auto [row, ch] = baker.BakeScalarCurve(cfg.curve);
                            GpuLutModifierParams p{row, ch, static_cast<uint32_t>(cfg.mode), 1.f};
                            if constexpr (std::is_same_v<T, SizeOverLifeOp>) {
                                if (cfg.mode == ParticleModifierMode::MULTIPLY_INITIAL || cfg.mode == ParticleModifierMode::OVERRIDE)
                                    solverResetsSize = true;
                            }
                            gpuOp.flags |= PackOpMode(static_cast<uint32_t>(cfg.mode));
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, VelocityScaleOverLifeOp>) {
                            std::string err;
                            if (!ValidateFloatCurve(cfg.curve, err) || cfg.curve.keys.empty()) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, err.empty() ? "VelocityScaleOverLifeOp curve empty" : err);
                                return;
                            }
                            const auto [row, ch] = baker.BakeScalarCurve(cfg.curve);
                            GpuLutModifierParams p{row, ch, static_cast<uint32_t>(ParticleModifierMode::MULTIPLY_INITIAL), 1.f};
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, ColorOverLifeOp>) {
                            std::string err;
                            if (!IsValidParticleEnum(cfg.mode) || !ValidateColorGradient(cfg.gradient, err) || cfg.gradient.keys.empty()) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, err.empty() ? "ColorOverLifeOp gradient invalid" : err);
                                return;
                            }
                            const uint32_t       row = baker.BakeColorGradient(cfg.gradient);
                            GpuLutModifierParams p{row, 0xfu, static_cast<uint32_t>(cfg.mode), 1.f};
                            if (cfg.mode == ParticleModifierMode::MULTIPLY_INITIAL || cfg.mode == ParticleModifierMode::OVERRIDE)
                                solverResetsColor = true;
                            gpuOp.flags |= PackOpMode(static_cast<uint32_t>(cfg.mode));
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, ColorBySpeedOp>) {
                            std::string err;
                            if (!IsValidParticleEnum(cfg.mode) || !Finite(cfg.minSpeed) || !Finite(cfg.maxSpeed) || cfg.minSpeed < 0.f ||
                                cfg.maxSpeed <= cfg.minSpeed || !ValidateColorGradient(cfg.gradient, err) || cfg.gradient.keys.empty()) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, err.empty() ? "ColorBySpeedOp invalid" : err);
                                return;
                            }
                            const uint32_t        row = baker.BakeColorGradient(cfg.gradient);
                            GpuColorBySpeedParams p{row, static_cast<uint32_t>(cfg.mode), cfg.minSpeed, 1.f / (cfg.maxSpeed - cfg.minSpeed)};
                            if (cfg.mode == ParticleModifierMode::MULTIPLY_INITIAL || cfg.mode == ParticleModifierMode::OVERRIDE)
                                solverResetsColor = true;
                            gpuOp.flags |= PackOpMode(static_cast<uint32_t>(cfg.mode));
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SubUvAnimationOp>) {
                            std::string err;
                            if (!IsValidParticleEnum(cfg.mode) || cfg.columns < 1u || cfg.columns > MAX_PARTICLE_SUB_UV_DIMENSION || cfg.rows < 1u ||
                                cfg.rows > MAX_PARTICLE_SUB_UV_DIMENSION || !Finite(cfg.fps) || cfg.fps < 0.f ||
                                !ValidateFloatCurve(cfg.frameCurve, err)) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, err.empty() ? "SubUvAnimationOp invalid" : err);
                                return;
                            }
                            if (cfg.mode == ParticleSubUvMode::CURVE && cfg.frameCurve.keys.empty()) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "SubUvAnimationOp CURVE mode requires keys");
                                return;
                            }
                            GpuSubUvParams p{{static_cast<float>(cfg.columns), static_cast<float>(cfg.rows), cfg.fps,
                                              static_cast<float>(static_cast<uint32_t>(cfg.mode))},
                                             0u,
                                             0u,
                                             0u,
                                             0u};
                            if (cfg.mode == ParticleSubUvMode::CURVE) {
                                const auto [row, ch] = baker.BakeScalarCurve(cfg.frameCurve);
                                p.lutRow             = row;
                                p.lutChannel         = ch;
                            }
                            program.subUvColumns = cfg.columns;
                            program.subUvRows    = cfg.rows;
                            gpuOp.flags |= PackOpMode(static_cast<uint32_t>(cfg.mode));
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, FlickerOverLifeOp>) {
                            if (!Finite(cfg.frequency) || cfg.frequency < 0.f || !Finite(cfg.amplitude) || cfg.amplitude < 0.f ||
                                cfg.amplitude > 1.f || !Finite(cfg.phaseJitter) || cfg.phaseJitter < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "FlickerOverLifeOp invalid values");
                                return;
                            }
                            GpuFlickerParams p{{cfg.frequency, cfg.amplitude, cfg.phaseJitter, 0.f}};
                            const uint32_t   flickerMode = (solverResetsColor ? 0u : 1u) | (solverResetsSize ? 0u : 2u);
                            gpuOp.flags |= (cfg.affectAlpha ? GPU_OP_FLAG_AFFECT_ALPHA : 0u) | (cfg.affectSize ? GPU_OP_FLAG_AFFECT_SIZE : 0u) |
                                           PackOpMode(flickerMode);
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, KillBoxConstraintOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.min) || !Finite(cfg.max) || cfg.min.x > cfg.max.x ||
                                cfg.min.y > cfg.max.y || cfg.min.z > cfg.max.z) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "KillBoxConstraintOp invalid bounds");
                                return;
                            }
                            GpuKillBoxParams p{{cfg.min.x, cfg.min.y, cfg.min.z, 0.f}, {cfg.max.x, cfg.max.y, cfg.max.z, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space) | (cfg.invert ? GPU_OP_FLAG_INVERT_VOLUME : 0u);
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, KillSphereConstraintOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.center) || !Finite(cfg.radius) || cfg.radius < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "KillSphereConstraintOp invalid center or radius");
                                return;
                            }
                            GpuKillSphereParams p{{cfg.center.x, cfg.center.y, cfg.center.z, cfg.radius}};
                            gpuOp.flags |= SpaceFlag(cfg.space) | (cfg.invert ? GPU_OP_FLAG_INVERT_VOLUME : 0u);
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, PlanarCollisionConstraintOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.planeNormal) || !Finite(cfg.planeDistance) ||
                                !Finite(cfg.bounce) || cfg.bounce < 0.f || cfg.bounce > 2.f || !Finite(cfg.friction) || cfg.friction < 0.f ||
                                cfg.friction > 1.f || !Finite(cfg.particleRadius) || cfg.particleRadius < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "PlanarCollisionConstraintOp invalid values");
                                return;
                            }
                            const Vector3            n = SafeNormalize(cfg.planeNormal, {0.f, 1.f, 0.f});
                            GpuPlanarCollisionParams p{{n.x, n.y, n.z, cfg.planeDistance}, {cfg.bounce, cfg.friction, cfg.particleRadius, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space) | (cfg.killOnCollide ? GPU_OP_FLAG_KILL_ON_COLLIDE : 0u);
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        } else if constexpr (std::is_same_v<T, SphereCollisionConstraintOp>) {
                            if (!IsValidParticleEnum(cfg.space) || !Finite(cfg.center) || !Finite(cfg.radius) || cfg.radius <= 0.f ||
                                !Finite(cfg.bounce) || cfg.bounce < 0.f || cfg.bounce > 2.f || !Finite(cfg.friction) || cfg.friction < 0.f ||
                                cfg.friction > 1.f || !Finite(cfg.particleRadius) || cfg.particleRadius < 0.f) {
                                addDiag(emIdx, ParticleStage::SOLVER_UPDATE, opIdx, "SphereCollisionConstraintOp invalid values");
                                return;
                            }
                            GpuSphereCollisionParams p{{cfg.center.x, cfg.center.y, cfg.center.z, cfg.radius},
                                                       {cfg.bounce, cfg.friction, cfg.particleRadius, 0.f}};
                            gpuOp.flags |= SpaceFlag(cfg.space) | (cfg.killOnCollide ? GPU_OP_FLAG_KILL_ON_COLLIDE : 0u) |
                                           (cfg.inside ? GPU_OP_FLAG_COLLIDE_INSIDE : 0u);
                            gpuOp.paramOffset = AppendGpuParamBlock(program.paramArena, p);
                            program.opStream.push_back(gpuOp);
                        }
                    },
                    node.payload);
            }
            program.solverOpCount = static_cast<uint32_t>(program.opStream.size()) - program.solverOpOffset;

            // ---- Stage 5: Renderers (pluggable, lowers to 16B paramBlock per renderer type) ----
            for (uint32_t rIdx = 0; rIdx < em.renderers.size(); ++rIdx) {
                const auto &node = em.renderers[rIdx];
                if (!node.enabled)
                    continue;
                std::visit(
                    [&](const auto &r) {
                        using T = std::decay_t<decltype(r)>;
                        if constexpr (std::is_same_v<T, SpriteRendererConfig>) {
                            if (!IsValidParticleEnum(r.alignment) || !IsValidParticleEnum(r.blend) || !Finite(r.pivotOffset) ||
                                !Finite(r.facingAxis) || !Finite(r.velocityStretch) || r.velocityStretch < 0.f || r.velocityStretch > 10.f ||
                                !Finite(r.stretchMinLength) || r.stretchMinLength < 0.f || !Finite(r.stretchMaxLength) || r.stretchMaxLength < 0.f ||
                                (r.stretchMaxLength > 0.f && r.stretchMinLength > r.stretchMaxLength) || !Finite(r.emissiveScale) ||
                                r.emissiveScale < 0.f || !Finite(r.softFadeDistance) || (r.softParticles && r.softFadeDistance <= 0.f)) {
                                addDiag(emIdx, ParticleStage::RENDER, rIdx, "SpriteRendererConfig is invalid");
                                return;
                            }
                            CompiledRenderer cr;
                            cr.name    = node.name;
                            cr.type    = ParticleRendererType::SPRITE;
                            cr.blend   = r.blend;
                            cr.texture = r.texture;
                            const Vector3         axis = SafeNormalize(r.facingAxis, {0.f, 1.f, 0.f});
                            GpuSpriteRenderParams gp;
                            gp.pivotStretch  = {r.pivotOffset.x, r.pivotOffset.y, r.velocityStretch,
                                                static_cast<float>(static_cast<uint32_t>(r.alignment))};
                            gp.stretchLimits = {r.stretchMinLength, r.stretchMaxLength, r.emissiveScale,
                                                r.softParticles ? (1.f / r.softFadeDistance) : 0.f};
                            gp.facingAxis    = {axis.x, axis.y, axis.z, 0.f};
                            AppendGpuParamBlock(cr.paramBlock, gp);
                            cr.variantKey = ComputeRendererVariantKey(cr);
                            program.renderers.push_back(std::move(cr));
                        } else if constexpr (std::is_same_v<T, RibbonRendererConfig>) {
                            if (!IsValidParticleEnum(r.blend) || !IsValidParticleEnum(r.uvMode) || !Finite(r.width) || r.width <= 0.f ||
                                r.tessellation == 0u || r.tessellation > 32u || !Finite(r.uvTileLength) || r.uvTileLength <= 0.f ||
                                !Finite(r.uvScrollSpeed) || !Finite(r.widthTaper) || r.widthTaper < 0.f || !Finite(r.alphaTaper) ||
                                r.alphaTaper < 0.f || !Finite(r.minSegmentDistance) || r.minSegmentDistance < 0.f || !Finite(r.emissiveScale) ||
                                r.emissiveScale < 0.f) {
                                addDiag(emIdx, ParticleStage::RENDER, rIdx, "RibbonRendererConfig parameters are invalid");
                                return;
                            }
                            CompiledRenderer cr;
                            cr.name    = node.name;
                            cr.type    = ParticleRendererType::RIBBON;
                            cr.blend   = r.blend;
                            cr.texture = r.texture;
                            GpuRibbonRenderParams gp;
                            gp.widthTessFace  = {r.width, static_cast<float>(r.tessellation), r.faceCamera ? 1.f : 0.f,
                                                 static_cast<float>(static_cast<uint32_t>(r.uvMode))};
                            gp.uvAndTaper     = {r.uvTileLength, r.uvScrollSpeed, r.widthTaper, r.alphaTaper};
                            gp.motionEmissive = {r.minSegmentDistance, r.emissiveScale, 0.f, 0.f};
                            AppendGpuParamBlock(cr.paramBlock, gp);
                            cr.variantKey = ComputeRendererVariantKey(cr);
                            program.renderers.push_back(std::move(cr));
                        } else if constexpr (std::is_same_v<T, MeshRendererConfig>) {
                            if (!IsValidParticleEnum(r.primitive) || !IsValidParticleEnum(r.blend) || !Finite(r.meshScale) || r.meshScale.x <= 0.f ||
                                r.meshScale.y <= 0.f || r.meshScale.z <= 0.f || !Finite(r.emissiveScale) || r.emissiveScale < 0.f) {
                                addDiag(emIdx, ParticleStage::RENDER, rIdx, "MeshRendererConfig parameters are invalid");
                                return;
                            }
                            CompiledRenderer cr;
                            cr.name    = node.name;
                            cr.type    = ParticleRendererType::MESH;
                            cr.blend   = r.blend;
                            cr.texture = r.texture;
                            cr.mesh    = r.mesh;
                            GpuMeshRenderParams gp;
                            gp.scaleEmissive = {r.meshScale.x, r.meshScale.y, r.meshScale.z, r.emissiveScale};
                            gp.flags         = {static_cast<float>(static_cast<uint32_t>(r.primitive)), r.velocityAlign ? 1.f : 0.f,
                                                r.doubleSided ? 1.f : 0.f, 0.f};
                            AppendGpuParamBlock(cr.paramBlock, gp);
                            cr.variantKey = ComputeRendererVariantKey(cr);
                            program.renderers.push_back(std::move(cr));
                        }
                    },
                    node.payload);
            }

            if (result.diagnostics.size() != diagCountBefore)
                continue;

            program.estimatedGpuBytes =
                static_cast<uint64_t>(program.capacity) * (sizeof(ParticleState) + sizeof(uint32_t) * 3u) + sizeof(GpuEmitterCounterBlock) +
                static_cast<uint64_t>(program.opStream.size()) * sizeof(GpuStageOp) +
                static_cast<uint64_t>(program.paramArena.size()) * sizeof(Vector4) +
                static_cast<uint64_t>(program.lutAtlas.texels.size()) * sizeof(Vector4);

            std::string valErr;
            if (!ValidateCompiledEmitter(program, valErr)) {
                addDiag(emIdx, ParticleStage::EMITTER_INIT, 0u, std::move(valErr));
                continue;
            }
            program.hash = HashCompiledEmitter(program);
            result.system.emitters.push_back(std::move(program));
        }

        // Resolve and DAG-validate sub-emitter links once all emitter names are known.
        if (result.diagnostics.empty() && result.system.emitters.size() == desc.emitters.size()) {
            std::unordered_map<std::string_view, uint32_t> nameToIndex;
            nameToIndex.reserve(desc.emitters.size());
            for (uint32_t i = 0; i < desc.emitters.size(); ++i)
                nameToIndex.emplace(desc.emitters[i].name.GetStr(), i);

            for (uint32_t emIdx = 0; emIdx < desc.emitters.size(); ++emIdx) {
                const auto &rules = desc.emitters[emIdx].subEmitters;
                if (rules.size() > MAX_PARTICLE_SUB_EMITTERS) {
                    addDiag(emIdx, ParticleStage::EMITTER_UPDATE, 0u, "Emitter exceeds maximum sub-emitter count");
                    continue;
                }
                auto &prog = result.system.emitters[emIdx];
                for (uint32_t rIdx = 0; rIdx < rules.size(); ++rIdx) {
                    const auto &rule = rules[rIdx];
                    const auto  it   = nameToIndex.find(rule.targetEmitter.GetStr());
                    if (it == nameToIndex.end()) {
                        addDiag(emIdx, ParticleStage::EMITTER_UPDATE, rIdx,
                                "Sub-emitter target not found: " + std::string(rule.targetEmitter.GetStr()));
                        continue;
                    }
                    if (it->second == emIdx) {
                        addDiag(emIdx, ParticleStage::EMITTER_UPDATE, rIdx, "Sub-emitter cannot target itself");
                        continue;
                    }
                    if (!IsValidParticleEnum(rule.trigger) || rule.spawnCount == 0u || rule.spawnCount > MAX_PARTICLE_CAPACITY ||
                        !Finite(rule.probability) || rule.probability < 0.f || rule.probability > 1.f || !Finite(rule.inheritVelocity) ||
                        !Finite(rule.inheritSizeScale) || rule.inheritSizeScale < 0.f) {
                        addDiag(emIdx, ParticleStage::EMITTER_UPDATE, rIdx, "Sub-emitter rule has invalid values");
                        continue;
                    }
                    CompiledSubEmitterRule cr;
                    cr.targetEmitterIndex = it->second;
                    cr.trigger            = rule.trigger;
                    cr.spawnCount         = rule.spawnCount;
                    cr.probability        = rule.probability;
                    cr.inheritVelocity    = rule.inheritVelocity;
                    cr.inheritColor       = rule.inheritColor;
                    cr.inheritSizeScale   = rule.inheritSizeScale;
                    prog.eventTriggerMask |= (1u << static_cast<uint32_t>(rule.trigger));
                    prog.subEmitters.push_back(cr);
                }
                if (!prog.subEmitters.empty()) {
                    prog.estimatedGpuBytes += static_cast<uint64_t>(MAX_PARTICLE_EVENTS_PER_FRAME) * sizeof(GpuParticleEvent);
                    prog.hash = HashCompiledEmitter(prog);
                }
            }

            if (result.diagnostics.empty()) {
                std::string sysErr;
                if (!ValidateCompiledSystem(result.system, sysErr))
                    addDiag(0u, ParticleStage::EMITTER_INIT, 0u, std::move(sysErr));
            }
        }

        result.succeeded = result.diagnostics.empty() && !result.system.emitters.empty();
        if (result.succeeded) {
            result.system.hash = HashCompiledSystem(result.system);
        } else {
            result.system = {};
        }
        return result;
    }

} // namespace sky::particle
