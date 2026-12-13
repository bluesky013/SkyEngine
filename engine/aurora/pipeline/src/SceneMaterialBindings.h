//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/renderer/IRenderFeature.h>
#include <unordered_map>

namespace sky::aurora {
    class PassResourceBindings;
    // Per-feature cache of immutable material-set reflection slices keyed by (shader pointer, parameter generation).
    class SceneMaterialReflectionCache {
    public:
        const ShaderReflection *FindOrBuild(const Shader &shader);
        void                    Clear() noexcept
        {
            entries.clear();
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
        static constexpr size_t                           kMaxEntries = 256;
        std::unordered_map<Key, ShaderReflection, KeyHash> entries;
    };

    std::variant<FrameError, ShaderReflection>       SceneMaterialSchema(const Shader &, const RenderMaterialParameters &);
    std::variant<FrameError, const ShaderReflection *>
                         SceneMaterialSchemaRef(const Shader &, const RenderMaterialParameters &, SceneMaterialReflectionCache &);
    FrameOperationResult BindSceneMaterial(FrameGraphBuildContext &, const RenderMaterialParameters &, PassResourceBindings &);
} // namespace sky::aurora
