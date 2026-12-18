#include <animation/assets/GraphAsset.h>

#include <animation/assets/AnimationComponentData.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::animation {

    namespace {
        constexpr uint32_t kGraphProductMagic = 0x33524741u; // "AGR3"
        constexpr uint32_t kMaxGraphJsonBytes = 8u * 1024u * 1024u;

        class GraphHandler final : public AssetHandler<GraphAsset> {
        public:
            bool SaveChecked(OStreamArchive &archive, const std::shared_ptr<AssetBase> &assetBase) override
            {
                if (!assetBase || assetBase->GetType() != Name(AssetTraits<GraphAsset>::ASSET_TYPE.data())) {
                    return false;
                }
                const auto  typed = std::static_pointer_cast<Asset<GraphAsset>>(assetBase);
                CookedGraph verified;
                const auto  val = CompileGraphDefinition(typed->Data().graph.definition, verified);
                if (!val) {
                    return false;
                }
                if (verified.topologicalNodes != typed->Data().graph.topologicalNodes ||
                    verified.dependencies != typed->Data().graph.dependencies) {
                    return false;
                }
                return AssetHandler<GraphAsset>::SaveChecked(archive, assetBase);
            }
        };
    } // namespace

    void GraphAssetData::Save(BinaryOutputArchive &archive) const
    {
        GraphSource src;
        src.definition = graph.definition;
        std::string json;
        if (!WriteGraphSource(src, json, false)) {
            json.clear();
        }

        archive.SaveValue(kGraphProductMagic);
        archive.SaveValue(GRAPH_VERSION);
        archive.SaveValue(static_cast<uint32_t>(json.size()));
        if (!json.empty()) {
            archive.SaveValue(json.data(), static_cast<uint32_t>(json.size()));
        }
        archive.SaveValue(static_cast<uint32_t>(graph.topologicalNodes.size()));
        for (const uint32_t idx : graph.topologicalNodes) {
            archive.SaveValue(idx);
        }
        archive.SaveValue(static_cast<uint32_t>(graph.dependencies.size()));
        for (const auto &dep : graph.dependencies) {
            archive.SaveValue(dep.ToString());
        }
    }

    void GraphAssetData::Load(BinaryInputArchive &archive)
    {
        clear();
        uint32_t magic = 0;
        uint32_t ver   = 0;
        archive.LoadValue(magic);
        archive.LoadValue(ver);
        if (!archive.IsValid() || magic != kGraphProductMagic || ver != GRAPH_VERSION) {
            validation.diagnostics.push_back(
                {AnimationError::UnsupportedVersion, "unsupported AnimationGraph product version; recook source"});
            return;
        }
        uint32_t jsonSize = 0;
        archive.LoadValue(jsonSize);
        if (!archive.IsValid() || jsonSize == 0 || jsonSize > kMaxGraphJsonBytes) {
            validation.diagnostics.push_back({AnimationError::InvalidAsset, "invalid graph JSON payload size"});
            return;
        }
        std::string json(jsonSize, '\0');
        archive.LoadValue(json.data(), jsonSize);

        uint32_t topoCount = 0;
        archive.LoadValue(topoCount);
        if (!archive.IsValid() || topoCount > 4096u) {
            validation.diagnostics.push_back({AnimationError::InvalidAsset, "invalid graph topological node count"});
            return;
        }
        std::vector<uint32_t> savedTopo(topoCount);
        for (uint32_t &idx : savedTopo) {
            archive.LoadValue(idx);
        }

        uint32_t depCount = 0;
        archive.LoadValue(depCount);
        if (!archive.IsValid() || depCount > 4096u) {
            validation.diagnostics.push_back({AnimationError::InvalidAsset, "invalid graph dependency count"});
            return;
        }
        std::vector<Uuid> savedDeps(depCount);
        for (auto &dep : savedDeps) {
            uint32_t len = 0;
            archive.LoadValue(len);
            if (!archive.IsValid() || len == 0 || len > 64u) {
                validation.diagnostics.push_back({AnimationError::InvalidAsset, "invalid graph dependency UUID"});
                return;
            }
            std::string str(len, '\0');
            archive.LoadValue(str.data(), len);
            dep = Uuid::CreateFromString(str);
        }
        if (!archive.IsValid()) {
            validation.diagnostics.push_back({AnimationError::InvalidAsset, "truncated AnimationGraph binary product"});
            return;
        }

        GraphSource parsed;
        if (auto parseVal = ParseGraphSource(json, parsed); !parseVal) {
            validation = std::move(parseVal);
            return;
        }
        CookedGraph compiled;
        if (auto compVal = CompileGraphDefinition(parsed.definition, compiled); !compVal) {
            validation = std::move(compVal);
            return;
        }
        if (compiled.topologicalNodes != savedTopo || compiled.dependencies != savedDeps) {
            validation.diagnostics.push_back({AnimationError::InvalidAsset, "cooked graph integrity check mismatch"});
            return;
        }
        graph = std::move(compiled);
    }

    void RegisterGraphAssets(SerializationContext *context)
    {
        RegisterAnimationComponentData(context);
        context->Register<GraphAssetData>("GraphAssetData")
            .BinLoad<&GraphAssetData::Load>()
            .BinSave<&GraphAssetData::Save>();
        AssetManager::Get()->RegisterAssetHandler(AssetTraits<GraphAsset>::ASSET_TYPE, new GraphHandler());
    }

} // namespace sky::animation
