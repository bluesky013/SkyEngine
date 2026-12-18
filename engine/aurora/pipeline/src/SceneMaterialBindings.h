//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/renderer/IRenderFeature.h>
#include <unordered_map>

namespace sky::aurora {
    class PassResourceBindings;
    // Per-feature cache of immutable material-set reflection slices keyed by (shader, generation) per device epoch.
    class SceneMaterialReflectionCache {
    public:
        const ShaderReflection *FindOrBuild(const ShaderPtr &shader, uint64_t deviceEpoch);
        void                    Clear() noexcept
        {
            entries.clear();
            owner = nullptr;
            epoch = 0;
        }

    private:
        struct Key {
            const Shader *shader     = nullptr;
            uint64_t      generation = 0;
            bool          operator==(const Key &) const noexcept = default;
        };
        struct KeyHash {
            size_t operator()(const Key &key) const noexcept
            {
                const size_t ptrHash = std::hash<const Shader *>{}(key.shader);
                return ptrHash ^ static_cast<size_t>(key.generation * 0x9e3779b97f4a7c15ull + (ptrHash << 6) + (ptrHash >> 2));
            }
        };
        struct Entry {
            ShaderPtr        shader;
            ShaderReflection reflection;
        };
        static constexpr size_t                    kMaxEntries = 256;
        const Device                              *owner       = nullptr;
        uint64_t                                   epoch       = 0;
        std::unordered_map<Key, Entry, KeyHash>    entries;
    };

    std::variant<FrameError, ShaderReflection>       SceneMaterialSchema(const Shader &, const RenderMaterialParameters &);
    std::variant<FrameError, const ShaderReflection *>
                         SceneMaterialSchemaRef(const ShaderPtr &, const RenderMaterialParameters &, SceneMaterialReflectionCache &, uint64_t deviceEpoch);
    FrameOperationResult BindSceneMaterial(FrameGraphBuildContext &, const RenderMaterialParameters &, PassResourceBindings &);
} // namespace sky::aurora
