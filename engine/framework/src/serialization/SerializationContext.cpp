//
// Created by Zach Lee on 2021/12/9.
//

#include <framework/project/ExportPreset.h>
#include <framework/serialization/ArrayVisitor.h>
#include <framework/serialization/CoreReflection.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
namespace sky {

    void JsonLoad(std::string &str, JsonInputArchive &archive)
    {
        str = archive.LoadString();
    }

    void JsonStore(const std::string &str, JsonOutputArchive &archive)
    {
        archive.SaveValue(str);
    }

    SerializationContext::SerializationContext()
    {
        Register<uint64_t>("uint64_t");
        Register<uint32_t>("uint32_t");
        Register<uint16_t>("uint16_t");
        Register<uint8_t>("uint8_t");
        Register<int64_t>("int64_t");
        Register<int32_t>("int32_t");
        Register<int16_t>("int16_t");
        Register<int8_t>("int8_t");
        Register<char>("char");
        Register<bool>("bool");
        Register<float>("float");
        Register<double>("double");
        Register<SequenceVisitor>("SequenceVisitor");

        Register<std::string>("String")
                .JsonLoad<&JsonLoad>()
                .JsonSave<&JsonStore>();

        CoreReflection(this);
        RegisterExportPresetReflection(this);
    }

    bool SerializationContext::Unregister(const Uuid &id)
    {
        std::unique_lock<std::shared_mutex> lock(contextMutex);
        auto                                iter = types.find(id);
        if (iter == types.end()) {
            return false;
        }
        if (iter->second.info != nullptr) {
            lookupTable.erase(iter->second.info->name);
        }
        types.erase(iter);
        return true;
    }

    TypeNode *SerializationContext::FindType(const std::string_view &key)
    {
        std::shared_lock<std::shared_mutex> lock(contextMutex);
        auto                                iter = lookupTable.find(key);
        return iter == lookupTable.end() ? nullptr : iter->second;
    }

    TypeNode *SerializationContext::FindTypeById(const Uuid &id)
    {
        std::shared_lock<std::shared_mutex> lock(contextMutex);
        auto                                iter = types.find(id);
        return iter == types.end() ? nullptr : &iter->second;
    }

} // namespace sky
