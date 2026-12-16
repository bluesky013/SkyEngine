#include <content/scene/SceneWorldCompiler.h>

#include <content/assets/WorldAsset.h>
#include <content/scene/SceneReflection.h>
#include <content/scene/SceneStage.h>
#include <core/archive/MemoryStreamArchive.h>
#include <core/hash/Fnv1a.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace sky::scene {
    namespace {
        bool AppendUniqueRoots(std::vector<ComponentAssetReference>       &roots,
                               std::map<Uuid, std::string>                &rootTypes,
                               const std::vector<ComponentAssetReference> &incoming,
                               std::string                                &error)
        {
            for (const auto &ref : incoming) {
                if (!ref.uuid) {
                    continue;
                }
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

        bool CollectComponentRoots(const WorldCookComponent             &comp,
                                   std::vector<ComponentAssetReference> &roots,
                                   std::map<Uuid, std::string>          &rootTypes,
                                   std::string                          &error)
        {
            if (const auto collector = ComponentFactory::Get()->GetPersistentAssetReferences(comp.componentType)) {
                std::vector<ComponentAssetReference> local;
                if (comp.persistentData.Data() && !collector(comp.persistentData.Data(), local, error)) {
                    return false;
                }
                return AppendUniqueRoots(roots, rootTypes, local, error);
            }
            return true;
        }
    } // namespace

    bool CompileComposedComponent(const ComposedPrim &prim,
                                  const std::string  &componentName,
                                  Uuid               &outComponentType,
                                  Any                &outPersistentData,
                                  std::string        &error)
    {
        error.clear();
        auto             *factory  = ComponentFactory::Get();
        outComponentType           = ResolveComponentTypeByName(componentName);
        const TypeInfoRT *dataType = factory->GetPersistentDataType(outComponentType);
        if (!dataType) {
            const Uuid seeded = Uuid::CreateWithSeed(Fnv1a32(componentName));
            dataType          = factory->GetPersistentDataType(seeded);
            if (dataType) {
                outComponentType = seeded;
            }
        }
        if (!dataType) {
            error = "Unknown persistent component '" + componentName + "' on prim " + prim.path + " -- ensure its metadata module is loaded";
            return false;
        }
        const auto             cit    = prim.components.find(componentName);
        const SceneValueObject empty  = {};
        const SceneValueObject &fields = cit != prim.components.end() ? cit->second : empty;
        if (const auto s = ReadReflectedObjectFromFields(fields, dataType, outPersistentData, MakeProjectReflectionOptions()); !s) {
            error = "Failed to decode component '" + componentName + "' on prim " + prim.path +
                    (s.path.empty() ? "" : ("." + s.path)) + ": " + s.message;
            return false;
        }
        return true;
    }

    bool CompileSceneStageToWorld(const SceneStage &stage, WorldAssetData &out, std::string &error)
    {
        error.clear();
        const auto prims = stage.CollectPrims();

        std::unordered_map<std::string, Uuid> pathToUuid;
        std::unordered_map<Uuid, std::string> uuidToPath;
        pathToUuid.reserve(prims.size());
        uuidToPath.reserve(prims.size());
        for (const auto &prim : prims) {
            const Uuid id = prim.uuid ? prim.uuid : DeriveDeterministicPrimUuid(prim.path);
            if (const auto [it, inserted] = uuidToPath.emplace(id, prim.path); !inserted) {
                error = "Duplicate prim UUID " + id.ToString() + " shared by '" + it->second + "' and '" + prim.path + "'";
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
                if (const auto found = pathToUuid.find(prim.parentPath); found != pathToUuid.end()) {
                    parentId = found->second;
                }
            }

            WorldCookActor actor;
            actor.uuid = actorId;
            actor.name = prim.name;

            TransformData transformData;
            transformData.local  = prim.transform.local;
            transformData.global = prim.transform.local;
            transformData.parent = parentId;
            actor.components.push_back({transformType, Any(transformData)});

            std::unordered_set<Uuid> emittedTypes;
            emittedTypes.insert(transformType);

            for (const auto &[compName, fields] : prim.components) {
                (void)fields;
                if (compName == "TransformComponent") {
                    continue;
                }
                Uuid compTypeId;
                Any  dataAny;
                if (!CompileComposedComponent(prim, compName, compTypeId, dataAny, error)) {
                    return false;
                }
                if (emittedTypes.contains(compTypeId)) {
                    continue;
                }
                WorldCookComponent comp{compTypeId, std::move(dataAny)};
                if (!CollectComponentRoots(comp, cookInput.roots, rootTypes, error)) {
                    return false;
                }
                emittedTypes.insert(compTypeId);
                actor.components.push_back(std::move(comp));
            }

            cookInput.actors.push_back(std::move(actor));
        }

        for (const auto &cfg : stage.CollectWorldConfigs()) {
            const auto *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name(cfg.name.c_str()));
            if (!schema || !schema->configType) {
                error = "Unknown World subsystem config '" + cfg.name + "' in scene -- ensure its metadata module is loaded";
                return false;
            }
            Any cfgAny;
            if (const auto s = ReadReflectedObjectFromFields(cfg.fields, schema->configType, cfgAny, MakeProjectReflectionOptions()); !s) {
                error = "Failed to decode World subsystem config '" + cfg.name + "'" + (s.path.empty() ? "" : ("." + s.path)) + ": " + s.message;
                return false;
            }
            if (schema->collectAssetReferences) {
                std::vector<AssetProductReference> subRefs;
                if (!schema->collectAssetReferences(cfgAny, subRefs, error)) {
                    return false;
                }
                std::vector<ComponentAssetReference> converted;
                converted.reserve(subRefs.size());
                for (const auto &r : subRefs) {
                    converted.push_back({r.uuid, r.type});
                }
                if (!AppendUniqueRoots(cookInput.roots, rootTypes, converted, error)) {
                    return false;
                }
            }
            cookInput.subSystems.push_back({cfg.name, cfg.enabled, std::move(cfgAny)});
        }

        return CookWorldData(cookInput, out, error);
    }

    bool ExportWorldAssetToSceneStage(const WorldAssetData &data, SceneStage &stage, std::string &error)
    {
        error.clear();
        WorldCookInput decoded;
        if (!DecodeWorldData(data, decoded, error)) {
            return false;
        }

        const Uuid transformType = ResolveComponentTypeByName("TransformComponent");

        std::unordered_map<Uuid, const WorldCookActor *> actorById;
        std::unordered_map<Uuid, TransformData>          transforms;
        for (const auto &actor : decoded.actors) {
            actorById.emplace(actor.uuid, &actor);
            for (const auto &comp : actor.components) {
                if (comp.componentType == transformType) {
                    if (const auto *t = comp.persistentData.GetAsConst<TransformData>()) {
                        transforms.emplace(actor.uuid, *t);
                    }
                }
            }
        }

        std::unordered_map<Uuid, std::string> createdPaths;
        std::unordered_set<Uuid>              visiting;
        std::function<bool(const Uuid &)>     emitActor = [&](const Uuid &id) -> bool {
            if (createdPaths.contains(id)) {
                return true;
            }
            if (!visiting.insert(id).second) {
                error = "Cyclic parent Transform reference detected while exporting World to SceneStage: " + id.ToString();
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
                if (!emitActor(tIt->second.parent)) {
                    return false;
                }
                if (const auto pIt = createdPaths.find(tIt->second.parent); pIt != createdPaths.end()) {
                    parentPath = pIt->second;
                }
            }

            std::string primPath;
            if (const auto s = stage.CreatePrim(parentPath, actor.name, "Actor", actor.uuid, primPath); !s) {
                error = s.message;
                return false;
            }
            createdPaths.emplace(id, primPath);
            visiting.erase(id);

            if (const auto tIt = transforms.find(id); tIt != transforms.end()) {
                const Transform &tr = tIt->second.local;
                const Transform  idTr = Transform::GetIdentity();
                if (const auto s = stage.SetTransformSparse(primPath, idTr, tr); !s) {
                    error = s.message;
                    return false;
                }
            }

            for (const auto &comp : actor.components) {
                if (comp.componentType == transformType) {
                    continue;
                }
                const std::string compName = ResolveComponentNameByType(comp.componentType);
                SceneValueObject  fields;
                if (const auto s = WriteReflectedObjectToFields(comp.persistentData, fields, MakeProjectReflectionOptions(true)); !s) {
                    error = "Failed to export component '" + compName + "': " + s.message;
                    return false;
                }
                if (const auto s = stage.SetComponentFields(primPath, compName, fields); !s) {
                    error = s.message;
                    return false;
                }
            }
            return true;
        };

        for (const auto &actor : decoded.actors) {
            if (!emitActor(actor.uuid)) {
                return false;
            }
        }

        for (const auto &cfg : decoded.subSystems) {
            if (const auto s = stage.SetWorldConfigEnabled(cfg.name, cfg.enabled); !s) {
                error = s.message;
                return false;
            }
            if (cfg.config) {
                SceneValueObject fields;
                if (const auto s = WriteReflectedObjectToFields(cfg.config, fields, MakeProjectReflectionOptions(true)); !s) {
                    error = "Failed to export World subsystem config '" + cfg.name + "': " + s.message;
                    return false;
                }
                if (!fields.empty()) {
                    if (const auto s = stage.SetWorldConfigFields(cfg.name, fields); !s) {
                        error = s.message;
                        return false;
                    }
                }
            }
        }
        return true;
    }

    bool UpgradeLegacyWorldJsonToStage(const std::string &legacyWorldJson, SceneStage &stage, std::string &error)
    {
        IMemoryArchive input(legacyWorldJson.data(), legacyWorldJson.size());
        WorldAssetData cooked;
        if (!CookWorldJson(input, cooked, error)) {
            return false;
        }
        return ExportWorldAssetToSceneStage(cooked, stage, error);
    }

} // namespace sky::scene
