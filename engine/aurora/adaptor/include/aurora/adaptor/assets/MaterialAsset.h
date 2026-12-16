//
// Versioned material values use declaration keys; legacy aliases are resolved on import.
//

#pragma once

#include <aurora/resource/Material.h>
#include <aurora/resource/MaterialSchema.h>
#include <aurora/shader/ShaderRef.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/util/Uuid.h>
#include <framework/asset/Asset.h>
#include <framework/serialization/BinaryArchive.h>

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace sky::aurora {

    namespace detail {

        inline void SaveStencilState(BinaryOutputArchive &ar, const StencilState &s)
        {
            ar.SaveEnumU32(s.failOp);
            ar.SaveEnumU32(s.passOp);
            ar.SaveEnumU32(s.depthFailOp);
            ar.SaveEnumU32(s.compareOp);
            ar.SaveValue(s.compareMask);
            ar.SaveValue(s.writeMask);
            ar.SaveValue(s.reference);
        }

        inline void LoadStencilState(BinaryInputArchive &ar, StencilState &s)
        {
            StencilState loaded{};
            ar.LoadEnumU32(loaded.failOp);
            ar.LoadEnumU32(loaded.passOp);
            ar.LoadEnumU32(loaded.depthFailOp);
            ar.LoadEnumU32(loaded.compareOp);
            ar.LoadValue(loaded.compareMask);
            ar.LoadValue(loaded.writeMask);
            ar.LoadValue(loaded.reference);
            if (ar.IsValid())
                s = loaded;
        }

        inline void SaveBlendState(BinaryOutputArchive &ar, const BlendState &s)
        {
            ar.SaveValue(s.blendEn);
            ar.SaveValue(s.writeMask);
            ar.SaveEnumU32(s.srcColor);
            ar.SaveEnumU32(s.dstColor);
            ar.SaveEnumU32(s.srcAlpha);
            ar.SaveEnumU32(s.dstAlpha);
            ar.SaveEnumU32(s.colorBlendOp);
            ar.SaveEnumU32(s.alphaBlendOp);
        }

        inline void LoadBlendState(BinaryInputArchive &ar, BlendState &s)
        {
            BlendState loaded{};
            ar.LoadValue(loaded.blendEn);
            ar.LoadValue(loaded.writeMask);
            ar.LoadEnumU32(loaded.srcColor);
            ar.LoadEnumU32(loaded.dstColor);
            ar.LoadEnumU32(loaded.srcAlpha);
            ar.LoadEnumU32(loaded.dstAlpha);
            ar.LoadEnumU32(loaded.colorBlendOp);
            ar.LoadEnumU32(loaded.alphaBlendOp);
            if (ar.IsValid())
                s = loaded;
        }

        inline void SaveRenderState(BinaryOutputArchive &ar, const MaterialRenderState &rs)
        {
            // Field-wise: structs carry padding / bools and must not be raw-copied.
            ar.SaveValue(rs.depthStencil.depthTest);
            ar.SaveValue(rs.depthStencil.depthWrite);
            ar.SaveValue(rs.depthStencil.stencilTest);
            ar.SaveValue(rs.depthStencil.rsv);
            ar.SaveEnumU32(rs.depthStencil.compareOp);
            ar.SaveValue(rs.depthStencil.minDepth);
            ar.SaveValue(rs.depthStencil.maxDepth);
            SaveStencilState(ar, rs.depthStencil.front);
            SaveStencilState(ar, rs.depthStencil.back);

            // RasterState
            ar.SaveValue(rs.rasterState.depthClampEnable);
            ar.SaveValue(rs.rasterState.rasterizerDiscardEnable);
            ar.SaveValue(rs.rasterState.depthBiasEnable);
            ar.SaveValue(rs.rasterState.depthClipEnable);
            ar.SaveValue(rs.rasterState.depthBiasConstantFactor);
            ar.SaveValue(rs.rasterState.depthBiasClamp);
            ar.SaveValue(rs.rasterState.depthBiasSlopeFactor);
            ar.SaveValue(rs.rasterState.lineWidth);
            ar.SaveValue(rs.rasterState.cullMode);
            ar.SaveEnumU32(rs.rasterState.frontFace);
            ar.SaveEnumU32(rs.rasterState.polygonMode);

            // Blend states (per color target)
            ar.SaveValue(static_cast<uint32_t>(rs.blendStates.size()));
            for (const auto &blend : rs.blendStates) {
                SaveBlendState(ar, blend);
            }

            ar.SaveValue(rs.alphaToCoverage);
        }

        inline void LoadRenderState(BinaryInputArchive &ar, MaterialRenderState &rs)
        {
            MaterialRenderState loaded{};
            ar.LoadValue(loaded.depthStencil.depthTest);
            ar.LoadValue(loaded.depthStencil.depthWrite);
            ar.LoadValue(loaded.depthStencil.stencilTest);
            ar.LoadValue(loaded.depthStencil.rsv);
            ar.LoadEnumU32(loaded.depthStencil.compareOp);
            ar.LoadValue(loaded.depthStencil.minDepth);
            ar.LoadValue(loaded.depthStencil.maxDepth);
            LoadStencilState(ar, loaded.depthStencil.front);
            LoadStencilState(ar, loaded.depthStencil.back);

            ar.LoadValue(loaded.rasterState.depthClampEnable);
            ar.LoadValue(loaded.rasterState.rasterizerDiscardEnable);
            ar.LoadValue(loaded.rasterState.depthBiasEnable);
            ar.LoadValue(loaded.rasterState.depthClipEnable);
            ar.LoadValue(loaded.rasterState.depthBiasConstantFactor);
            ar.LoadValue(loaded.rasterState.depthBiasClamp);
            ar.LoadValue(loaded.rasterState.depthBiasSlopeFactor);
            ar.LoadValue(loaded.rasterState.lineWidth);
            uint32_t cullModeBits = 0;
            ar.LoadValue(cullModeBits);
            constexpr uint32_t validCullMask = static_cast<uint32_t>(CullModeFlagBits::FRONT) | static_cast<uint32_t>(CullModeFlagBits::BACK);
            if ((cullModeBits & ~validCullMask) != 0) {
                ar.Invalidate();
                return;
            }
            loaded.rasterState.cullMode = CullingModeFlags(cullModeBits);
            ar.LoadEnumU32(loaded.rasterState.frontFace);
            ar.LoadEnumU32(loaded.rasterState.polygonMode);

            uint32_t blendCount = 0;
            ar.LoadValue(blendCount);
            if (!ar.IsValid() || blendCount > MAX_COLOR_ATTACHMENTS) {
                ar.Invalidate();
                return;
            }
            loaded.blendStates.resize(blendCount);
            for (auto &blend : loaded.blendStates) {
                LoadBlendState(ar, blend);
            }

            ar.LoadValue(loaded.alphaToCoverage);
            if (ar.IsValid()) {
                rs = std::move(loaded);
            }
        }

        // Typed property value (memory-lean: one alternative active). Textures use the Uuid
        // alternative; the property's MaterialPropertyType tells which alternative / texture kind.
        using MaterialPropertyValue = std::variant<float, Vector2, Vector3, Vector4, Matrix4, int32_t, uint32_t, bool, Uuid, Sampler::Descriptor>;

        inline void SaveSampler(BinaryOutputArchive &ar, const Sampler::Descriptor &value)
        {
            ar.SaveEnumU32(value.magFilter);
            ar.SaveEnumU32(value.minFilter);
            ar.SaveEnumU32(value.mipmapMode);
            ar.SaveEnumU32(value.addressModeU);
            ar.SaveEnumU32(value.addressModeV);
            ar.SaveEnumU32(value.addressModeW);
            ar.SaveValue(value.minLod);
            ar.SaveValue(value.maxLod);
            ar.SaveValue(value.maxAnisotropy);
            ar.SaveValue(value.anisotropyEnable);
        }
        inline void LoadSampler(BinaryInputArchive &ar, Sampler::Descriptor &value)
        {
            Sampler::Descriptor loaded{};
            ar.LoadEnumU32(loaded.magFilter);
            ar.LoadEnumU32(loaded.minFilter);
            ar.LoadEnumU32(loaded.mipmapMode);
            ar.LoadEnumU32(loaded.addressModeU);
            ar.LoadEnumU32(loaded.addressModeV);
            ar.LoadEnumU32(loaded.addressModeW);
            ar.LoadValue(loaded.minLod);
            ar.LoadValue(loaded.maxLod);
            ar.LoadValue(loaded.maxAnisotropy);
            ar.LoadValue(loaded.anisotropyEnable);
            if (ar.IsValid())
                value = loaded;
        }

        inline void SavePropertyValue(BinaryOutputArchive &ar, const MaterialPropertyValue &value)
        {
            ar.SaveValue(static_cast<uint32_t>(value.index()));
            std::visit(
                [&ar](const auto &v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, float>) {
                        ar.SaveValue(reinterpret_cast<const char *>(&v), sizeof(float));
                    } else if constexpr (std::is_same_v<T, Vector2>) {
                        ar.SaveValue(reinterpret_cast<const char *>(v.v), sizeof(float) * 2);
                    } else if constexpr (std::is_same_v<T, Vector3>) {
                        ar.SaveValue(reinterpret_cast<const char *>(v.v), sizeof(float) * 3);
                    } else if constexpr (std::is_same_v<T, Vector4>) {
                        ar.SaveValue(reinterpret_cast<const char *>(v.v), sizeof(float) * 4);
                    } else if constexpr (std::is_same_v<T, Matrix4>) {
                        ar.SaveValue(reinterpret_cast<const char *>(v.v), sizeof(float) * 16);
                    } else if constexpr (std::is_same_v<T, Sampler::Descriptor>) {
                        SaveSampler(ar, v);
                    } else if constexpr (std::is_same_v<T, Uuid>) {
                        ar.SaveValue(v);
                    } else {
                        ar.SaveValue(v);
                    }
                },
                value);
        }

        template <typename T>
        inline void LoadOne(BinaryInputArchive &ar, T &v)
        {
            if constexpr (std::is_same_v<T, float>) {
                ar.LoadValue(reinterpret_cast<char *>(&v), sizeof(float));
            } else if constexpr (std::is_same_v<T, Vector2>) {
                ar.LoadValue(reinterpret_cast<char *>(v.v), sizeof(float) * 2);
            } else if constexpr (std::is_same_v<T, Vector3>) {
                ar.LoadValue(reinterpret_cast<char *>(v.v), sizeof(float) * 3);
            } else if constexpr (std::is_same_v<T, Vector4>) {
                ar.LoadValue(reinterpret_cast<char *>(v.v), sizeof(float) * 4);
            } else if constexpr (std::is_same_v<T, Matrix4>) {
                ar.LoadValue(reinterpret_cast<char *>(v.v), sizeof(float) * 16);
            } else if constexpr (std::is_same_v<T, Sampler::Descriptor>) {
                LoadSampler(ar, v);
            } else {
                ar.LoadValue(v);
            }
        }

        template <typename V, std::size_t I = 0>
        inline void LoadVariantByIndex(BinaryInputArchive &ar, uint32_t index, V &out)
        {
            if constexpr (I < std::variant_size_v<V>) {
                if (index == I) {
                    std::variant_alternative_t<I, V> alt{};
                    LoadOne(ar, alt);
                    if (ar.IsValid()) {
                        out = std::move(alt);
                    }
                    return;
                }
                LoadVariantByIndex<V, I + 1>(ar, index, out);
            } else {
                ar.Invalidate();
            }
        }

        inline void LoadPropertyValue(BinaryInputArchive &ar, MaterialPropertyValue &value)
        {
            uint32_t index = 0;
            ar.LoadValue(index);
            LoadVariantByIndex(ar, index, value);
        }

    } // namespace detail

    using MaterialPropertyValue = detail::MaterialPropertyValue;

    struct MaterialTechniqueData {
        std::string                       tag;
        ShaderTechnique                   program;
        std::vector<ShaderParameterAlias> aliases;
        MaterialRenderState               renderState;

        void Save(BinaryOutputArchive &ar) const
        {
            ar.SaveValue(tag);
            for (const auto *ref : {&program.vertex, &program.fragment, &program.compute}) {
                ar.SaveValue(ref->relativePath);
                ar.SaveValue(ref->entry);
            }
            ar.SaveValue(static_cast<uint32_t>(program.variant.entries.size()));
            for (const auto &entry : program.variant.entries) {
                ar.SaveValue(std::string(entry.key.GetStr()));
                ar.SaveValue(entry.value);
                ar.SaveEnumU32(entry.type);
            }
            detail::SaveRenderState(ar, renderState);
            ar.SaveValue(static_cast<uint32_t>(aliases.size()));
            for (const auto &alias : aliases) {
                ar.SaveValue(alias.alias);
                ar.SaveValue(alias.target);
            }
        }

        void Load(BinaryInputArchive &ar, bool legacy = false)
        {
            MaterialTechniqueData loaded;
            ar.LoadValue(loaded.tag);
            for (auto *ref : {&loaded.program.vertex, &loaded.program.fragment, &loaded.program.compute}) {
                ar.LoadValue(ref->relativePath);
                ar.LoadValue(ref->entry);
            }
            uint32_t count = 0;
            ar.LoadValue(count);
            const uint64_t remaining = ar.GetRemainingBytes();
            if (!ar.IsValid() || count > 1024 || count > remaining / sizeof(uint32_t)) {
                ar.Invalidate();
                return;
            }
            loaded.program.variant.entries.resize(count);
            for (auto &entry : loaded.program.variant.entries) {
                std::string name;
                ar.LoadValue(name);
                entry.key = Name(name.c_str());
                ar.LoadValue(entry.value);
                if (!legacy)
                    ar.LoadEnumU32(entry.type);
                if (!ar.IsValid() || (entry.type == ShaderVariantType::BOOL && entry.value > 1)) {
                    ar.Invalidate();
                    return;
                }
            }
            detail::LoadRenderState(ar, loaded.renderState);
            if (!ar.IsValid())
                return;
            ar.LoadValue(count);
            const uint64_t aliasRemaining = ar.GetRemainingBytes();
            if (!ar.IsValid() || count > 1024 || count > aliasRemaining / (sizeof(uint32_t) * 2)) {
                ar.Invalidate();
                return;
            }
            loaded.aliases.resize(count);
            for (auto &alias : loaded.aliases) {
                ar.LoadValue(alias.alias);
                ar.LoadValue(alias.target);
            }
            if (ar.IsValid())
                *this = std::move(loaded);
        }
    };

    struct MaterialPropertyData {
        std::string                   name;
        MaterialPropertyType          type = MaterialPropertyType::FLOAT;
        detail::MaterialPropertyValue value;

        void Save(BinaryOutputArchive &ar) const
        {
            ar.SaveValue(name);
            ar.SaveEnumU32(type);
            detail::SavePropertyValue(ar, value);
        }

        void Load(BinaryInputArchive &ar)
        {
            MaterialPropertyData loaded;
            ar.LoadValue(loaded.name);
            ar.LoadEnumU32(loaded.type);
            if (!ar.IsValid())
                return;
            detail::LoadPropertyValue(ar, loaded.value);
            if (ar.IsValid())
                *this = std::move(loaded);
        }
    };

    struct MaterialAssetData {
        static constexpr uint32_t CURRENT_VERSION = 4;

        uint32_t                           version = CURRENT_VERSION;
        std::vector<MaterialTechniqueData> techniques;
        std::vector<MaterialPropertyData>  properties;

        void Save(BinaryOutputArchive &ar) const
        {
            ar.SaveValue(version);
            ar.SaveValue(static_cast<uint32_t>(techniques.size()));
            for (const auto &technique : techniques) {
                technique.Save(ar);
            }
            ar.SaveValue(static_cast<uint32_t>(properties.size()));
            for (const auto &property : properties) {
                property.Save(ar);
            }
        }

        void Load(BinaryInputArchive &ar)
        {
            MaterialAssetData candidate;
            ar.LoadValue(candidate.version);
            if (!ar.IsValid() || (candidate.version != CURRENT_VERSION && candidate.version != 3)) {
                ar.Invalidate();
                return;
            }
            const bool legacy = candidate.version == 3;
            candidate.version = CURRENT_VERSION;
            uint32_t techniqueCount = 0;
            ar.LoadValue(techniqueCount);
            const uint64_t techRemaining = ar.GetRemainingBytes();
            if (!ar.IsValid() || techniqueCount > 32 || techniqueCount > techRemaining / sizeof(uint32_t)) {
                ar.Invalidate();
                return;
            }
            candidate.techniques.resize(techniqueCount);
            for (auto &technique : candidate.techniques) {
                technique.Load(ar, legacy);
                if (!ar.IsValid()) {
                    return;
                }
            }
            uint32_t propertyCount = 0;
            ar.LoadValue(propertyCount);
            const uint64_t propRemaining = ar.GetRemainingBytes();
            if (!ar.IsValid() || propertyCount > 4096 || propertyCount > propRemaining / (sizeof(uint32_t) * 2)) {
                ar.Invalidate();
                return;
            }
            candidate.properties.resize(propertyCount);
            for (auto &property : candidate.properties) {
                property.Load(ar);
                if (!ar.IsValid()) {
                    return;
                }
            }
            *this = std::move(candidate);
        }

        void clear()
        {
            techniques.clear();
            properties.clear();
        }
    };

    inline bool MaterialPropertyValueMatches(MaterialPropertyType type, const MaterialPropertyValue &value)
    {
        return std::visit(
            [&](const auto &typed) {
                using T = std::decay_t<decltype(typed)>;
                if constexpr (std::is_same_v<T, Uuid>)
                    return IsTextureProperty(type);
                else if constexpr (std::is_same_v<T, Sampler::Descriptor>)
                    return type == MaterialPropertyType::SAMPLER && IsValidMaterialSampler(typed);
                else
                    return MaterialPropertyTypeOf<T>() == type;
            },
            value);
    }

    inline bool ValidateMaterialAssetData(const MaterialAssetData &data, std::string &error)
    {
        if (data.version != MaterialAssetData::CURRENT_VERSION || data.techniques.empty() || data.techniques.size() > 32 ||
            data.properties.size() > 1024) {
            error = "Material requires the current schema and bounded explicit techniques/properties";
            return false;
        }
        std::set<std::string> properties, tags;
        for (const auto &property : data.properties)
            if (property.name.empty() || !properties.insert(property.name).second || !MaterialPropertyValueMatches(property.type, property.value)) {
                error = "Material property names or semantic value types are invalid";
                return false;
            }
        for (const auto &technique : data.techniques) {
            if (technique.tag.empty() || !tags.insert(technique.tag).second || technique.program.vertex.relativePath.empty() ||
                technique.program.fragment.relativePath.empty() || !technique.program.compute.relativePath.empty() ||
                technique.aliases.size() > 1024 || technique.renderState.blendStates.size() > MAX_COLOR_ATTACHMENTS) {
                error = "Material requires unique graphics techniques";
                return false;
            }
            std::set<std::string> aliases, targets;
            for (const auto &alias : technique.aliases)
                if (!properties.contains(alias.alias) || alias.target.empty() || !aliases.insert(alias.alias).second ||
                    !targets.insert(alias.target).second) {
                    error = "Material aliases require unique declared properties and canonical targets";
                    return false;
                }
        }
        return true;
    }

    struct MaterialDefinitionData {
        MaterialSchema    schema;
        MaterialAssetData canonical;
    };
    class ShaderFileSystem;
    struct ShaderResources;
    bool AppendMaterialShaderOptions(const ShaderVariantSchema            &schema,
                                     std::span<const MaterialPropertyData> properties,
                                     ShaderVariant                        &values,
                                     std::string                          &error);
    bool ResolveMaterialDefinition(const MaterialAssetData &, const ShaderResources &, API, MaterialDefinitionData &, std::string &);
    bool ResolveMaterialDefinition(const MaterialAssetData &, ShaderFileSystem &, API, IFileSystem *, MaterialDefinitionData &, std::string &);
    std::optional<MaterialPropertyData> MaterialDefaultValue(const MaterialKey &);

} // namespace sky::aurora

namespace sky {

    template <>
    struct AssetTraits<sky::aurora::Material> {
        using DataType                                   = sky::aurora::MaterialAssetData;
        static constexpr std::string_view ASSET_TYPE     = "AuroraMaterial";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
        static ProductStatus ValidateTransient(const DataType &, std::span<const uint8_t> bulk, std::vector<AssetProductReference> &references);
    };

} // namespace sky
