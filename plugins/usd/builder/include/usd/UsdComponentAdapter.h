#pragma once

#include <core/environment/Singleton.h>
#include <core/util/Uuid.h>

#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky {
    class Any;
}

namespace sky::usd {
    class UsdSceneStage;
    struct UsdPrimInfo;

    inline constexpr const char    *WORLD_CONFIG_PATH = "/__SkyWorldConfig";
    inline constexpr std::string_view COMP_PREFIX     = "sky:comp:";
    inline constexpr std::string_view CFG_PREFIX      = "sky:cfg:";

    // Unified component adapter shared by USD compilation, export, and editor Inspector/Component commands.
    class IUsdComponentAdapter {
    public:
        virtual ~IUsdComponentAdapter() = default;

        virtual std::string ComponentName() const = 0;
        virtual Uuid        ComponentTypeId() const = 0;

        virtual bool IsPresent(const UsdSceneStage &stage, const UsdPrimInfo &prim) const = 0;
        virtual bool ReadPersistent(const UsdSceneStage &stage, const UsdPrimInfo &prim, Any &outData, std::string &error) const = 0;
        virtual bool WritePersistent(UsdSceneStage     &stage,
                                     const std::string &primPath,
                                     const Any         &data,
                                     bool               sparse,
                                     std::string       &error) const = 0;

        virtual bool AddToPrim(UsdSceneStage &stage, const std::string &primPath, std::string &error) const = 0;
        virtual bool RemoveFromPrim(UsdSceneStage &stage, const std::string &primPath, std::string &error) const = 0;

        virtual bool CanEditProperty(std::string_view propertyName) const = 0;
        virtual bool IsPropertyAuthoredInEditLayer(const UsdSceneStage &stage,
                                                   const std::string   &primPath,
                                                   std::string_view     propertyName) const = 0;
        virtual bool EditProperty(UsdSceneStage     &stage,
                                  const std::string &primPath,
                                  std::string_view   propertyName,
                                  const Any         &value,
                                  std::string       &error) const = 0;
        virtual bool ClearProperty(UsdSceneStage     &stage,
                                   const std::string &primPath,
                                   std::string_view   propertyName,
                                   std::string       &error) const = 0;
    };

    // Process-wide registry (cross-DLL Singleton) of specialized USD schema adapters.
    class UsdComponentAdapterRegistry final : public Singleton<UsdComponentAdapterRegistry> {
    public:
        bool Register(std::shared_ptr<IUsdComponentAdapter> adapter);
        bool Unregister(const std::string &componentName);

        const IUsdComponentAdapter *FindByName(std::string_view componentName) const;
        const IUsdComponentAdapter *FindByType(const Uuid &componentTypeId) const;
        std::vector<const IUsdComponentAdapter *> ListAll() const;

        // Registers built-in OpenUSD schema adapters (Transform, Camera, DistantLight) if not already registered.
        void EnsureBuiltinAdapters();

    private:
        friend class Singleton<UsdComponentAdapterRegistry>;
        UsdComponentAdapterRegistry() = default;

        mutable std::shared_mutex                                              mutex;
        std::unordered_map<std::string, std::shared_ptr<IUsdComponentAdapter>> byName;
        std::unordered_map<Uuid, std::shared_ptr<IUsdComponentAdapter>>        byType;
    };

    // Generic adapter helpers for any persistent reflected component without a specialized USD schema.
    bool ReadGenericComponentFromUsd(const UsdSceneStage &stage,
                                     const std::string   &primPath,
                                     const std::string   &componentName,
                                     Uuid                &outComponentType,
                                     Any                 &outData,
                                     std::string         &error);

    bool WriteGenericComponentToUsd(UsdSceneStage     &stage,
                                    const std::string &primPath,
                                    const std::string &componentName,
                                    const Any         &data,
                                    bool               sparse,
                                    std::string       &error);

    std::string ResolveComponentNameByType(const Uuid &componentType);
    Uuid        ResolveComponentTypeByName(std::string_view componentName);

} // namespace sky::usd
