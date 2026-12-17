#include <particle/builder/ParticleEffectBuilder.h>

#include <core/hash/Fnv1a.h>
#include <framework/asset/AssetBuilder.h>
#include <framework/asset/AssetBuilderManager.h>
#include <particle/ParticleCompiler.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/assets/ParticleReflectJson.h>

#include <algorithm>
#include <string_view>

namespace sky::particle {
    class ParticleEffectBuilder final : public AssetBuilder {
    public:
        const std::vector<std::string> &GetExtensions() const override
        {
            static const std::vector<std::string> extensions{".particle"};
            return extensions;
        }
        std::string_view QueryType(const std::string &) const override
        {
            return AssetTraits<ParticleEffectAsset>::ASSET_TYPE;
        }
        void Request(const AssetBuildRequest &request, AssetBuildResult &result) override
        {
            std::string text;
            if (!request.file || !request.file->ReadString(text)) {
                result.error = "Particle source cannot be read";
                return;
            }
            ParticleSystemDesc desc;
            std::string        error;
            if (!ParseParticleSystemJson(text, desc, error)) {
                result.error = std::move(error);
                return;
            }
            const auto compiled = CompileParticleSystem(desc);
            if (!compiled.succeeded) {
                result.error = compiled.diagnostics.empty() ? "Particle compilation failed" : compiled.diagnostics.front().message;
                return;
            }
            const auto asset = CreateProduct<ParticleEffectAsset>(request, result);
            if (!asset)
                return;
            asset->Data().sourceHash = Fnv1a64(text);
            asset->Data().system     = compiled.system;
            asset->Data().valid      = true;

            std::vector<Uuid> deps;
            const auto        addDep = [&](const Uuid &id) {
                if (id && std::find(deps.begin(), deps.end(), id) == deps.end())
                    deps.push_back(id);
            };
            for (const auto &emitter : compiled.system.emitters) {
                for (const auto &renderer : emitter.renderers) {
                    addDep(renderer.texture);
                    addDep(renderer.mesh);
                    addDep(renderer.material);
                }
            }
            for (const auto &dep : deps)
                AddAssetDependency(asset, request, dep);
            FinishProduct(asset, request, result);
        }
    };

    void RegisterParticleBuilder()
    {
        AssetBuilderManager::Get()->RegisterBuilder(new ParticleEffectBuilder());
    }
} // namespace sky::particle
