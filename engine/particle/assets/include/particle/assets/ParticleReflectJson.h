#pragma once

#include <framework/serialization/SerializationContext.h>
#include <particle/ParticleSystemDesc.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace sky::particle {

    inline constexpr size_t MAX_PARTICLE_SOURCE_BYTES = 4u * 1024u * 1024u;

    // Generic reflection-driven JSON codec & patcher over SerializationContext TypeNodes.
    bool SerializeReflectedToJson(const void *obj, const TypeInfoRT *typeInfo, std::string &outJson, std::string &error);
    bool DeserializeReflectedFromJson(void *obj, const TypeInfoRT *typeInfo, std::string_view jsonText, std::string &error);
    bool PatchReflectedFromJson(void *obj, const TypeInfoRT *typeInfo, std::string_view patchJson, std::string &error);

    template <typename T>
    bool WriteReflectedJson(const T &value, std::string &outJson, std::string &error)
    {
        return SerializeReflectedToJson(&value, TypeInfo<T>::RtInfo(), outJson, error);
    }

    template <typename T>
    bool ReadReflectedJson(std::string_view jsonText, T &outValue, std::string &error)
    {
        T candidate{};
        if (!DeserializeReflectedFromJson(&candidate, TypeInfo<T>::RtInfo(), jsonText, error))
            return false;
        outValue = std::move(candidate);
        return true;
    }

    template <typename T>
    bool PatchReflectedJson(T &target, std::string_view patchJson, std::string &error)
    {
        T candidate = target;
        if (!PatchReflectedFromJson(&candidate, TypeInfo<T>::RtInfo(), patchJson, error))
            return false;
        target = std::move(candidate);
        return true;
    }

    bool ParseParticleSystemJson(std::string_view text, ParticleSystemDesc &outSystem, std::string &error);
    bool WriteParticleSystemJson(const ParticleSystemDesc &system, std::string &outText, std::string &error);
    bool PatchParticleOpNodeJson(ParticleStageOpNode &node, std::string_view patchJson, std::string &error);
    bool PatchParticleRendererNodeJson(ParticleRendererNode &node, std::string_view patchJson, std::string &error);

} // namespace sky::particle
