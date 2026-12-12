#include <usd/UsdWorldCompiler.h>

#include <core/archive/MemoryStreamArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <content/assets/WorldAsset.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <usd/UsdComponentAdapter.h>
#include <usd/UsdReflectionBridge.h>
#include <usd/UsdSceneStage.h>

#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace sky::usd {
    namespace {
        bool AppendUniqueRoots(std::vector<ComponentAssetReference> &roots,
                               std::map<Uuid, std::string>          &rootTypes,
                               const std::vector<ComponentAssetReference> &incoming,
                               std::string                          &error)
        {
            for (const auto &ref : incoming) {
                if (!ref.uuid)
                    continue;
                const auto [it, inserted] = rootTypes.emplace(ref.uuid, ref.type);
                if (!inserted) {
                    if (it->second != ref.type) {
                        error = "Conflicting asset root types for UUID " + ref.uuid.ToString();
                        return false;
                    }
                    continue;
                }
                roots.push_back(ref);
            }
            return true;
        }

        bool CollectRoots(const WorldCookComponent          &comp,
                          std::vector<ComponentAssetReference> &roots,
                          std::map<Uuid, std::string>          &rootTypes,
                          std::string                          &error)
        {
            if (const auto collector = ComponentFactory::Get()->GetPersistentAssetReferences(comp.componentType)) {
                std::vector<ComponentAssetReference> local;
                if (comp.persistentData.Data() && !collector(comp.persistentData.Data(), local, error))
                    return false;
                return AppendUniqueRoots(roots, rootTypes, local, error);
            }
            return true;
        }

        bool ReadStrictOptionalBool(const UsdSceneStage &stage,
                                    const std::string   &primPath,
                                    const std::string   &attrName,
                                    bool                 defaultValue,
                                    bool                &outValue,
                                    std::string         &error)
        {
            outValue = defaultValue;
            UsdAttributeInfo attr;
            if (const auto status = stage.ReadAttribute(primPath, attrName, attr); !status) {
                error = "Failed to read boolean attribute '" + attrName + "' on prim " + primPath + ": " + status.message;
                return false;
            }
            if (!attr.exists)
                return true;
            const auto *b = std::get_if<bool>(&attr.value);
            if (!b) {
                error = "Attribute '" + attrName + "' on prim " + primPath + " must be a bool";
                return false;
            }
            outValue = *b;
            return true;
        }

        std::set<std::string> CollectPrefixedNamespaces(const UsdSceneStage &stage, const std::string &primPath, std::string_view prefix)
        {
            std::set<std::string> names;
            for (const auto &attrName : stage.ListAttributes(primPath, std::string(prefix))) {
                const auto rest  = std::string_view(attrName).substr(prefix.size());
                const auto colon = rest.find(':');
                if (colon != std::string_view::npos)
                    names.emplace(rest.substr(0, colon));
            }
            return names;
        }
    } // namespace

    bool CompileUsdStageToWorld(const UsdSceneStage &stage, WorldAssetData &out, std::string &error)
    {
        error.clear();
        auto *adapters = UsdComponentAdapterRegistry::Get();
        adapters->EnsureBuiltinAdapters();

        const auto prims = stage.CollectPrims();

        std::unordered_map<std::string, Uuid> pathToUuid;
        std::unordered_map<Uuid, std::string> uuidToPath;
        pathToUuid.reserve(prims.size());
        uuidToPath.reserve(prims.size());
        for (const auto &prim : prims) {
            const Uuid id = prim.uuid ? prim.uuid : DeriveDeterministicPrimUuid(prim.path);
            if (const auto [it, inserted] = uuidToPath.emplace(id, prim.path); !inserted) {
                error = "Duplicate sky:uuid " + id.ToString() + " shared by prims '" + it->second + "' and '" + prim.path + "'";
                return false;
            }
            pathToUuid.emplace(prim.path, id);
        }

        const Uuid transformType = ResolveComponentTypeByName("TransformComponent");

        WorldCookInput              cookInput;
        std::map<Uuid, std::string> rootTypes;
        cookInput.actors.reserve(prims.size());

        for (const auto &prim : prims) {
            const Uuid actorId = pathToUuid.at(prim.path);
            Uuid       parentId;
            if (!prim.parentPath.empty()) {
                if (const auto found = pathToUuid.find(prim.parentPath); found != pathToUuid.end())
                    parentId = found->second;
            }

            WorldCookActor actor;
            actor.uuid = actorId;
            actor.name = prim.name;

            TransformData transformData;
            transformData.local  = prim.local;
            transformData.global = prim.local;
            transformData.parent = parentId;
            actor.components.push_back({transformType, Any(transformData)});

            std::unordered_set<Uuid> emittedTypes;
            emittedTypes.insert(transformType);

            for (const auto *adapter : adapters->ListAll()) {
                const Uuid typeId = adapter->ComponentTypeId();
                if (emittedTypes.contains(typeId) || !adapter->IsPresent(stage, prim))
                    continue;
                Any dataAny;
                if (!adapter->ReadPersistent(stage, prim, dataAny, error))
                    return false;
                WorldCookComponent comp{typeId, std::move(dataAny)};
                if (!CollectRoots(comp, cookInput.roots, rootTypes, error))
                    return false;
                emittedTypes.insert(typeId);
                actor.components.push_back(std::move(comp));
            }

            for (const auto &compName : CollectPrefixedNamespaces(stage, prim.path, COMP_PREFIX)) {
                if (adapters->FindByName(compName) != nullptr)
                    continue;
                const std::string prefix  = std::string(COMP_PREFIX) + compName + ":";
                bool              present = true;
                if (!ReadStrictOptionalBool(stage, prim.path, prefix + "present", true, present, error))
                    return false;
                if (!present)
                    continue;
                Uuid compTypeId;
                Any  dataAny;
                if (!ReadGenericComponentFromUsd(stage, prim.path, compName, compTypeId, dataAny, error))
                    return false;
                if (emittedTypes.contains(compTypeId))
                    continue;
                WorldCookComponent comp{compTypeId, std::move(dataAny)};
                if (!CollectRoots(comp, cookInput.roots, rootTypes, error))
                    return false;
                emittedTypes.insert(compTypeId);
                actor.components.push_back(std::move(comp));
            }

            cookInput.actors.push_back(std::move(actor));
        }

        for (const auto &cfgName : CollectPrefixedNamespaces(stage, WORLD_CONFIG_PATH, CFG_PREFIX)) {
            const std::string prefix  = std::string(CFG_PREFIX) + cfgName + ":";
            bool              present = true;
            if (!ReadStrictOptionalBool(stage, WORLD_CONFIG_PATH, prefix + "present", true, present, error))
                return false;
            if (!present)
                continue;
            const auto *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name(cfgName.c_str()));
            if (!schema || !schema->configType) {
                error = "Unknown World subsystem config '" + cfgName + "' in USD scene -- ensure its metadata module is loaded";
                return false;
            }
            bool enabled = true;
            if (!ReadStrictOptionalBool(stage, WORLD_CONFIG_PATH, prefix + "enabled", true, enabled, error))
                return false;
            Any cfgAny;
            if (const auto status =
                    ReadReflectedObjectFromUsd(stage, WORLD_CONFIG_PATH, prefix, schema->configType, cfgAny, MakeProjectReflectionOptions());
                !status) {
                error = status.message;
                return false;
            }
            if (schema->collectAssetReferences) {
                std::vector<AssetProductReference> subRefs;
                if (!schema->collectAssetReferences(cfgAny, subRefs, error))
                    return false;
                std::vector<ComponentAssetReference> converted;
                converted.reserve(subRefs.size());
                for (const auto &r : subRefs)
                    converted.push_back({r.uuid, r.type});
                if (!AppendUniqueRoots(cookInput.roots, rootTypes, converted, error))
                    return false;
            }
            cookInput.subSystems.push_back({cfgName, enabled, std::move(cfgAny)});
        }

        return CookWorldData(cookInput, out, error);
    }

    bool ExportWorldAssetToUsd(const WorldAssetData &data, UsdSceneStage &stage, std::string &error)
    {
        error.clear();
        auto *adapters = UsdComponentAdapterRegistry::Get();
        adapters->EnsureBuiltinAdapters();

        WorldCookInput decoded;
        if (!DecodeWorldData(data, decoded, error))
            return false;

        const Uuid transformType = ResolveComponentTypeByName("TransformComponent");

        std::unordered_map<Uuid, const WorldCookActor *> actorById;
        std::unordered_map<Uuid, TransformData>          transforms;
        for (const auto &actor : decoded.actors) {
            actorById.emplace(actor.uuid, &actor);
            for (const auto &comp : actor.components) {
                if (comp.componentType == transformType) {
                    if (const auto *t = comp.persistentData.GetAsConst<TransformData>())
                        transforms.emplace(actor.uuid, *t);
                }
            }
        }

        std::unordered_map<Uuid, std::string> createdPaths;
        std::unordered_set<Uuid>              visiting;
        std::function<bool(const Uuid &)>     emitActor = [&](const Uuid &id) -> bool {
            if (createdPaths.contains(id))
                return true;
            if (!visiting.insert(id).second) {
                error = "Cyclic parent Transform reference detected while exporting World to USD: " + id.ToString();
                return false;
            }
            const auto found = actorById.find(id);
            if (found == actorById.end()) {
                visiting.erase(id);
                return true;
            }
            const auto &actor = *found->second;

            std::string parentPath;
            if (const auto tIt = transforms.find(id); tIt != transforms.end() && tIt->second.parent) {
                if (!emitActor(tIt->second.parent))
                    return false;
                if (const auto pIt = createdPaths.find(tIt->second.parent); pIt != createdPaths.end())
                    parentPath = pIt->second;
            }

            std::string primPath;
            if (const auto status = stage.CreatePrim(parentPath, actor.name, "Xform", actor.uuid, primPath); !status) {
                error = status.message;
                return false;
            }
            createdPaths.emplace(id, primPath);
            visiting.erase(id);

            if (const auto tIt = transforms.find(id); tIt != transforms.end()) {
                if (const auto status = stage.SetTransform(primPath, tIt->second.local); !status) {
                    error = status.message;
                    return false;
                }
            }

            for (const auto &comp : actor.components) {
                if (comp.componentType == transformType)
                    continue;
                if (const auto *adapter = adapters->FindByType(comp.componentType)) {
                    if (!adapter->WritePersistent(stage, primPath, comp.persistentData, true, error))
                        return false;
                    continue;
                }
                const std::string compName = ResolveComponentNameByType(comp.componentType);
                if (!WriteGenericComponentToUsd(stage, primPath, compName, comp.persistentData, true, error))
                    return false;
            }
            return true;
        };

        for (const auto &actor : decoded.actors) {
            if (!emitActor(actor.uuid))
                return false;
        }

        if (!decoded.subSystems.empty()) {
            if (const auto status = stage.EnsureScope(WORLD_CONFIG_PATH); !status) {
                error = status.message;
                return false;
            }
            for (const auto &cfg : decoded.subSystems) {
                const std::string prefix = std::string(CFG_PREFIX) + cfg.name + ":";
                if (const auto status = stage.SetAttribute(WORLD_CONFIG_PATH, prefix + "present", true); !status) {
                    error = status.message;
                    return false;
                }
                if (const auto status = stage.SetAttribute(WORLD_CONFIG_PATH, prefix + "enabled", cfg.enabled); !status) {
                    error = status.message;
                    return false;
                }
                if (cfg.config) {
                    if (const auto status =
                            WriteReflectedObjectToUsd(stage, WORLD_CONFIG_PATH, prefix, cfg.config, MakeProjectReflectionOptions(true));
                        !status) {
                        error = status.message;
                        return false;
                    }
                }
            }
        }
        return true;
    }

    bool ImportLegacyWorldJsonToUsd(const std::string &worldJson, UsdSceneStage &stage, std::string &error)
    {
        IMemoryArchive input(worldJson.data(), worldJson.size());
        WorldAssetData cooked;
        if (!CookWorldJson(input, cooked, error))
            return false;
        return ExportWorldAssetToUsd(cooked, stage, error);
    }

} // namespace sky::usd
