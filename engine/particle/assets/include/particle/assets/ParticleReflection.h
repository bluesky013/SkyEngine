#pragma once

#include <core/environment/Singleton.h>
#include <core/util/Uuid.h>
#include <framework/serialization/SerializationContext.h>
#include <particle/ParticleSystemDesc.h>

#include <span>
#include <string_view>
#include <vector>

namespace sky::particle {

    // Particle-specific TypeNode::properties keys (zero parallel string schema tables).
    enum class ParticleMetaKey : uint32_t {
        STAGE         = 0x50415201u,
        OP_CODE       = 0x50415202u,
        RENDERER_TYPE = 0x50415203u,
        GPU_SUPPORTED = 0x50415204u,
        END
    };

    struct ParticleOpCatalogEntry {
        ParticleOpCode     code         = ParticleOpCode::END;
        ParticleStage      stage        = ParticleStage::END;
        Uuid               typeId;
        bool               gpuSupported = true;
        ParticleOpPayload  (*makeDefault)()                        = nullptr;
        void              *(*extractMut)(ParticleOpPayload &)      = nullptr;
        const void        *(*extractConst)(const ParticleOpPayload &) = nullptr;
    };

    struct ParticleRendererCatalogEntry {
        ParticleRendererType     type = ParticleRendererType::END;
        Uuid                     typeId;
        ParticleRendererPayload  (*makeDefault)()                              = nullptr;
        void                    *(*extractMut)(ParticleRendererPayload &)      = nullptr;
        const void              *(*extractConst)(const ParticleRendererPayload &) = nullptr;
    };

    // Thin cross-DLL bridge between ParticleOpCode/ParticleRendererType and SerializationContext TypeNodes.
    class ParticleOpCatalog : public Singleton<ParticleOpCatalog> {
        friend class Singleton<ParticleOpCatalog>;

    public:
        template <typename TOp>
        void BindOp(SerializationContext *ctx, ParticleOpCode code, ParticleStage stage, bool gpuSupported)
        {
            const Uuid typeId = TypeInfo<TOp>::RegisteredId();
            if (auto *node = ctx ? ctx->FindTypeById(typeId) : nullptr) {
                node->properties[static_cast<uint32_t>(ParticleMetaKey::STAGE)]         = Any(stage);
                node->properties[static_cast<uint32_t>(ParticleMetaKey::OP_CODE)]       = Any(code);
                node->properties[static_cast<uint32_t>(ParticleMetaKey::GPU_SUPPORTED)] = Any(gpuSupported);
            }
            ParticleOpCatalogEntry entry;
            entry.code         = code;
            entry.stage        = stage;
            entry.typeId       = typeId;
            entry.gpuSupported = gpuSupported;
            entry.makeDefault  = []() -> ParticleOpPayload { return TOp{}; };
            entry.extractMut   = [](ParticleOpPayload &p) -> void * { return std::get_if<TOp>(&p); };
            entry.extractConst = [](const ParticleOpPayload &p) -> const void * { return std::get_if<TOp>(&p); };
            ops.push_back(entry);
        }

        template <typename TRenderer>
        void BindRenderer(SerializationContext *ctx, ParticleRendererType type)
        {
            const Uuid typeId = TypeInfo<TRenderer>::RegisteredId();
            if (auto *node = ctx ? ctx->FindTypeById(typeId) : nullptr) {
                node->properties[static_cast<uint32_t>(ParticleMetaKey::STAGE)]         = Any(ParticleStage::RENDER);
                node->properties[static_cast<uint32_t>(ParticleMetaKey::RENDERER_TYPE)] = Any(type);
            }
            ParticleRendererCatalogEntry entry;
            entry.type         = type;
            entry.typeId       = typeId;
            entry.makeDefault  = []() -> ParticleRendererPayload { return TRenderer{}; };
            entry.extractMut   = [](ParticleRendererPayload &p) -> void * { return std::get_if<TRenderer>(&p); };
            entry.extractConst = [](const ParticleRendererPayload &p) -> const void * { return std::get_if<TRenderer>(&p); };
            renderers.push_back(entry);
        }

        const ParticleOpCatalogEntry       *FindOpByCode(ParticleOpCode code) const noexcept;
        const ParticleOpCatalogEntry       *FindOpByTypeId(const Uuid &typeId) const noexcept;
        const ParticleOpCatalogEntry       *FindOpByTypeName(std::string_view typeName) const noexcept;
        const ParticleRendererCatalogEntry *FindRendererByType(ParticleRendererType type) const noexcept;
        const ParticleRendererCatalogEntry *FindRendererByTypeId(const Uuid &typeId) const noexcept;
        const ParticleRendererCatalogEntry *FindRendererByTypeName(std::string_view typeName) const noexcept;

        std::span<const ParticleOpCatalogEntry>       AllOps() const noexcept { return ops; }
        std::span<const ParticleRendererCatalogEntry> AllRenderers() const noexcept { return renderers; }

        void Clear();

    private:
        ParticleOpCatalog() = default;

        std::vector<ParticleOpCatalogEntry>       ops;
        std::vector<ParticleRendererCatalogEntry> renderers;
    };

    // Sole reflection registration owner for all Particle core/authoring/state/telemetry types.
    bool RegisterParticleReflection(SerializationContext *context);

    // Reflection-derived enum label helpers (zero hand-coded enum string tables).
    std::string_view ReflectedEnumToString(const TypeInfoRT *enumInfo, uint64_t rawValue) noexcept;
    bool             ReflectedStringToEnum(const TypeInfoRT *enumInfo, std::string_view label, uint64_t &outRaw) noexcept;

    template <typename E>
    std::string_view ParticleEnumToString(E value) noexcept
    {
        return ReflectedEnumToString(TypeInfo<E>::RtInfo(), static_cast<uint64_t>(value));
    }

    template <typename E>
    bool ParticleStringToEnum(std::string_view label, E &out) noexcept
    {
        uint64_t raw = 0u;
        if (!ReflectedStringToEnum(TypeInfo<E>::RtInfo(), label, raw) || raw >= static_cast<uint64_t>(E::END))
            return false;
        out = static_cast<E>(raw);
        return true;
    }

} // namespace sky::particle
