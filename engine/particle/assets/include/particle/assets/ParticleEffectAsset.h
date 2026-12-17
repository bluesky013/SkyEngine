#pragma once

#include <framework/asset/Asset.h>
#include <framework/serialization/SerializationContext.h>
#include <particle/ParticleCompiled.h>

#include <cstdint>
#include <string_view>

namespace sky::particle {

    struct ParticleEffectAssetData {
        uint32_t               version    = 1u;
        uint64_t               sourceHash = 0u;
        CompiledParticleSystem system;

        void Save(BinaryOutputArchive &archive) const;
        void Load(BinaryInputArchive &archive);
        bool IsLoadValid() const noexcept
        {
            return valid;
        }

        bool valid = false;
    };

    class ParticleEffectAsset final : public RefObject {};

    // Sole metadata registration entry for Particle.Assets (includes full ParticleReflection).
    bool RegisterParticleAssets(SerializationContext *context);

} // namespace sky::particle

namespace sky {
    template <>
    struct AssetTraits<particle::ParticleEffectAsset> {
        using DataType                                   = particle::ParticleEffectAssetData;
        static constexpr std::string_view ASSET_TYPE     = "ParticleEffect";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
    };
} // namespace sky
