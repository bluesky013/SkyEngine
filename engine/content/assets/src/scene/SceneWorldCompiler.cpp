#include <content/scene/SceneWorldCompiler.h>

#include <content/assets/WorldAsset.h>
#include <content/scene/SceneReflection.h>
#include <content/scene/SceneStage.h>
#include <core/hash/Fnv1a.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldSubSystemRegistry.h>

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

        // Identify top-level spatial streaming cell roots; reject nested streamingCell declarations.
        std::map<std::string, Uuid> cellRootUuids;
        for (const auto &prim : prims) {
            if (!prim.streamingCell.has_value()) {
                continue;
            }
            for (const auto &[existingRoot, existingId] : cellRootUuids) {
                (void)existingId;
                if (IsPrimPathDescendantOf(prim.path, existingRoot)) {
                    error = "Nested streamingCell '" + prim.path + "' inside streamingCell '" + existingRoot + "' is unsupported";
                    return false;
                }
            }
            cellRootUuids.emplace(prim.path, pathToUuid.at(prim.path));
        }

        const auto findOwningCellRoot = [&](const std::string &primPath) -> std::string {
            if (cellRootUuids.contains(primPath)) {
                return primPath;
            }
            std::string cur = ParentPrimPath(primPath);
            while (!cur.empty()) {
                if (cellRootUuids.contains(cur)) {
                    return cur;
                }
                cur = ParentPrimPath(cur);
            }
            return {};
        };

        WorldCookInput                          cookInput;
        std::map<Uuid, std::string>             rootTypes;
        std::map<std::string, WorldCookCell>    cookedCellsByRoot;
        cookInput.actors.reserve(prims.size());

        // Pre-initialize each streaming cell's metadata and validate HLOD parent references.
        for (const auto &prim : prims) {
            if (!prim.streamingCell.has_value()) {
                continue;
            }
            const auto   &meta = *prim.streamingCell;
            WorldCookCell cell;
            cell.id             = pathToUuid.at(prim.path);
            cell.desc.hasBounds = meta.hasBounds;
            if (meta.hasBounds) {
                cell.desc.bounds = AABB{meta.boundsMin, meta.boundsMax};
            }
            cell.desc.loadRadius   = meta.loadRadius;
            cell.desc.unloadRadius = meta.unloadRadius;
            switch (meta.initialTarget) {
            case SceneCellInitialTarget::UNLOADED: cell.desc.initialTarget = WorldCellTarget::Unloaded; break;
            case SceneCellInitialTarget::READY: cell.desc.initialTarget = WorldCellTarget::Ready; break;
            case SceneCellInitialTarget::ACTIVE: cell.desc.initialTarget = WorldCellTarget::Active; break;
            default:
                error = "Invalid streamingCell initialTarget on prim " + prim.path;
                return false;
            }
            if (meta.hlodCell) {
                cell.desc.hlodCell = meta.hlodCell;
            } else if (!meta.hlodCellPrimPath.empty()) {
                const auto hit = cellRootUuids.find(meta.hlodCellPrimPath);
                if (hit == cellRootUuids.end()) {
                    error = "streamingCell hlodCellPrimPath '" + meta.hlodCellPrimPath + "' on prim " + prim.path +
                            " does not resolve to a streamingCell prim";
                    return false;
                }
                cell.desc.hlodCell = hit->second;
            }
            if (cell.desc.hlodCell == cell.id) {
                error = "streamingCell '" + prim.path + "' cannot reference itself as hlodCell";
                return false;
            }
            cookedCellsByRoot.emplace(prim.path, std::move(cell));
        }

        for (const auto &prim : prims) {
            const Uuid        actorId    = pathToUuid.at(prim.path);
            const std::string owningCell = findOwningCellRoot(prim.path);
            const bool        isCellRoot = !owningCell.empty() && owningCell == prim.path;

            Uuid      parentId;
            Transform actorLocal = prim.transform.local;
            if (isCellRoot) {
                // Keep streaming cells self-contained by baking any persistent ancestor transform into the cell root.
                if (!prim.parentPath.empty()) {
                    Transform worldTr;
                    if (stage.ReadWorldTransform(prim.path, worldTr)) {
                        actorLocal = worldTr;
                    }
                }
            } else if (!prim.parentPath.empty()) {
                if (const auto found = pathToUuid.find(prim.parentPath); found != pathToUuid.end()) {
                    parentId = found->second;
                }
            }

            WorldCookActor actor;
            actor.uuid = actorId;
            actor.name = prim.name;

            TransformData transformData;
            transformData.local  = actorLocal;
            transformData.global = actorLocal;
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

            if (!owningCell.empty()) {
                cookedCellsByRoot.at(owningCell).actors.push_back(std::move(actor));
            } else {
                cookInput.actors.push_back(std::move(actor));
            }
        }

        cookInput.cells.reserve(cookedCellsByRoot.size());
        for (auto &[rootPath, cell] : cookedCellsByRoot) {
            (void)rootPath;
            cookInput.cells.push_back(std::move(cell));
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

} // namespace sky::scene
