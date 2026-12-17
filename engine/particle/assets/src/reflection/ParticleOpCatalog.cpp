#include <particle/assets/ParticleReflection.h>

#include <string_view>

namespace sky::particle {

    const ParticleOpCatalogEntry *ParticleOpCatalog::FindOpByCode(ParticleOpCode code) const noexcept
    {
        for (const auto &entry : ops) {
            if (entry.code == code)
                return &entry;
        }
        return nullptr;
    }

    const ParticleOpCatalogEntry *ParticleOpCatalog::FindOpByTypeId(const Uuid &typeId) const noexcept
    {
        for (const auto &entry : ops) {
            if (entry.typeId == typeId)
                return &entry;
        }
        return nullptr;
    }

    const ParticleOpCatalogEntry *ParticleOpCatalog::FindOpByTypeName(std::string_view typeName) const noexcept
    {
        auto *ctx = SerializationContext::Get();
        if (!ctx)
            return nullptr;
        const auto *node = ctx->FindType(typeName);
        if (!node || !node->info)
            return nullptr;
        return FindOpByTypeId(node->info->registeredId);
    }

    const ParticleRendererCatalogEntry *ParticleOpCatalog::FindRendererByType(ParticleRendererType type) const noexcept
    {
        for (const auto &entry : renderers) {
            if (entry.type == type)
                return &entry;
        }
        return nullptr;
    }

    const ParticleRendererCatalogEntry *ParticleOpCatalog::FindRendererByTypeId(const Uuid &typeId) const noexcept
    {
        for (const auto &entry : renderers) {
            if (entry.typeId == typeId)
                return &entry;
        }
        return nullptr;
    }

    const ParticleRendererCatalogEntry *ParticleOpCatalog::FindRendererByTypeName(std::string_view typeName) const noexcept
    {
        auto *ctx = SerializationContext::Get();
        if (!ctx)
            return nullptr;
        const auto *node = ctx->FindType(typeName);
        if (!node || !node->info)
            return nullptr;
        return FindRendererByTypeId(node->info->registeredId);
    }

    void ParticleOpCatalog::Clear()
    {
        ops.clear();
        renderers.clear();
    }

    std::string_view ReflectedEnumToString(const TypeInfoRT *enumInfo, uint64_t rawValue) noexcept
    {
        const auto *node = GetTypeNode(enumInfo);
        if (!node)
            return {};
        const auto it = node->enums.find(rawValue);
        return it == node->enums.end() ? std::string_view{} : it->second;
    }

    bool ReflectedStringToEnum(const TypeInfoRT *enumInfo, std::string_view label, uint64_t &outRaw) noexcept
    {
        const auto *node = GetTypeNode(enumInfo);
        if (!node)
            return false;
        for (const auto &[raw, name] : node->enums) {
            if (name == label) {
                if (node->enumRange && (raw < node->enumRange->first || raw >= node->enumRange->end))
                    return false;
                outRaw = raw;
                return true;
            }
        }
        return false;
    }

} // namespace sky::particle
