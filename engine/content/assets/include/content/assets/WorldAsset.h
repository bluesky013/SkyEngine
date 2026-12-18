#pragma once

#include <framework/asset/Asset.h>
#include <framework/serialization/Any.h>
#include <framework/world/World.h>
#include <framework/world/WorldStreaming.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sky {
    class SerializationContext;
    void RegisterWorldAssets(SerializationContext *context);

    struct WorldCookComponent {
        Uuid componentType;
        Any  persistentData;
    };

    struct WorldComponentField {
        std::string          name;
        std::vector<uint8_t> value;
    };

    inline constexpr std::string_view WORLD_COMPONENT_FIELD_CODEC = "sky-world-value-v1";

    // Missing fields retain the registered default; decoding never constructs a runtime component.
    bool EncodeWorldComponentField(const WorldCookComponent &, std::string_view member, std::vector<uint8_t> &out, std::string &error);
    bool DecodeWorldComponentFields(
        const Uuid &componentType, const Uuid &dataType, std::span<const WorldComponentField> fields, WorldCookComponent &out, std::string &error);

    struct WorldCookActor {
        Uuid                            uuid;
        std::string                     name;
        std::vector<WorldCookComponent> components;
    };

    struct WorldCookSubSystem {
        std::string name;
        bool        enabled = true;
        Any         config;
    };

    // Strict metadata-only admission requires a validator and a zero-reference collector, including disabled configs.
    ProductStatus ValidateWorldConfig(const WorldCookSubSystem &);
    bool          EncodeWorldConfigField(const WorldCookSubSystem &, std::string_view member, std::vector<uint8_t> &out, std::string &error);
    bool          DecodeWorldConfigFields(const std::string                   &name,
                                          const Uuid                          &dataType,
                                          bool                                 enabled,
                                          std::span<const WorldComponentField> fields,
                                          WorldCookSubSystem                  &out,
                                          std::string                         &error);

    // Owned process-local values; callers provide explicit product references without runtime components.
    struct WorldCookCell {
        Uuid                        id;
        WorldCellDesc               desc;
        std::vector<WorldCookActor> actors;
    };

    struct WorldCookInput {
        std::vector<WorldCookActor>          actors;
        std::vector<WorldCookCell>           cells;
        std::vector<WorldCookSubSystem>      subSystems;
        std::vector<ComponentAssetReference> roots;
    };

    struct WorldComponentAsset {
        Uuid                 componentType;
        Uuid                 dataType;
        std::vector<uint8_t> payload;
    };

    struct WorldActorAsset {
        Uuid                             uuid;
        std::string                      name;
        std::vector<WorldComponentAsset> components;
    };

    struct WorldCellAsset {
        Uuid                         id;
        WorldCellDesc                desc;
        std::vector<WorldActorAsset> actors;
    };

    struct WorldSubSystemAsset {
        std::string          name;
        bool                 enabled = true;
        Uuid                 configType;
        std::vector<uint8_t> payload;
    };

    // Payloads contain bounded typed values, independent of live component/config ownership.
    struct WorldAssetData {
        static constexpr uint32_t CURRENT_VERSION = 2;
        static constexpr uint32_t MAX_BYTES       = 64 * 1024 * 1024;
        static constexpr uint32_t MAX_ACTORS      = 65536;
        static constexpr uint32_t MAX_COMPONENTS  = 1024;
        static constexpr uint32_t MAX_SUBSYSTEMS  = 256;
        static constexpr uint32_t MAX_ROOTS       = 65536;
        static constexpr uint32_t MAX_ELEMENTS    = 1048576;
        static constexpr uint32_t MAX_STRING      = 1048576;
        static constexpr uint32_t MAX_DEPTH       = 32;

        std::vector<WorldActorAsset>         actors;
        std::vector<WorldCellAsset>          cells;
        std::vector<WorldSubSystemAsset>     subSystems;
        std::vector<ComponentAssetReference> roots;

        bool Validate(std::string &error) const;
        void Save(BinaryOutputArchive &archive) const;
        void Load(BinaryInputArchive &archive);
        bool IsLoadValid() const
        {
            return loadError.empty();
        }
        const std::string &GetLoadError() const
        {
            return loadError;
        }

    private:
        std::string loadError;
    };

    bool CookWorldJson(IStreamArchive &source, WorldAssetData &out, std::string &error);
    bool CookWorldData(const WorldCookInput &source, WorldAssetData &out, std::string &error);
    bool DecodeWorldData(const WorldAssetData &source, WorldCookInput &out, std::string &error);
    bool CaptureWorldAsset(const World &world, WorldAssetData &out, std::string &error);
    bool CaptureWorldAsset(const World &world, std::span<const Uuid> actorIds, WorldAssetData &out, std::string &error);
    // Publishes only a validated candidate; subsystems attach before actor component hooks.
    bool InstantiateWorldAsset(const WorldAssetData &data, WorldPtr &out, std::string &error);

    template <>
    struct AssetTraits<World> {
        using DataType                                   = WorldAssetData;
        static constexpr std::string_view ASSET_TYPE     = "World";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
        static ProductStatus ValidateTransient(const DataType &data, std::span<const uint8_t> bulk, std::vector<AssetProductReference> &references);
    };
} // namespace sky
