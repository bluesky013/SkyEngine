//
// Created by Zach Lee on 2021/12/4.
//

#include <core/environment/Environment.h>
#include <core/platform/Platform.h>

namespace sky {

    Environment *Environment::instance = nullptr;
    std::mutex   Environment::globalMutex;
    bool         Environment::attached = false;

    Environment *Environment::Get()
    {
        if (instance == nullptr) {
            std::lock_guard<std::mutex> lock(globalMutex);
            if (instance == nullptr) {
                instance = new Environment();
            }
        }
        return instance;
    }

    void Environment::Destroy()
    {
        if (instance != nullptr) {
            delete instance;
            instance = nullptr;
        }
    }

    void Environment::Attach(Environment *env)
    {
        instance = env;
        attached = env != nullptr;
    }

    void Environment::Detach()
    {
        instance = nullptr;
        attached = false;
    }

    bool Environment::IsAttached()
    {
        return attached;
    }

    void Environment::Register(uint64_t key, void *ptr, std::string_view debugTag)
    {
        if (ptr == nullptr) {
            return;
        }
        std::lock_guard lock(mutex);
#ifndef NDEBUG
        if (!debugTag.empty()) {
            const auto tagIter = envTags.find(key);
            SKY_ASSERT(tagIter == envTags.end() || tagIter->second == debugTag);
            envTags.emplace(key, debugTag);
        }
#else
        (void)debugTag;
#endif
        envMap.emplace(key, ptr);
    }

    void *Environment::UnRegister(uint64_t key)
    {
        std::lock_guard lock(mutex);
        auto            iter = envMap.find(key);
        if (iter != envMap.end()) {
            auto *value = iter->second;
            envMap.erase(iter);
#ifndef NDEBUG
            envTags.erase(key);
#endif
            return value;
        }
        return nullptr;
    }

    void *Environment::Find(uint64_t key)
    {
        std::lock_guard lock(mutex);
        auto            iter = envMap.find(key);
        if (iter != envMap.end()) {
            return iter->second;
        }
        return nullptr;
    }

    void *Environment::FindOrCreate(uint64_t key, void *(*create)(), std::string_view debugTag)
    {
        std::lock_guard lock(mutex);
        if (const auto found = envMap.find(key); found != envMap.end()) {
#ifndef NDEBUG
            if (!debugTag.empty()) {
                const auto tagIter = envTags.find(key);
                SKY_ASSERT(tagIter == envTags.end() || tagIter->second == debugTag);
            }
#endif
            return found->second;
        }
        if (!create) {
            return nullptr;
        }
        // Constructors may resolve other singleton types through this same Environment.
        auto *value = create();
        if (value) {
            envMap.emplace(key, value);
#ifndef NDEBUG
            if (!debugTag.empty()) {
                envTags.emplace(key, debugTag);
            }
#else
            (void)debugTag;
#endif
        }
        return value;
    }
} // namespace sky
