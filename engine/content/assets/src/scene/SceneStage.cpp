#include <content/scene/SceneStage.h>

#include <content/scene/SceneLayer.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace sky::scene {
    namespace fs = std::filesystem;

    namespace {
        constexpr uint32_t MAX_COMPOSITION_DEPTH = 16;

        bool IsFiniteTransform(const Transform &t)
        {
            const float values[] = {t.translation.x, t.translation.y, t.translation.z, t.rotation.w, t.rotation.x,
                                    t.rotation.y,    t.rotation.z,    t.scale.x,       t.scale.y,    t.scale.z};
            for (const float v : values) {
                if (!std::isfinite(v)) {
                    return false;
                }
            }
            return t.scale.x != 0.0F && t.scale.y != 0.0F && t.scale.z != 0.0F;
        }

        bool SameVec3(const Vector3 &a, const Vector3 &b)
        {
            return (a - b).Length() < 1.e-6F;
        }

        bool SameQuat(const Quaternion &a, const Quaternion &b)
        {
            const float sign = a.Dot(b) < 0.0F ? -1.0F : 1.0F;
            float       sum  = 0.0F;
            for (size_t i = 0; i < 4; ++i) {
                const float d = a.v[i] - sign * b.v[i];
                sum += d * d;
            }
            return sum < 1.e-12F;
        }

        std::string NormalizePathKey(const std::string &path)
        {
            if (path.empty()) {
                return {};
            }
            std::error_code ec;
            const auto      canonical = fs::weakly_canonical(path, ec);
            return ec ? fs::path(path).lexically_normal().generic_string() : canonical.generic_string();
        }

        bool NormalizeRelativeSubLayerPath(const std::string &rawPath, std::string &outNormalized)
        {
            if (rawPath.empty() || rawPath.find('\0') != std::string::npos) {
                return false;
            }
            std::string slashes = rawPath;
            std::replace(slashes.begin(), slashes.end(), '\\', '/');
            const fs::path parsed(slashes);
            if (parsed.is_absolute() || parsed.has_root_name() || parsed.has_root_directory()) {
                return false;
            }
            const fs::path norm = parsed.lexically_normal();
            if (norm.empty() || norm == ".") {
                return false;
            }
            for (const auto &part : norm) {
                if (part == "..") {
                    return false;
                }
            }
            outNormalized = norm.generic_string();
            return true;
        }

        std::vector<std::string> SplitFieldPath(std::string_view fieldPath)
        {
            std::vector<std::string> segments;
            size_t                   start = 0;
            while (start < fieldPath.size()) {
                size_t sep = fieldPath.find_first_of(".:", start);
                if (sep == std::string_view::npos) {
                    sep = fieldPath.size();
                }
                if (sep > start) {
                    segments.emplace_back(fieldPath.substr(start, sep - start));
                }
                start = sep + 1;
            }
            return segments;
        }

        const SceneValue *LookupFieldPath(const SceneValueObject &root, std::string_view fieldPath)
        {
            const auto segs = SplitFieldPath(fieldPath);
            if (segs.empty()) {
                return nullptr;
            }
            const SceneValueObject *cur = &root;
            for (size_t i = 0; i < segs.size(); ++i) {
                const auto it = cur->find(segs[i]);
                if (it == cur->end()) {
                    return nullptr;
                }
                if (i + 1 == segs.size()) {
                    return &it->second;
                }
                if (!it->second.IsObject()) {
                    return nullptr;
                }
                cur = &std::get<SceneValueObject>(it->second.data);
            }
            return nullptr;
        }

        bool SetFieldPath(SceneValueObject &root, std::string_view fieldPath, const SceneValue &value)
        {
            const auto segs = SplitFieldPath(fieldPath);
            if (segs.empty()) {
                return false;
            }
            SceneValueObject *cur = &root;
            for (size_t i = 0; i + 1 < segs.size(); ++i) {
                auto &slot = (*cur)[segs[i]];
                if (!slot.IsObject()) {
                    slot = SceneValue(SceneValueObject{});
                }
                cur = &std::get<SceneValueObject>(slot.data);
            }
            (*cur)[segs.back()] = value;
            return true;
        }

        bool ClearFieldPathRecursive(SceneValueObject &obj, const std::vector<std::string> &segs, size_t idx)
        {
            const auto it = obj.find(segs[idx]);
            if (it == obj.end()) {
                return false;
            }
            if (idx + 1 == segs.size()) {
                obj.erase(it);
                return true;
            }
            if (!it->second.IsObject()) {
                return false;
            }
            auto      &child   = std::get<SceneValueObject>(it->second.data);
            const bool removed = ClearFieldPathRecursive(child, segs, idx + 1);
            if (removed && child.empty()) {
                obj.erase(it);
            }
            return removed;
        }

        bool ClearFieldPath(SceneValueObject &root, std::string_view fieldPath)
        {
            const auto segs = SplitFieldPath(fieldPath);
            if (segs.empty()) {
                return false;
            }
            return ClearFieldPathRecursive(root, segs, 0);
        }

        // Merges weaker fields into stronger object; nested objects merge recursively while leaves & arrays stay atomic.
        void MergeObjectWeaker(SceneValueObject &stronger, const SceneValueObject &weaker)
        {
            for (const auto &[k, wVal] : weaker) {
                const auto it = stronger.find(k);
                if (it == stronger.end()) {
                    stronger.emplace(k, wVal);
                } else if (it->second.IsObject() && wVal.IsObject()) {
                    MergeObjectWeaker(std::get<SceneValueObject>(it->second.data), std::get<SceneValueObject>(wVal.data));
                }
            }
        }

        void PrunePrimSpec(SceneLayerData &layer, const std::string &primPath)
        {
            auto it = layer.prims.find(primPath);
            if (it == layer.prims.end()) {
                return;
            }
            for (auto cit = it->second.components.begin(); cit != it->second.components.end();) {
                if (cit->second.Empty()) {
                    cit = it->second.components.erase(cit);
                } else {
                    ++cit;
                }
            }
            if (it->second.Empty()) {
                layer.prims.erase(it);
            }
        }

        void PruneWorldConfigSpec(SceneLayerData &layer, const std::string &subName)
        {
            auto it = layer.worldConfig.find(subName);
            if (it != layer.worldConfig.end() && it->second.Empty()) {
                layer.worldConfig.erase(it);
            }
        }

        struct LayerRecord {
            std::string    path;
            SceneLayerData data;
            bool           dirty    = false;
            bool           inMemory = false;
            std::string    diskSerialized;
        };

        struct PrimDraft {
            bool                                                        defined       = false;
            bool                                                        fromReference = false;
            bool                                                        fromPayload   = false;
            std::string                                                 definingLayerPath;
            std::string                                                 typeName;
            std::optional<Uuid>                                         uuid;
            std::optional<std::string>                                  displayName;
            std::optional<bool>                                         active;
            std::vector<std::pair<SceneReferenceListOp, std::string>>   referenceListOps;
            std::vector<SceneReference>                                 references;
            std::vector<std::string>                                    referenceOwnerLayers;
            std::vector<std::pair<SceneReferenceListOp, std::string>>   payloadListOps;
            std::vector<SceneReference>                                 payloads;
            std::vector<std::string>                                    payloadOwnerLayers;
            std::optional<SceneCellMetadata>                            streamingCell;
            std::optional<Vector3>                                      translate;
            std::optional<Quaternion>                                   orient;
            std::optional<Vector3>                                      scale;
            std::string                                                 translateLayer;
            std::string                                                 orientLayer;
            std::string                                                 scaleLayer;
            bool                                                        translateFromRef = false;
            bool                                                        orientFromRef    = false;
            bool                                                        scaleFromRef     = false;
            std::map<std::string, std::optional<bool>>                  componentPresent;
            std::map<std::string, SceneValueObject>                     componentFields;
        };

        struct ConfigDraft {
            std::optional<bool> present;
            std::optional<bool> enabled;
            SceneValueObject    fields;
        };

        void ApplyPrimSpecWeaker(PrimDraft          &draft,
                                 const ScenePrimSpec &spec,
                                 const std::string  &layerPath,
                                 bool                isFromReference,
                                 bool                allowUuidFromSpec)
        {
            if (spec.specifier == PrimSpecifier::DEF) {
                if (!draft.defined) {
                    draft.defined           = true;
                    draft.definingLayerPath = layerPath;
                    draft.fromReference     = isFromReference;
                }
            }
            if (draft.typeName.empty() && !spec.typeName.empty()) {
                draft.typeName = spec.typeName;
            }
            if (allowUuidFromSpec && !draft.uuid.has_value() && spec.uuid.has_value() && *spec.uuid) {
                draft.uuid = spec.uuid;
            }
            if (!draft.displayName.has_value() && spec.displayName.has_value()) {
                draft.displayName = spec.displayName;
            }
            if (!draft.active.has_value() && spec.active.has_value()) {
                draft.active = spec.active;
            }
            if (!spec.references.Empty()) {
                draft.referenceListOps.emplace_back(spec.references, layerPath);
            }
            if (!spec.payloads.Empty()) {
                draft.payloadListOps.emplace_back(spec.payloads, layerPath);
            }
            if (!draft.streamingCell.has_value() && spec.streamingCell.has_value()) {
                draft.streamingCell = spec.streamingCell;
            }
            if (!draft.translate.has_value() && spec.transform.translate.has_value()) {
                draft.translate        = spec.transform.translate;
                draft.translateLayer   = layerPath;
                draft.translateFromRef = isFromReference;
            }
            if (!draft.orient.has_value() && spec.transform.orient.has_value()) {
                draft.orient        = spec.transform.orient;
                draft.orientLayer   = layerPath;
                draft.orientFromRef = isFromReference;
            }
            if (!draft.scale.has_value() && spec.transform.scale.has_value()) {
                draft.scale        = spec.transform.scale;
                draft.scaleLayer   = layerPath;
                draft.scaleFromRef = isFromReference;
            }
            for (const auto &[compName, compSpec] : spec.components) {
                auto &pres = draft.componentPresent[compName];
                if (!pres.has_value() && compSpec.present.has_value()) {
                    pres = compSpec.present;
                }
                if (!compSpec.fields.empty()) {
                    MergeObjectWeaker(draft.componentFields[compName], compSpec.fields);
                }
            }
        }

        void ApplyConfigSpecWeaker(ConfigDraft &draft, const SceneConfigSpec &spec)
        {
            if (!draft.present.has_value() && spec.present.has_value()) {
                draft.present = spec.present;
            }
            if (!draft.enabled.has_value() && spec.enabled.has_value()) {
                draft.enabled = spec.enabled;
            }
            if (!spec.fields.empty()) {
                MergeObjectWeaker(draft.fields, spec.fields);
            }
        }

        void MergeComposedPrimWeaker(PrimDraft &dst, const ComposedPrim &src, bool isFromReference, bool isFromPayload = false)
        {
            if (!dst.defined) {
                dst.defined           = true;
                dst.definingLayerPath = src.definingLayerPath;
                dst.fromReference     = isFromReference;
                dst.fromPayload       = isFromPayload;
            }
            if (dst.typeName.empty() && !src.typeName.empty()) {
                dst.typeName = src.typeName;
            }
            if (!dst.streamingCell.has_value() && src.streamingCell.has_value()) {
                dst.streamingCell = src.streamingCell;
            }
            if (!dst.displayName.has_value() && !src.name.empty() && src.name != PrimLeafName(src.path)) {
                dst.displayName = src.name;
            }
            if (!dst.translate.has_value() && src.transform.hasTranslate) {
                dst.translate        = src.transform.local.translation;
                dst.translateLayer   = src.definingLayerPath;
                dst.translateFromRef = isFromReference;
            }
            if (!dst.orient.has_value() && src.transform.hasOrient) {
                dst.orient        = src.transform.local.rotation;
                dst.orientLayer   = src.definingLayerPath;
                dst.orientFromRef = isFromReference;
            }
            if (!dst.scale.has_value() && src.transform.hasScale) {
                dst.scale        = src.transform.local.scale;
                dst.scaleLayer   = src.definingLayerPath;
                dst.scaleFromRef = isFromReference;
            }
            for (const auto &[compName, fields] : src.components) {
                auto &pres = dst.componentPresent[compName];
                if (!pres.has_value()) {
                    pres = true;
                }
                MergeObjectWeaker(dst.componentFields[compName], fields);
            }
        }
    } // namespace

    struct SceneStage::Impl {
        struct CachedStageCompose {
            std::vector<std::string>                       stackPaths;
            std::map<std::string, PrimDraft>               drafts;
            std::map<std::string, ComposedPrim>            prims;
            std::map<std::string, ComposedSubSystemConfig> configs;
        };

        std::string                                        rootLayerPath;
        std::string                                        editLayerPath;
        SceneLoadPolicy                                    loadPolicy = SceneLoadPolicy::LOAD_ALL;
        std::map<std::string, bool>                        payloadLoadRules;
        SceneLayerData                                     sessionLayer;
        std::unordered_set<std::string>                    sessionMutedLayers;
        std::map<std::string, LayerRecord>                 localLayers;
        std::map<std::string, LayerRecord>                 referencedLayers;
        std::vector<std::string>                           localLayerOrder;
        std::map<std::string, ComposedPrim>                composedPrims;
        std::unordered_map<Uuid, std::string>              uuidToPath;
        std::map<std::string, ComposedSubSystemConfig>     composedConfigs;
        std::map<std::string, PrimDraft>                   composedDrafts;
        ChangeCallback                                     changeCallback;

        // OpenUSD ArResolver anchor semantics: relative paths always resolve strictly against their declaring layer.
        std::string ResolveRelative(const std::string &ownerLayerPath, const std::string &rel) const
        {
            if (rel.empty()) {
                return {};
            }
            const fs::path parsed(rel);
            if (parsed.is_absolute()) {
                return NormalizePathKey(parsed.string());
            }
            const fs::path baseDir = !ownerLayerPath.empty() ? fs::path(ownerLayerPath).parent_path() : fs::path(rootLayerPath).parent_path();
            return NormalizePathKey((baseDir / parsed).string());
        }

        bool IsPrimPayloadLoaded(const std::string &primPath) const
        {
            std::string cur = primPath;
            while (!cur.empty()) {
                if (const auto it = payloadLoadRules.find(cur); it != payloadLoadRules.end()) {
                    return it->second;
                }
                cur = ParentPrimPath(cur);
            }
            return loadPolicy == SceneLoadPolicy::LOAD_ALL;
        }

        void ResolveListOps(const std::vector<std::pair<SceneReferenceListOp, std::string>> &listOps,
                            std::vector<SceneReference>                                     &outRefs,
                            std::vector<std::string>                                        &outOwnerLayers) const
        {
            outRefs.clear();
            outOwnerLayers.clear();
            if (listOps.empty()) {
                return;
            }
            struct RefEntry {
                SceneReference ref;
                std::string    ownerLayer;
                std::string    resolvedAsset;
            };
            const auto sameEntry = [](const RefEntry &a, const RefEntry &b) {
                return a.resolvedAsset == b.resolvedAsset && a.ref.primPath == b.ref.primPath;
            };
            std::vector<RefEntry> composed;
            // Apply ListOps weakest -> strongest per OpenUSD SdfListOp semantics.
            for (auto it = listOps.rbegin(); it != listOps.rend(); ++it) {
                const auto &[op, owner] = *it;
                if (op.explicitMode) {
                    composed.clear();
                    for (const auto &r : op.explicitItems) {
                        RefEntry e{r, owner, ResolveRelative(owner, r.asset)};
                        if (std::find_if(composed.begin(), composed.end(), [&](const RefEntry &x) { return sameEntry(x, e); }) == composed.end()) {
                            composed.push_back(std::move(e));
                        }
                    }
                    continue;
                }
                for (const auto &del : op.deleteItems) {
                    const std::string delResolved = ResolveRelative(owner, del.asset);
                    std::erase_if(composed, [&](const RefEntry &e) {
                        const bool sameAsset = (e.ref.asset == del.asset) || (!delResolved.empty() && e.resolvedAsset == delResolved);
                        return sameAsset && (del.primPath.empty() || e.ref.primPath == del.primPath);
                    });
                }
                std::vector<RefEntry> prepended;
                for (const auto &r : op.prependItems) {
                    RefEntry e{r, owner, ResolveRelative(owner, r.asset)};
                    std::erase_if(composed, [&](const RefEntry &x) { return sameEntry(x, e); });
                    if (std::find_if(prepended.begin(), prepended.end(), [&](const RefEntry &x) { return sameEntry(x, e); }) == prepended.end()) {
                        prepended.push_back(std::move(e));
                    }
                }
                if (!prepended.empty()) {
                    composed.insert(composed.begin(), std::make_move_iterator(prepended.begin()), std::make_move_iterator(prepended.end()));
                }
                for (const auto &r : op.appendItems) {
                    RefEntry e{r, owner, ResolveRelative(owner, r.asset)};
                    if (std::find_if(composed.begin(), composed.end(), [&](const RefEntry &x) { return sameEntry(x, e); }) == composed.end()) {
                        composed.push_back(std::move(e));
                    }
                }
            }
            outRefs.reserve(composed.size());
            outOwnerLayers.reserve(composed.size());
            for (auto &e : composed) {
                outRefs.push_back(std::move(e.ref));
                outOwnerLayers.push_back(std::move(e.ownerLayer));
            }
        }

        void ResolveDraftReferences(PrimDraft &draft) const
        {
            ResolveListOps(draft.referenceListOps, draft.references, draft.referenceOwnerLayers);
            ResolveListOps(draft.payloadListOps, draft.payloads, draft.payloadOwnerLayers);
        }

        LayerRecord *FindLocalLayer(const std::string &pathOrRel)
        {
            if (pathOrRel.empty()) {
                return nullptr;
            }
            if (const auto it = localLayers.find(pathOrRel); it != localLayers.end()) {
                return &it->second;
            }
            const std::string norm = NormalizePathKey(pathOrRel);
            if (const auto it = localLayers.find(norm); it != localLayers.end()) {
                return &it->second;
            }
            if (!rootLayerPath.empty()) {
                const std::string relNorm = NormalizePathKey((fs::path(rootLayerPath).parent_path() / pathOrRel).string());
                if (const auto it = localLayers.find(relNorm); it != localLayers.end()) {
                    return &it->second;
                }
            }
            return nullptr;
        }

        const LayerRecord *FindLocalLayer(const std::string &pathOrRel) const
        {
            return const_cast<Impl *>(this)->FindLocalLayer(pathOrRel);
        }

        LayerRecord *EditLayer()
        {
            if (auto *rec = FindLocalLayer(editLayerPath)) {
                return rec;
            }
            return FindLocalLayer(rootLayerPath);
        }

        const LayerRecord *EditLayer() const
        {
            if (const auto *rec = FindLocalLayer(editLayerPath)) {
                return rec;
            }
            return FindLocalLayer(rootLayerPath);
        }

        bool IsMutedInSession(const std::string &canonicalLayerPath) const
        {
            if (canonicalLayerPath.empty() || canonicalLayerPath == rootLayerPath) {
                return false;
            }
            return sessionMutedLayers.contains(canonicalLayerPath);
        }

        SceneStatus EnsureLayerLoaded(const std::string &canonicalPath, bool isLocal, const SceneLayerData *&outData)
        {
            auto &pool = isLocal ? localLayers : referencedLayers;
            if (const auto it = pool.find(canonicalPath); it != pool.end()) {
                outData = &it->second.data;
                return {};
            }
            if (!isLocal) {
                if (const auto lit = localLayers.find(canonicalPath); lit != localLayers.end()) {
                    outData = &lit->second.data;
                    return {};
                }
            }
            LayerRecord rec;
            rec.path = canonicalPath;
            if (const auto status = LoadSceneLayerFile(canonicalPath, rec.data); !status) {
                return status;
            }
            SerializeSceneLayerJson(rec.data, rec.diskSerialized, true);
            auto [inserted, ok] = pool.emplace(canonicalPath, std::move(rec));
            (void)ok;
            outData = &inserted->second.data;
            return {};
        }

        SceneStatus CollectLayerStackRecursive(const std::string                &layerPath,
                                               bool                              isLocal,
                                               bool                              respectRootMute,
                                               uint32_t                          depth,
                                               std::unordered_set<std::string>  &visiting,
                                               std::vector<std::string>         &outOrderedPaths)
        {
            if (depth > MAX_COMPOSITION_DEPTH) {
                return {SceneError::COMPOSITION_FAILED, layerPath, "Scene sublayer nesting exceeds maximum depth"};
            }
            if (!visiting.insert(layerPath).second) {
                return {SceneError::COMPOSITION_FAILED, layerPath, "Cyclic sublayer reference detected"};
            }
            const SceneLayerData *data = nullptr;
            if (const auto status = EnsureLayerLoaded(layerPath, isLocal, data); !status) {
                visiting.erase(layerPath);
                return status;
            }
            if (!respectRootMute || !IsMutedInSession(layerPath)) {
                outOrderedPaths.push_back(layerPath);
            }
            const std::vector<std::string> subs = data->subLayers;
            for (const auto &subRel : subs) {
                const std::string subAbs = ResolveRelative(layerPath, subRel);
                if (subAbs.empty()) {
                    visiting.erase(layerPath);
                    return {SceneError::NOT_FOUND, subRel, "Could not resolve sublayer path"};
                }
                if (const auto status = CollectLayerStackRecursive(subAbs, isLocal, respectRootMute, depth + 1, visiting, outOrderedPaths); !status) {
                    visiting.erase(layerPath);
                    return status;
                }
            }
            visiting.erase(layerPath);
            return {};
        }

        const SceneLayerData *LookupLoadedLayer(const std::string &canonicalPath) const
        {
            if (const auto it = localLayers.find(canonicalPath); it != localLayers.end()) {
                return &it->second.data;
            }
            if (const auto it = referencedLayers.find(canonicalPath); it != referencedLayers.end()) {
                return &it->second.data;
            }
            return nullptr;
        }

        SceneStatus ComposeStageFile(const std::string                        &rootPath,
                                     bool                                      isLocal,
                                     uint32_t                                  refDepth,
                                     std::unordered_set<std::string>          &activeRefChain,
                                     std::unordered_map<std::string, CachedStageCompose> &composeCache,
                                     std::vector<std::string>                 &outStackPaths,
                                     std::map<std::string, PrimDraft>         &outDrafts,
                                     std::map<std::string, ComposedPrim>      &outPrims,
                                     std::map<std::string, ComposedSubSystemConfig> &outConfigs)
        {
            if (refDepth > MAX_COMPOSITION_DEPTH) {
                return {SceneError::COMPOSITION_FAILED, rootPath, "Prefab reference nesting exceeds maximum depth"};
            }
            if (!activeRefChain.insert(rootPath).second) {
                return {SceneError::COMPOSITION_FAILED, rootPath, "Cyclic Prefab reference detected"};
            }
            if (!isLocal) {
                if (const auto cachedIt = composeCache.find(rootPath); cachedIt != composeCache.end()) {
                    outStackPaths = cachedIt->second.stackPaths;
                    outDrafts     = cachedIt->second.drafts;
                    outPrims      = cachedIt->second.prims;
                    outConfigs    = cachedIt->second.configs;
                    activeRefChain.erase(rootPath);
                    return {};
                }
            }

            std::unordered_set<std::string> subVisiting;
            if (const auto status = CollectLayerStackRecursive(rootPath, isLocal, isLocal, 0, subVisiting, outStackPaths); !status) {
                activeRefChain.erase(rootPath);
                return status;
            }

            std::map<std::string, PrimDraft>   drafts;
            std::map<std::string, ConfigDraft> configDrafts;

            // Transient SessionLayer is stronger than RootLayer (OpenUSD Stage session layer semantics).
            if (isLocal) {
                for (const auto &[primPath, spec] : sessionLayer.prims) {
                    ApplyPrimSpecWeaker(drafts[primPath], spec, "<session>", false, false);
                }
                for (const auto &[cfgName, cfgSpec] : sessionLayer.worldConfig) {
                    ApplyConfigSpecWeaker(configDrafts[cfgName], cfgSpec);
                }
            }

            for (const auto &lp : outStackPaths) {
                const auto *layer = LookupLoadedLayer(lp);
                if (!layer) {
                    continue;
                }
                for (const auto &[primPath, spec] : layer->prims) {
                    ApplyPrimSpecWeaker(drafts[primPath], spec, lp, false, true);
                }
                for (const auto &[cfgName, cfgSpec] : layer->worldConfig) {
                    ApplyConfigSpecWeaker(configDrafts[cfgName], cfgSpec);
                }
            }

            // Evaluate reference and payload ListOps, then expand LIVRPS References (R) followed by loaded Payloads (P).
            std::vector<std::string> pathsWithRefs;
            std::vector<std::string> pathsWithPayloads;
            for (auto &[primPath, draft] : drafts) {
                ResolveDraftReferences(draft);
                if (!draft.references.empty()) {
                    pathsWithRefs.push_back(primPath);
                }
                if (!draft.payloads.empty()) {
                    pathsWithPayloads.push_back(primPath);
                }
            }

            const auto expandArcs = [&](const std::string                 &arcPrimPath,
                                        const std::vector<SceneReference> &arcs,
                                        const std::vector<std::string>    &owners,
                                        bool                               isPayloadArc) -> SceneStatus {
                for (size_t i = 0; i < arcs.size(); ++i) {
                    const auto       &ref        = arcs[i];
                    const std::string ownerLayer = i < owners.size() ? owners[i] : rootPath;
                    const std::string refAbs     = ResolveRelative(ownerLayer, ref.asset);
                    if (refAbs.empty()) {
                        return {SceneError::NOT_FOUND, ref.asset,
                                isPayloadArc ? "Payload asset path could not be resolved" : "Referenced Prefab path could not be resolved"};
                    }
                    std::vector<std::string>                       refStack;
                    std::map<std::string, PrimDraft>               refDrafts;
                    std::map<std::string, ComposedPrim>            refPrims;
                    std::map<std::string, ComposedSubSystemConfig> refConfigs;
                    if (const auto status =
                            ComposeStageFile(refAbs, false, refDepth + 1, activeRefChain, composeCache, refStack, refDrafts, refPrims, refConfigs);
                        !status) {
                        return status;
                    }
                    const auto       *refRootLayer = LookupLoadedLayer(refAbs);
                    const std::string targetRoot =
                        !ref.primPath.empty() ? ref.primPath : (refRootLayer && !refRootLayer->defaultPrim.empty() ? refRootLayer->defaultPrim : WORLD_ROOT_PATH);

                    if (const auto rootIt = refPrims.find(targetRoot); rootIt != refPrims.end()) {
                        MergeComposedPrimWeaker(drafts[arcPrimPath], rootIt->second, !isPayloadArc, isPayloadArc);
                    } else if (const auto draftIt = refDrafts.find(targetRoot); draftIt != refDrafts.end() && draftIt->second.defined) {
                        drafts[arcPrimPath].defined = true;
                    }

                    bool matchedAny = refPrims.contains(targetRoot) || refDrafts.contains(targetRoot);
                    for (const auto &[childPath, childPrim] : refPrims) {
                        if (!IsPrimPathDescendantOf(childPath, targetRoot)) {
                            continue;
                        }
                        matchedAny = true;
                        const std::string suffix     = childPath.substr(targetRoot.size());
                        const std::string mappedPath = arcPrimPath + suffix;
                        MergeComposedPrimWeaker(drafts[mappedPath], childPrim, !isPayloadArc, isPayloadArc);
                    }
                    if (!matchedAny) {
                        return {SceneError::NOT_FOUND, ref.asset + ":" + targetRoot,
                                isPayloadArc ? "Payload target prim does not exist" : "Referenced target prim does not exist in Prefab"};
                    }
                }
                return {};
            };

            for (const auto &refPrimPath : pathsWithRefs) {
                const auto refs   = drafts[refPrimPath].references;
                const auto owners = drafts[refPrimPath].referenceOwnerLayers;
                if (const auto status = expandArcs(refPrimPath, refs, owners, false); !status) {
                    activeRefChain.erase(rootPath);
                    return status;
                }
            }
            for (const auto &payloadPrimPath : pathsWithPayloads) {
                if (isLocal && !IsPrimPayloadLoaded(payloadPrimPath)) {
                    continue;
                }
                const auto payloads = drafts[payloadPrimPath].payloads;
                const auto owners   = drafts[payloadPrimPath].payloadOwnerLayers;
                if (const auto status = expandArcs(payloadPrimPath, payloads, owners, true); !status) {
                    activeRefChain.erase(rootPath);
                    return status;
                }
            }

            // Determine inactive prim subtrees so deactivated parents hide their entire descendant hierarchy.
            std::set<std::string> inactiveRoots;
            for (const auto &[primPath, draft] : drafts) {
                if (draft.active.has_value() && !*draft.active) {
                    inactiveRoots.insert(primPath);
                }
            }
            const auto isInactive = [&](const std::string &p) -> bool {
                if (inactiveRoots.contains(p)) {
                    return true;
                }
                for (const auto &dead : inactiveRoots) {
                    if (IsPrimPathDescendantOf(p, dead)) {
                        return true;
                    }
                }
                return false;
            };

            const auto *editRec = isLocal ? EditLayer() : nullptr;

            for (const auto &[primPath, draft] : drafts) {
                if (!draft.defined || isInactive(primPath)) {
                    continue;
                }
                ComposedPrim prim;
                prim.path              = primPath;
                const std::string par  = ParentPrimPath(primPath);
                prim.parentPath        = (par.empty() || par == WORLD_ROOT_PATH) ? std::string{} : par;
                prim.typeName          = draft.typeName.empty() ? "Actor" : draft.typeName;
                prim.name              = (draft.displayName.has_value() && !draft.displayName->empty()) ? *draft.displayName : PrimLeafName(primPath);
                prim.uuid              = (draft.uuid.has_value() && *draft.uuid) ? *draft.uuid : DeriveDeterministicPrimUuid(primPath);
                prim.active            = true;
                prim.fromReference     = draft.fromReference;
                prim.fromPayload       = draft.fromPayload;
                prim.hasPayloads       = !draft.payloads.empty();
                prim.payloadLoaded     = !draft.payloads.empty() && (!isLocal || IsPrimPayloadLoaded(primPath));
                prim.definingLayerPath = draft.definingLayerPath;
                prim.references        = draft.references;
                prim.payloads          = draft.payloads;
                prim.streamingCell     = draft.streamingCell;

                prim.transform.hasTranslate = draft.translate.has_value();
                prim.transform.hasOrient    = draft.orient.has_value();
                prim.transform.hasScale     = draft.scale.has_value();
                if (draft.translate.has_value()) {
                    prim.transform.local.translation = *draft.translate;
                }
                if (draft.orient.has_value()) {
                    prim.transform.local.rotation = *draft.orient;
                }
                if (draft.scale.has_value()) {
                    prim.transform.local.scale = *draft.scale;
                }
                if (editRec) {
                    if (const auto eit = editRec->data.prims.find(primPath); eit != editRec->data.prims.end()) {
                        prim.transform.translateAuthoredInEdit = eit->second.transform.translate.has_value();
                        prim.transform.orientAuthoredInEdit    = eit->second.transform.orient.has_value();
                        prim.transform.scaleAuthoredInEdit     = eit->second.transform.scale.has_value();
                    }
                }

                for (const auto &[compName, presOpt] : draft.componentPresent) {
                    const bool present = presOpt.value_or(true);
                    if (!present) {
                        continue;
                    }
                    const auto fit = draft.componentFields.find(compName);
                    prim.components.emplace(compName, fit != draft.componentFields.end() ? fit->second : SceneValueObject{});
                }
                for (const auto &[compName, fields] : draft.componentFields) {
                    if (!draft.componentPresent.contains(compName)) {
                        prim.components.emplace(compName, fields);
                    }
                }
                outPrims.emplace(primPath, std::move(prim));
            }

            for (const auto &[cfgName, draft] : configDrafts) {
                const bool present = draft.present.value_or(!draft.fields.empty() || draft.enabled.has_value());
                if (!present) {
                    continue;
                }
                ComposedSubSystemConfig cfg;
                cfg.name    = cfgName;
                cfg.enabled = draft.enabled.value_or(true);
                cfg.fields  = draft.fields;
                outConfigs.emplace(cfgName, std::move(cfg));
            }

            outDrafts = std::move(drafts);
            if (!isLocal) {
                composeCache.emplace(rootPath, CachedStageCompose{outStackPaths, outDrafts, outPrims, outConfigs});
            }
            activeRefChain.erase(rootPath);
            return {};
        }

        SceneStatus Recompose(bool forceFullResync, bool emitNotice)
        {
            std::vector<std::string>                            nextOrder;
            std::map<std::string, PrimDraft>                    nextDrafts;
            std::map<std::string, ComposedPrim>                 nextPrims;
            std::map<std::string, ComposedSubSystemConfig>      nextConfigs;
            std::unordered_set<std::string>                     activeRefChain;
            std::unordered_map<std::string, CachedStageCompose> composeCache;

            if (const auto status =
                    ComposeStageFile(rootLayerPath, true, 0, activeRefChain, composeCache, nextOrder, nextDrafts, nextPrims, nextConfigs);
                !status) {
                return status;
            }

            // Compute minimal incremental SceneChangeList by diffing previous vs next composed state.
            SceneChangeList changes;
            changes.fullResync = forceFullResync;
            if (!forceFullResync) {
                if (nextConfigs.size() != composedConfigs.size()) {
                    changes.worldConfigChanged = true;
                } else {
                    for (const auto &[k, v] : nextConfigs) {
                        const auto prevIt = composedConfigs.find(k);
                        if (prevIt == composedConfigs.end() || prevIt->second.enabled != v.enabled || prevIt->second.fields != v.fields) {
                            changes.worldConfigChanged = true;
                            break;
                        }
                    }
                }
                for (const auto &[path, prim] : composedPrims) {
                    if (path == WORLD_ROOT_PATH) {
                        continue;
                    }
                    if (!nextPrims.contains(path)) {
                        changes.removedPrims.push_back(path);
                    }
                }
                for (const auto &[path, prim] : nextPrims) {
                    if (path == WORLD_ROOT_PATH) {
                        continue;
                    }
                    const auto prevIt = composedPrims.find(path);
                    if (prevIt == composedPrims.end()) {
                        changes.addedPrims.push_back(path);
                        continue;
                    }
                    const auto &prev = prevIt->second;
                    if (prev.parentPath != prim.parentPath || prev.uuid != prim.uuid) {
                        changes.fullResync = true;
                        break;
                    }
                    if (prev.name != prim.name) {
                        changes.renamedPrims.push_back(path);
                    }
                    if (!SameVec3(prev.transform.local.translation, prim.transform.local.translation) ||
                        !SameQuat(prev.transform.local.rotation, prim.transform.local.rotation) ||
                        !SameVec3(prev.transform.local.scale, prim.transform.local.scale)) {
                        changes.transformChangedPrims.push_back(path);
                    }
                    for (const auto &[compName, prevFields] : prev.components) {
                        if (!prim.components.contains(compName)) {
                            changes.componentChanges.push_back({path, compName, true});
                        }
                    }
                    for (const auto &[compName, nextFields] : prim.components) {
                        const auto pComp = prev.components.find(compName);
                        if (pComp == prev.components.end() || pComp->second != nextFields) {
                            changes.componentChanges.push_back({path, compName, false});
                        }
                    }
                }
            }

            localLayerOrder = std::move(nextOrder);
            composedDrafts  = std::move(nextDrafts);
            composedPrims   = std::move(nextPrims);
            composedConfigs = std::move(nextConfigs);

            uuidToPath.clear();
            for (const auto &[path, prim] : composedPrims) {
                if (path != WORLD_ROOT_PATH && prim.uuid) {
                    uuidToPath.emplace(prim.uuid, path);
                }
            }

            if (emitNotice && changeCallback && !changes.Empty()) {
                changeCallback(changes);
            }
            return {};
        }

        std::string SelectDefaultEditLayer() const
        {
            const auto *root = FindLocalLayer(rootLayerPath);
            if (!root) {
                return rootLayerPath;
            }
            if (root->data.role == LayerRole::ASSEMBLY && !root->data.subLayers.empty() && root->data.prims.empty()) {
                for (const auto &subRel : root->data.subLayers) {
                    const std::string subAbs = ResolveRelative(rootLayerPath, subRel);
                    if (!subAbs.empty() && !IsMutedInSession(subAbs) && localLayers.contains(subAbs)) {
                        return subAbs;
                    }
                }
            }
            return rootLayerPath;
        }

        std::string UniqueChildName(const std::string &parentPath, const std::string &desired) const
        {
            const std::string base = SanitizePrimName(desired);
            const auto        exists = [&](const std::string &candidatePath) {
                if (composedPrims.contains(candidatePath)) {
                    return true;
                }
                if (const auto *edit = EditLayer()) {
                    return edit->data.prims.contains(candidatePath);
                }
                return false;
            };
            if (!exists(JoinPrimPath(parentPath, base))) {
                return base;
            }
            for (uint32_t suffix = 1; suffix < 100000; ++suffix) {
                const std::string cand = base + "_" + std::to_string(suffix);
                if (!exists(JoinPrimPath(parentPath, cand))) {
                    return cand;
                }
            }
            return base + "_" + Uuid::Create().ToString().substr(0, 8);
        }

        void CollectReferencedFilesRecursive(const std::string               &layerPath,
                                             std::unordered_set<std::string> &visited,
                                             std::vector<std::string>        &outPaths) const
        {
            if (!visited.insert(layerPath).second) {
                return;
            }
            const auto *layer = LookupLoadedLayer(layerPath);
            if (!layer) {
                if (layerPath != rootLayerPath) {
                    outPaths.push_back(layerPath);
                }
                return;
            }
            if (layerPath != rootLayerPath) {
                outPaths.push_back(layerPath);
            }
            for (const auto &subRel : layer->subLayers) {
                const std::string subAbs = ResolveRelative(layerPath, subRel);
                if (!subAbs.empty()) {
                    CollectReferencedFilesRecursive(subAbs, visited, outPaths);
                }
            }
            for (const auto &[primPath, spec] : layer->prims) {
                (void)primPath;
                const auto visitList = [&](const std::vector<SceneReference> &refs) {
                    for (const auto &ref : refs) {
                        const std::string refAbs = ResolveRelative(layerPath, ref.asset);
                        if (!refAbs.empty()) {
                            CollectReferencedFilesRecursive(refAbs, visited, outPaths);
                        }
                    }
                };
                visitList(spec.references.explicitItems);
                visitList(spec.references.prependItems);
                visitList(spec.references.appendItems);
                visitList(spec.payloads.explicitItems);
                visitList(spec.payloads.prependItems);
                visitList(spec.payloads.appendItems);
            }
        }
    };

    SceneStage::SceneStage(std::unique_ptr<Impl> value) : impl(std::move(value)) {}
    SceneStage::~SceneStage() = default;

    SceneStatus SceneStage::Create(const std::string &filePath, std::unique_ptr<SceneStage> &out, bool createBaseLayer)
    {
        if (filePath.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Scene file path is empty"};
        }
        const std::string rootNorm = NormalizePathKey(filePath);
        auto              state    = std::make_unique<Impl>();
        state->rootLayerPath       = rootNorm;

        if (createBaseLayer) {
            const std::string stem        = SanitizePrimName(fs::path(rootNorm).stem().string());
            const std::string baseRelPath = "layers/" + stem + "/base.layer.world";
            const std::string baseAbsPath = NormalizePathKey((fs::path(rootNorm).parent_path() / baseRelPath).string());

            SceneLayerData baseData = MakeEmptySubLayer();
            ScenePrimSpec  worldSpec;
            worldSpec.specifier = PrimSpecifier::DEF;
            worldSpec.typeName  = "Scope";
            baseData.prims.emplace(WORLD_ROOT_PATH, std::move(worldSpec));

            SceneLayerData rootData = MakeAssemblyRootLayer(baseRelPath);

            if (const auto s = SaveSceneLayerFileAtomic(baseAbsPath, baseData); !s) {
                return s;
            }
            if (const auto s = SaveSceneLayerFileAtomic(rootNorm, rootData); !s) {
                return s;
            }

            LayerRecord rootRec{rootNorm, std::move(rootData), false, false, {}};
            SerializeSceneLayerJson(rootRec.data, rootRec.diskSerialized, true);
            LayerRecord baseRec{baseAbsPath, std::move(baseData), false, false, {}};
            SerializeSceneLayerJson(baseRec.data, baseRec.diskSerialized, true);

            state->localLayers.emplace(rootNorm, std::move(rootRec));
            state->localLayers.emplace(baseAbsPath, std::move(baseRec));
            state->editLayerPath = baseAbsPath;
        } else {
            SceneLayerData rootData = MakeAssemblyRootLayer({});
            ScenePrimSpec  worldSpec;
            worldSpec.specifier = PrimSpecifier::DEF;
            worldSpec.typeName  = "Scope";
            rootData.prims.emplace(WORLD_ROOT_PATH, std::move(worldSpec));
            if (const auto s = SaveSceneLayerFileAtomic(rootNorm, rootData); !s) {
                return s;
            }
            LayerRecord rootRec{rootNorm, std::move(rootData), false, false, {}};
            SerializeSceneLayerJson(rootRec.data, rootRec.diskSerialized, true);
            state->localLayers.emplace(rootNorm, std::move(rootRec));
            state->editLayerPath = rootNorm;
        }

        if (const auto s = state->Recompose(true, false); !s) {
            return s;
        }
        out = std::unique_ptr<SceneStage>(new SceneStage(std::move(state)));
        return {};
    }

    SceneStatus SceneStage::CreatePrefab(const std::string &filePath, const std::string &rootPrimName, std::unique_ptr<SceneStage> &out)
    {
        if (filePath.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Prefab file path is empty"};
        }
        const std::string rootNorm = NormalizePathKey(filePath);
        const std::string rootPath =
            rootPrimName.empty() ? std::string(WORLD_ROOT_PATH) : ("/" + SanitizePrimName(rootPrimName));

        SceneLayerData prefabData = MakeEmptyPrefabLayer(rootPath);
        ScenePrimSpec  rootSpec;
        rootSpec.specifier = PrimSpecifier::DEF;
        rootSpec.typeName  = "Actor";
        prefabData.prims.emplace(rootPath, std::move(rootSpec));

        if (const auto s = SaveSceneLayerFileAtomic(rootNorm, prefabData); !s) {
            return s;
        }
        auto state           = std::make_unique<Impl>();
        state->rootLayerPath = rootNorm;
        state->editLayerPath = rootNorm;
        LayerRecord rec{rootNorm, std::move(prefabData), false, false, {}};
        SerializeSceneLayerJson(rec.data, rec.diskSerialized, true);
        state->localLayers.emplace(rootNorm, std::move(rec));
        if (const auto s = state->Recompose(true, false); !s) {
            return s;
        }
        out = std::unique_ptr<SceneStage>(new SceneStage(std::move(state)));
        return {};
    }

    SceneStatus SceneStage::Open(const std::string &filePath, std::unique_ptr<SceneStage> &out, SceneLoadPolicy loadPolicy)
    {
        if (filePath.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Scene file path is empty"};
        }
        if (static_cast<uint32_t>(loadPolicy) >= static_cast<uint32_t>(SceneLoadPolicy::END)) {
            return {SceneError::INVALID_INPUT, filePath, "Invalid scene load policy"};
        }
        std::error_code ec;
        if (!fs::is_regular_file(filePath, ec) || ec) {
            return {SceneError::NOT_FOUND, filePath, "Scene file does not exist"};
        }
        const std::string rootNorm = NormalizePathKey(filePath);
        auto              state    = std::make_unique<Impl>();
        state->rootLayerPath       = rootNorm;
        state->loadPolicy          = loadPolicy;
        const SceneLayerData *loaded = nullptr;
        if (const auto s = state->EnsureLayerLoaded(rootNorm, true, loaded); !s) {
            return s;
        }
        // Pre-select default edit layer before the initial compose so Open composes once instead of twice.
        if (loaded && loaded->role == LayerRole::ASSEMBLY && !loaded->subLayers.empty() && loaded->prims.empty()) {
            const std::string firstSub = state->ResolveRelative(rootNorm, loaded->subLayers.front());
            if (!firstSub.empty()) {
                const SceneLayerData *subLoaded = nullptr;
                (void)state->EnsureLayerLoaded(firstSub, true, subLoaded);
            }
        }
        state->editLayerPath = state->SelectDefaultEditLayer();
        if (const auto s = state->Recompose(true, false); !s) {
            return s;
        }
        const std::string resolvedEdit = state->SelectDefaultEditLayer();
        if (resolvedEdit != state->editLayerPath) {
            state->editLayerPath = resolvedEdit;
            if (const auto s = state->Recompose(true, false); !s) {
                return s;
            }
        }
        out = std::unique_ptr<SceneStage>(new SceneStage(std::move(state)));
        return {};
    }

    SceneStatus SceneStage::CreateInMemory(const std::string &identifier, std::unique_ptr<SceneStage> &out)
    {
        const std::string id = identifier.empty() ? "memory.world" : identifier;
        auto              state = std::make_unique<Impl>();
        state->rootLayerPath    = id;
        state->editLayerPath    = id;

        SceneLayerData rootData = MakeEmptySubLayer();
        ScenePrimSpec  worldSpec;
        worldSpec.specifier = PrimSpecifier::DEF;
        worldSpec.typeName  = "Scope";
        rootData.prims.emplace(WORLD_ROOT_PATH, std::move(worldSpec));

        state->localLayers.emplace(id, LayerRecord{id, std::move(rootData), false, true, {}});
        if (const auto s = state->Recompose(true, false); !s) {
            return s;
        }
        out = std::unique_ptr<SceneStage>(new SceneStage(std::move(state)));
        return {};
    }

    SceneStatus SceneStage::Save()
    {
        for (auto &[path, rec] : impl->localLayers) {
            if (!rec.inMemory && rec.dirty) {
                if (const auto s = SaveSceneLayerFileAtomic(path, rec.data); !s) {
                    return s;
                }
                SerializeSceneLayerJson(rec.data, rec.diskSerialized, true);
                rec.dirty = false;
            }
        }
        return {};
    }

    SceneStatus SceneStage::SaveEditLayer()
    {
        auto *rec = impl->EditLayer();
        if (!rec || rec->inMemory) {
            return {SceneError::UNSUPPORTED, {}, "Active edit layer is in-memory"};
        }
        if (!rec->dirty) {
            return {};
        }
        if (const auto s = SaveSceneLayerFileAtomic(rec->path, rec->data); !s) {
            return s;
        }
        SerializeSceneLayerJson(rec->data, rec->diskSerialized, true);
        rec->dirty = false;
        return {};
    }

    bool SceneStage::IsDirty() const
    {
        for (const auto &[path, rec] : impl->localLayers) {
            (void)path;
            if (rec.dirty) {
                return true;
            }
        }
        return false;
    }

    std::string SceneStage::GetRootLayerPath() const
    {
        return impl->rootLayerPath;
    }

    std::vector<std::string> SceneStage::GetSubLayers() const
    {
        const auto *root = impl->FindLocalLayer(impl->rootLayerPath);
        return root ? root->data.subLayers : std::vector<std::string>{};
    }

    std::vector<std::string> SceneStage::GetLocalLayerPaths() const
    {
        std::vector<std::string> paths;
        const auto              *root = impl->FindLocalLayer(impl->rootLayerPath);
        if (!root) {
            return paths;
        }
        paths.push_back(impl->rootLayerPath);
        for (const auto &subRel : root->data.subLayers) {
            const std::string subAbs = impl->ResolveRelative(impl->rootLayerPath, subRel);
            if (!subAbs.empty() && std::find(paths.begin(), paths.end(), subAbs) == paths.end()) {
                paths.push_back(subAbs);
            }
        }
        return paths;
    }

    SceneStatus SceneStage::AddSubLayer(const std::string &relativePath, bool createIfMissing)
    {
        std::string normalized;
        if (!NormalizeRelativeSubLayerPath(relativePath, normalized)) {
            return {SceneError::INVALID_INPUT, relativePath, "Sublayer path must be a relative path inside the scene directory"};
        }
        auto *root = impl->FindLocalLayer(impl->rootLayerPath);
        if (!root || root->inMemory) {
            return {SceneError::UNSUPPORTED, normalized, "Sublayers require a file-backed root layer"};
        }

        const std::string fullPath = NormalizePathKey((fs::path(impl->rootLayerPath).parent_path() / normalized).string());
        std::error_code   ec;
        if (!fs::exists(fullPath, ec)) {
            if (!createIfMissing) {
                return {SceneError::NOT_FOUND, fullPath, "Sublayer file does not exist"};
            }
            const SceneLayerData emptySub = MakeEmptySubLayer();
            if (const auto s = SaveSceneLayerFileAtomic(fullPath, emptySub); !s) {
                return s;
            }
        }

        auto &subs = root->data.subLayers;
        if (std::find(subs.begin(), subs.end(), normalized) == subs.end()) {
            subs.insert(subs.begin(), normalized);
            root->dirty = true;
        }
        return impl->Recompose(true, true);
    }

    SceneStatus SceneStage::RemoveSubLayer(const std::string &relativePath)
    {
        auto *root = impl->FindLocalLayer(impl->rootLayerPath);
        if (!root) {
            return {SceneError::NOT_FOUND, relativePath, "Root layer not found"};
        }
        const std::string targetNorm = impl->ResolveRelative(impl->rootLayerPath, relativePath);
        auto             &subs       = root->data.subLayers;
        const auto        it         = std::find_if(subs.begin(), subs.end(), [&](const std::string &entry) {
            return entry == relativePath || impl->ResolveRelative(impl->rootLayerPath, entry) == targetNorm;
        });
        if (it == subs.end()) {
            return {SceneError::NOT_FOUND, relativePath, "Sublayer is not listed on the root layer"};
        }
        const std::string removedAbs = impl->ResolveRelative(impl->rootLayerPath, *it);
        subs.erase(it);
        impl->sessionMutedLayers.erase(removedAbs);
        root->dirty = true;
        if (impl->editLayerPath == removedAbs) {
            impl->editLayerPath = impl->SelectDefaultEditLayer();
        }
        return impl->Recompose(true, true);
    }

    SceneStatus SceneStage::ReorderSubLayer(const std::string &relativePath, size_t newIndex)
    {
        auto *root = impl->FindLocalLayer(impl->rootLayerPath);
        if (!root) {
            return {SceneError::NOT_FOUND, relativePath, "Root layer not found"};
        }
        auto      &subs       = root->data.subLayers;
        const auto targetNorm = impl->ResolveRelative(impl->rootLayerPath, relativePath);
        const auto it         = std::find_if(subs.begin(), subs.end(), [&](const std::string &entry) {
            return entry == relativePath || impl->ResolveRelative(impl->rootLayerPath, entry) == targetNorm;
        });
        if (it == subs.end()) {
            return {SceneError::NOT_FOUND, relativePath, "Sublayer is not listed on the root layer"};
        }
        const std::string item = *it;
        subs.erase(it);
        const size_t clamped = std::min(newIndex, subs.size());
        subs.insert(subs.begin() + static_cast<std::ptrdiff_t>(clamped), item);
        root->dirty = true;
        return impl->Recompose(true, true);
    }

    SceneStatus SceneStage::SetLayerMuted(const std::string &layerPathOrRel, bool muted)
    {
        const auto *root = impl->FindLocalLayer(impl->rootLayerPath);
        if (!root) {
            return {SceneError::NOT_FOUND, layerPathOrRel, "Root layer not found"};
        }
        const std::string targetAbs = impl->ResolveRelative(impl->rootLayerPath, layerPathOrRel);
        if (targetAbs == impl->rootLayerPath) {
            return {SceneError::INVALID_INPUT, layerPathOrRel, "Cannot mute the root layer"};
        }
        bool knownSubLayer = false;
        for (const auto &subRel : root->data.subLayers) {
            if (subRel == layerPathOrRel || impl->ResolveRelative(impl->rootLayerPath, subRel) == targetAbs) {
                knownSubLayer = true;
                break;
            }
        }
        if (!knownSubLayer) {
            return {SceneError::NOT_FOUND, layerPathOrRel, "Layer is not a sublayer of this scene"};
        }
        const bool alreadyMuted = impl->sessionMutedLayers.contains(targetAbs);
        if (muted && !alreadyMuted) {
            impl->sessionMutedLayers.insert(targetAbs);
            if (impl->editLayerPath == targetAbs) {
                impl->editLayerPath = impl->SelectDefaultEditLayer();
            }
            return impl->Recompose(true, true);
        }
        if (!muted && alreadyMuted) {
            impl->sessionMutedLayers.erase(targetAbs);
            return impl->Recompose(true, true);
        }
        return {};
    }

    bool SceneStage::IsLayerMuted(const std::string &layerPathOrRel) const
    {
        const std::string targetAbs = impl->ResolveRelative(impl->rootLayerPath, layerPathOrRel);
        return impl->IsMutedInSession(targetAbs);
    }

    SceneStatus SceneStage::SetSessionTransform(const std::string &primPath, const Transform &local)
    {
        if (!IsFiniteTransform(local)) {
            return {SceneError::INVALID_INPUT, primPath, "Session transform contains non-finite or zero scale values"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto &spec               = impl->sessionLayer.prims[primPath];
        spec.specifier           = PrimSpecifier::OVER;
        spec.transform.translate = local.translation;
        spec.transform.orient    = local.rotation;
        spec.transform.scale     = local.scale;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ClearSessionTransform(const std::string &primPath)
    {
        const auto it = impl->sessionLayer.prims.find(primPath);
        if (it == impl->sessionLayer.prims.end()) {
            return {};
        }
        it->second.transform = {};
        if (it->second.Empty()) {
            impl->sessionLayer.prims.erase(it);
        }
        return impl->Recompose(false, true);
    }

    void SceneStage::ClearSessionLayer()
    {
        const bool hadAny = HasSessionOverrides();
        impl->sessionLayer.prims.clear();
        impl->sessionLayer.worldConfig.clear();
        impl->sessionMutedLayers.clear();
        if (hadAny) {
            (void)impl->Recompose(true, true);
        }
    }

    bool SceneStage::HasSessionOverrides() const
    {
        return !impl->sessionLayer.prims.empty() || !impl->sessionLayer.worldConfig.empty() || !impl->sessionMutedLayers.empty();
    }

    std::string SceneStage::GetEditTargetLayerPath() const
    {
        const auto *rec = impl->EditLayer();
        return rec ? rec->path : std::string{};
    }

    SceneStatus SceneStage::SetEditTargetLayer(const std::string &layerPath)
    {
        const auto *rec = impl->FindLocalLayer(layerPath);
        if (!rec) {
            return {SceneError::NOT_FOUND, layerPath, "Target layer is not in the local layer stack"};
        }
        impl->editLayerPath = rec->path;
        return impl->Recompose(false, false);
    }

    SceneStatus SceneStage::ReloadExternalChanges(SceneReloadResult &out)
    {
        out = {};
        for (auto &[path, rec] : impl->localLayers) {
            if (rec.inMemory) {
                continue;
            }
            if (rec.dirty) {
                out.skippedDirtyLayers.push_back(path);
                continue;
            }
            SceneLayerData reloaded;
            if (const auto s = LoadSceneLayerFile(path, reloaded); !s) {
                return s;
            }
            std::string serialized;
            SerializeSceneLayerJson(reloaded, serialized, true);
            if (serialized != rec.diskSerialized) {
                rec.data           = std::move(reloaded);
                rec.diskSerialized = std::move(serialized);
                out.changed        = true;
                out.reloadedLayers.push_back(path);
            }
        }
        // Reload referenced Prefabs cleanly as well.
        for (auto &[path, rec] : impl->referencedLayers) {
            SceneLayerData reloaded;
            if (const auto s = LoadSceneLayerFile(path, reloaded); !s) {
                return s;
            }
            std::string serialized;
            SerializeSceneLayerJson(reloaded, serialized, true);
            if (serialized != rec.diskSerialized) {
                rec.data           = std::move(reloaded);
                rec.diskSerialized = std::move(serialized);
                out.changed        = true;
                out.reloadedLayers.push_back(path);
            }
        }
        if (const auto s = impl->Recompose(true, out.changed); !s) {
            return s;
        }
        if (!impl->FindLocalLayer(impl->editLayerPath) || impl->IsMutedInSession(impl->editLayerPath)) {
            impl->editLayerPath = impl->SelectDefaultEditLayer();
            out.editLayerReset  = true;
        }
        return {};
    }

    void SceneStage::CollectAuxiliaryFilePaths(std::vector<std::string> &outAbsolutePaths) const
    {
        std::unordered_set<std::string> visited;
        impl->CollectReferencedFilesRecursive(impl->rootLayerPath, visited, outAbsolutePaths);
        std::sort(outAbsolutePaths.begin(), outAbsolutePaths.end());
        outAbsolutePaths.erase(std::unique(outAbsolutePaths.begin(), outAbsolutePaths.end()), outAbsolutePaths.end());
    }

    const SceneLayerData *SceneStage::GetRootLayerData() const
    {
        const auto *rec = impl->FindLocalLayer(impl->rootLayerPath);
        return rec ? &rec->data : nullptr;
    }

    const SceneLayerData *SceneStage::GetLayerData(const std::string &layerPath) const
    {
        const std::string norm = NormalizePathKey(layerPath);
        return impl->LookupLoadedLayer(norm.empty() ? layerPath : norm);
    }

    std::string SceneStage::ResolveLayerRelativePath(const std::string &ownerLayerPath, const std::string &relativePath) const
    {
        return impl->ResolveRelative(ownerLayerPath, relativePath);
    }

    void SceneStage::SetChangeCallback(ChangeCallback callback)
    {
        impl->changeCallback = std::move(callback);
    }

    std::vector<ComposedPrim> SceneStage::CollectPrims() const
    {
        std::vector<ComposedPrim> result;
        result.reserve(impl->composedPrims.size());
        for (const auto &[path, prim] : impl->composedPrims) {
            if (path == WORLD_ROOT_PATH) {
                continue;
            }
            result.push_back(prim);
        }
        return result;
    }

    std::vector<SceneStage::ComposedPrimSummary> SceneStage::CollectPrimSummaries() const
    {
        std::vector<ComposedPrimSummary> result;
        result.reserve(impl->composedPrims.size());
        for (const auto &[path, prim] : impl->composedPrims) {
            if (path == WORLD_ROOT_PATH) {
                continue;
            }
            result.push_back({prim.path, prim.name, prim.uuid});
        }
        return result;
    }

    SceneStatus SceneStage::ReadPrim(const std::string &primPath, ComposedPrim &out) const
    {
        const auto it = impl->composedPrims.find(primPath);
        if (it == impl->composedPrims.end()) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        out = it->second;
        return {};
    }

    std::string SceneStage::FindPrimPathByUuid(const Uuid &uuid) const
    {
        if (!uuid) {
            return {};
        }
        const auto it = impl->uuidToPath.find(uuid);
        return it == impl->uuidToPath.end() ? std::string{} : it->second;
    }

    bool SceneStage::HasPrimInWeakerOrReferencedLayers(const std::string &primPath) const
    {
        const auto it = impl->composedDrafts.find(primPath);
        if (it != impl->composedDrafts.end() && (it->second.fromReference || it->second.fromPayload)) {
            return true;
        }
        const auto *edit = impl->EditLayer();
        bool        passedEdit = false;
        for (const auto &lp : impl->localLayerOrder) {
            if (edit && lp == edit->path) {
                passedEdit = true;
                continue;
            }
            if (!passedEdit) {
                continue;
            }
            const auto *layer = impl->LookupLoadedLayer(lp);
            if (!layer) {
                continue;
            }
            if (const auto pit = layer->prims.find(primPath); pit != layer->prims.end() && pit->second.specifier == PrimSpecifier::DEF) {
                return true;
            }
        }
        return false;
    }

    bool SceneStage::IsPrimDefinedInEditLayer(const std::string &primPath) const
    {
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return false;
        }
        const auto it = edit->data.prims.find(primPath);
        return it != edit->data.prims.end() && it->second.specifier == PrimSpecifier::DEF;
    }

    SceneStatus SceneStage::ReadTransform(const std::string &primPath, ComposedTransform &out) const
    {
        const auto it = impl->composedPrims.find(primPath);
        if (it == impl->composedPrims.end()) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        out = it->second.transform;
        return {};
    }

    SceneStatus SceneStage::ReadWorldTransform(const std::string &primPath, Transform &out) const
    {
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        std::vector<std::string> chain;
        std::string              cur = primPath;
        while (!cur.empty() && cur != WORLD_ROOT_PATH) {
            const auto it = impl->composedPrims.find(cur);
            if (it == impl->composedPrims.end()) {
                break;
            }
            chain.push_back(cur);
            cur = it->second.parentPath;
        }
        Transform world = Transform::GetIdentity();
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            world = world * impl->composedPrims.at(*it).transform.local;
        }
        out = world;
        return {};
    }

    SceneStatus SceneStage::ReadTransformChannel(const std::string &primPath, TransformChannel channel, ScenePropertyOrigin &out) const
    {
        out = {};
        if (channel >= TransformChannel::END) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid TransformChannel"};
        }
        const auto dit = impl->composedDrafts.find(primPath);
        if (dit == impl->composedDrafts.end()) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        const auto &draft   = dit->second;
        const auto *editRec = impl->EditLayer();
        const auto  hasInEdit = [&](TransformChannel ch) -> bool {
            if (!editRec) {
                return false;
            }
            const auto pit = editRec->data.prims.find(primPath);
            if (pit == editRec->data.prims.end()) {
                return false;
            }
            if (ch == TransformChannel::TRANSLATE) {
                return pit->second.transform.translate.has_value();
            }
            if (ch == TransformChannel::ORIENT) {
                return pit->second.transform.orient.has_value();
            }
            return pit->second.transform.scale.has_value();
        };

        out.authoredInEditLayer = hasInEdit(channel);
        if (channel == TransformChannel::TRANSLATE && draft.translate.has_value()) {
            out.exists            = true;
            out.fromReference     = draft.translateFromRef;
            out.resolvedLayerPath = draft.translateLayer;
            out.value             = SceneValue(SceneValueArray{draft.translate->x, draft.translate->y, draft.translate->z});
        } else if (channel == TransformChannel::ORIENT && draft.orient.has_value()) {
            out.exists            = true;
            out.fromReference     = draft.orientFromRef;
            out.resolvedLayerPath = draft.orientLayer;
            out.value             = SceneValue(SceneValueArray{draft.orient->w, draft.orient->x, draft.orient->y, draft.orient->z});
        } else if (channel == TransformChannel::SCALE && draft.scale.has_value()) {
            out.exists            = true;
            out.fromReference     = draft.scaleFromRef;
            out.resolvedLayerPath = draft.scaleLayer;
            out.value             = SceneValue(SceneValueArray{draft.scale->x, draft.scale->y, draft.scale->z});
        }
        return {};
    }

    SceneStatus SceneStage::ReadComponentField(const std::string &primPath,
                                               const std::string &componentName,
                                               std::string_view   fieldPath,
                                               ScenePropertyOrigin &out) const
    {
        out = {};
        const auto pit = impl->composedPrims.find(primPath);
        if (pit == impl->composedPrims.end()) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        if (const auto cit = pit->second.components.find(componentName); cit != pit->second.components.end()) {
            if (const auto *val = LookupFieldPath(cit->second, fieldPath)) {
                out.exists = true;
                out.value  = *val;
            }
        }
        out.authoredInEditLayer = HasComponentFieldAuthoredInEditLayer(primPath, componentName, fieldPath);
        for (const auto &lp : impl->localLayerOrder) {
            const auto *layer = impl->LookupLoadedLayer(lp);
            if (!layer) {
                continue;
            }
            if (const auto lpIt = layer->prims.find(primPath); lpIt != layer->prims.end()) {
                if (const auto lcIt = lpIt->second.components.find(componentName); lcIt != lpIt->second.components.end()) {
                    if (LookupFieldPath(lcIt->second.fields, fieldPath) != nullptr) {
                        out.resolvedLayerPath = lp;
                        out.fromReference     = false;
                        return {};
                    }
                }
            }
        }
        if (out.exists) {
            out.fromReference     = true;
            out.resolvedLayerPath = pit->second.definingLayerPath;
        }
        return {};
    }

    bool SceneStage::HasComponentFieldAuthoredInEditLayer(const std::string &primPath,
                                                          const std::string &componentName,
                                                          std::string_view   fieldPath) const
    {
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return false;
        }
        const auto pit = edit->data.prims.find(primPath);
        if (pit == edit->data.prims.end()) {
            return false;
        }
        const auto cit = pit->second.components.find(componentName);
        return cit != pit->second.components.end() && LookupFieldPath(cit->second.fields, fieldPath) != nullptr;
    }

    std::vector<ComposedSubSystemConfig> SceneStage::CollectWorldConfigs() const
    {
        std::vector<ComposedSubSystemConfig> out;
        out.reserve(impl->composedConfigs.size());
        for (const auto &[name, cfg] : impl->composedConfigs) {
            (void)name;
            out.push_back(cfg);
        }
        return out;
    }

    SceneStatus SceneStage::ReadWorldConfig(const std::string &subSystemName, ComposedSubSystemConfig &out) const
    {
        const auto it = impl->composedConfigs.find(subSystemName);
        if (it == impl->composedConfigs.end()) {
            return {SceneError::NOT_FOUND, subSystemName, "World subsystem config not found"};
        }
        out = it->second;
        return {};
    }

    bool SceneStage::HasWorldConfigFieldAuthoredInEditLayer(const std::string &subSystemName, std::string_view fieldPath) const
    {
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return false;
        }
        const auto cit = edit->data.worldConfig.find(subSystemName);
        return cit != edit->data.worldConfig.end() && LookupFieldPath(cit->second.fields, fieldPath) != nullptr;
    }

    bool SceneStage::IsWorldConfigPresent(const std::string &subSystemName, bool &outEnabled) const
    {
        const auto it = impl->composedConfigs.find(subSystemName);
        if (it == impl->composedConfigs.end()) {
            return false;
        }
        outEnabled = it->second.enabled;
        return true;
    }

    SceneStatus SceneStage::CreatePrim(const std::string &parentPath,
                                       const std::string &name,
                                       const std::string &typeName,
                                       const Uuid        &uuid,
                                       std::string       &outPath)
    {
        const std::string parent = parentPath.empty() ? std::string(WORLD_ROOT_PATH) : parentPath;
        if (!IsValidPrimPath(parent)) {
            return {SceneError::INVALID_INPUT, parentPath, "Invalid parent prim path"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const std::string childName = impl->UniqueChildName(parent, name.empty() ? "Actor" : name);
        const std::string primPath  = JoinPrimPath(parent, childName);

        ScenePrimSpec spec;
        spec.specifier = PrimSpecifier::DEF;
        spec.typeName  = typeName.empty() ? "Actor" : typeName;
        spec.uuid      = uuid ? uuid : Uuid::Create();
        if (!name.empty() && name != childName) {
            spec.displayName = name;
        }
        edit->data.prims[primPath] = std::move(spec);
        edit->dirty                = true;
        outPath                    = primPath;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::RemovePrim(const std::string &primPath)
    {
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const bool existsWeaker = HasPrimInWeakerOrReferencedLayers(primPath);
        const bool defInEdit    = IsPrimDefinedInEditLayer(primPath);
        if (!existsWeaker && defInEdit) {
            for (auto it = edit->data.prims.begin(); it != edit->data.prims.end();) {
                if (it->first == primPath || IsPrimPathDescendantOf(it->first, primPath)) {
                    it = edit->data.prims.erase(it);
                } else {
                    ++it;
                }
            }
        } else {
            auto &spec     = edit->data.prims[primPath];
            spec.specifier = PrimSpecifier::OVER;
            spec.active    = false;
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetPrimActive(const std::string &primPath, bool active)
    {
        if (!IsValidPrimPath(primPath)) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.prims[primPath].active = active;
        edit->dirty                       = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ClearPrimActive(const std::string &primPath)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            it->second.active.reset();
            PrunePrimSpec(edit->data, primPath);
            edit->dirty = true;
        }
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::RenamePrim(const std::string &primPath, const std::string &newName, std::string &outPath)
    {
        if (!IsValidPrimPath(primPath) || newName.empty()) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path or display name"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        // Keep canonical prim path stable across renames so collaborator/prefab `over` specs remain intact.
        if (newName == PrimLeafName(primPath)) {
            if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
                it->second.displayName.reset();
                PrunePrimSpec(edit->data, primPath);
            }
            if (const auto s = impl->Recompose(false, false); !s) {
                return s;
            }
            if (const auto cit = impl->composedPrims.find(primPath); cit != impl->composedPrims.end() && cit->second.name != newName) {
                edit->data.prims[primPath].displayName = newName;
            }
        } else {
            edit->data.prims[primPath].displayName = newName;
        }
        edit->dirty = true;
        outPath     = primPath;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ReparentPrim(const std::string &primPath, const std::string &newParentPath, std::string &outPath)
    {
        const std::string targetParent = newParentPath.empty() ? std::string(WORLD_ROOT_PATH) : newParentPath;
        if (!IsValidPrimPath(primPath) || !IsValidPrimPath(targetParent)) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim or parent path"};
        }
        if (targetParent == primPath || IsPrimPathDescendantOf(targetParent, primPath)) {
            return {SceneError::INVALID_INPUT, primPath, "Cannot reparent a prim under itself"};
        }
        if (targetParent != WORLD_ROOT_PATH && !impl->composedPrims.contains(targetParent)) {
            return {SceneError::NOT_FOUND, targetParent, "Target parent prim does not exist"};
        }
        if (!IsPrimDefinedInEditLayer(primPath) || HasPrimInWeakerOrReferencedLayers(primPath)) {
            return {SceneError::UNSUPPORTED, primPath, "Reparent requires the prim to be uniquely defined in the active edit layer"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const std::string newLeaf = impl->UniqueChildName(targetParent, PrimLeafName(primPath));
        const std::string newPath = JoinPrimPath(targetParent, newLeaf);

        std::vector<std::pair<std::string, ScenePrimSpec>> moved;
        for (auto it = edit->data.prims.begin(); it != edit->data.prims.end();) {
            if (it->first == primPath || IsPrimPathDescendantOf(it->first, primPath)) {
                const std::string suffix     = it->first.substr(primPath.size());
                const std::string mappedPath = newPath + suffix;
                moved.emplace_back(mappedPath, std::move(it->second));
                it = edit->data.prims.erase(it);
            } else {
                ++it;
            }
        }
        for (auto &[p, spec] : moved) {
            edit->data.prims.emplace(std::move(p), std::move(spec));
        }
        edit->dirty = true;
        outPath     = newPath;
        return impl->Recompose(true, true);
    }

    SceneStatus SceneStage::DuplicatePrim(const std::string &primPath,
                                          const std::string &newParentPath,
                                          const std::string &newName,
                                          const Uuid        &rootUuid,
                                          std::string       &outPath)
    {
        const auto srcIt = impl->composedPrims.find(primPath);
        if (srcIt == impl->composedPrims.end()) {
            return {SceneError::NOT_FOUND, primPath, "Source prim not found"};
        }
        const std::string parent = newParentPath.empty()
                                       ? (srcIt->second.parentPath.empty() ? std::string(WORLD_ROOT_PATH) : srcIt->second.parentPath)
                                       : newParentPath;
        if (!IsValidPrimPath(parent)) {
            return {SceneError::INVALID_INPUT, parent, "Invalid destination parent path"};
        }
        if (parent == primPath || IsPrimPathDescendantOf(parent, primPath)) {
            return {SceneError::INVALID_INPUT, primPath, "Cannot duplicate a prim into its own subtree"};
        }
        if (parent != WORLD_ROOT_PATH && !impl->composedPrims.contains(parent)) {
            return {SceneError::NOT_FOUND, parent, "Destination parent prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }

        const std::string childName = impl->UniqueChildName(parent, newName.empty() ? PrimLeafName(primPath) : newName);
        const std::string dstRoot   = JoinPrimPath(parent, childName);

        // Materialize composed subtree across all sublayers and Prefab references.
        std::vector<std::string> subtreePaths;
        for (const auto &[p, prim] : impl->composedPrims) {
            (void)prim;
            if (p == primPath || IsPrimPathDescendantOf(p, primPath)) {
                subtreePaths.push_back(p);
            }
        }
        for (const auto &srcPath : subtreePaths) {
            const auto       &src     = impl->composedPrims.at(srcPath);
            const std::string suffix  = srcPath.substr(primPath.size());
            const std::string dstPath = dstRoot + suffix;

            ScenePrimSpec spec;
            spec.specifier = PrimSpecifier::DEF;
            spec.typeName  = src.typeName;
            spec.uuid      = (srcPath == primPath && rootUuid) ? rootUuid : Uuid::Create();
            if (src.name != PrimLeafName(dstPath)) {
                spec.displayName = src.name;
            }
            if (src.transform.hasTranslate) {
                spec.transform.translate = src.transform.local.translation;
            }
            if (src.transform.hasOrient) {
                spec.transform.orient = src.transform.local.rotation;
            }
            if (src.transform.hasScale) {
                spec.transform.scale = src.transform.local.scale;
            }
            for (const auto &[compName, fields] : src.components) {
                SceneComponentSpec cspec;
                cspec.present = true;
                cspec.fields  = fields;
                spec.components.emplace(compName, std::move(cspec));
            }
            edit->data.prims[dstPath] = std::move(spec);
        }
        edit->dirty = true;
        outPath     = dstRoot;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::AddReference(const std::string &primPath, const std::string &relativePrefabPath, const std::string &targetPrimPath)
    {
        if (!IsValidPrimPath(primPath) || relativePrefabPath.empty()) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path or Prefab path"};
        }
        if (!targetPrimPath.empty() && !IsValidPrimPath(targetPrimPath)) {
            return {SceneError::INVALID_INPUT, targetPrimPath, "Invalid target prim path"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const SceneLayerData backup = edit->data;
        auto                &spec   = edit->data.prims[primPath];
        SceneReference       ref{relativePrefabPath, targetPrimPath};
        std::erase_if(spec.references.deleteItems, [&](const SceneReference &d) {
            return d.asset == ref.asset && (d.primPath.empty() || d.primPath == ref.primPath);
        });
        auto &targetList = spec.references.explicitMode ? spec.references.explicitItems : spec.references.prependItems;
        if (std::find(targetList.begin(), targetList.end(), ref) == targetList.end()) {
            targetList.insert(targetList.begin(), std::move(ref));
        }
        if (const auto status = impl->Recompose(true, true); !status) {
            edit->data = backup;
            impl->Recompose(false, false);
            return status;
        }
        edit->dirty = true;
        return {};
    }

    SceneStatus SceneStage::RemoveReference(const std::string &primPath, const std::string &relativePrefabPath, const std::string &targetPrimPath)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const auto matchRef = [&](const SceneReference &r) {
            return r.asset == relativePrefabPath && (targetPrimPath.empty() || r.primPath == targetPrimPath);
        };
        size_t removedLocal = 0;
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            removedLocal += std::erase_if(it->second.references.prependItems, matchRef);
            removedLocal += std::erase_if(it->second.references.appendItems, matchRef);
            removedLocal += std::erase_if(it->second.references.explicitItems, matchRef);
        }
        // Check if a weaker layer still contributes this reference; if so, author a non-destructive delete ListOp.
        const auto composedIt = impl->composedPrims.find(primPath);
        const bool existsComposed =
            composedIt != impl->composedPrims.end() &&
            std::any_of(composedIt->second.references.begin(), composedIt->second.references.end(), matchRef);
        if (removedLocal == 0 && !existsComposed) {
            return {SceneError::NOT_FOUND, relativePrefabPath, "Reference not found on prim"};
        }
        if (existsComposed && removedLocal == 0) {
            auto          &spec = edit->data.prims[primPath];
            SceneReference delRef{relativePrefabPath, targetPrimPath};
            if (std::find(spec.references.deleteItems.begin(), spec.references.deleteItems.end(), delRef) == spec.references.deleteItems.end()) {
                spec.references.deleteItems.push_back(std::move(delRef));
            }
        }
        PrunePrimSpec(edit->data, primPath);
        edit->dirty = true;
        return impl->Recompose(true, true);
    }

    SceneStatus SceneStage::InstantiatePrefab(const std::string &parentPath,
                                              const std::string &name,
                                              const std::string &relativePrefabPath,
                                              const std::string &targetPrimPath,
                                              const Uuid        &rootUuid,
                                              std::string       &outPath)
    {
        const std::string parent = parentPath.empty() ? std::string(WORLD_ROOT_PATH) : parentPath;
        if (!IsValidPrimPath(parent) || relativePrefabPath.empty()) {
            return {SceneError::INVALID_INPUT, parentPath, "Invalid parent path or Prefab path"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const SceneLayerData backup    = edit->data;
        const std::string    fallback  = fs::path(relativePrefabPath).stem().stem().string();
        const std::string    childName = impl->UniqueChildName(parent, name.empty() ? (fallback.empty() ? "Prefab" : fallback) : name);
        const std::string    primPath  = JoinPrimPath(parent, childName);

        ScenePrimSpec spec;
        spec.specifier = PrimSpecifier::DEF;
        spec.typeName  = "Actor";
        spec.uuid      = rootUuid ? rootUuid : Uuid::Create();
        if (!name.empty() && name != childName) {
            spec.displayName = name;
        }
        spec.references.prependItems.push_back({relativePrefabPath, targetPrimPath});
        edit->data.prims[primPath] = std::move(spec);

        if (const auto status = impl->Recompose(true, true); !status) {
            edit->data = backup;
            impl->Recompose(false, false);
            return status;
        }
        edit->dirty = true;
        outPath     = primPath;
        return {};
    }

    SceneStatus SceneStage::SaveSubtreeAsPrefab(const std::string &primPath, const std::string &prefabAbsolutePath, bool replaceWithReference)
    {
        const auto rootIt = impl->composedPrims.find(primPath);
        if (rootIt == impl->composedPrims.end()) {
            return {SceneError::NOT_FOUND, primPath, "Source prim not found"};
        }
        if (prefabAbsolutePath.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Prefab output path is empty"};
        }
        const std::string rootName   = SanitizePrimName(rootIt->second.name.empty() ? PrimLeafName(primPath) : rootIt->second.name);
        const std::string prefabRoot = "/" + rootName;

        SceneLayerData prefab = MakeEmptyPrefabLayer(prefabRoot);
        for (const auto &[p, prim] : impl->composedPrims) {
            if (p != primPath && !IsPrimPathDescendantOf(p, primPath)) {
                continue;
            }
            const std::string suffix = p.substr(primPath.size());
            const std::string dst    = prefabRoot + suffix;

            ScenePrimSpec spec;
            spec.specifier = PrimSpecifier::DEF;
            spec.typeName  = prim.typeName;
            if (prim.name != PrimLeafName(dst)) {
                spec.displayName = prim.name;
            }
            // Keep prefab root transform at identity so instances position it freely; preserve descendants' local transforms.
            if (p != primPath) {
                if (prim.transform.hasTranslate) {
                    spec.transform.translate = prim.transform.local.translation;
                }
                if (prim.transform.hasOrient) {
                    spec.transform.orient = prim.transform.local.rotation;
                }
                if (prim.transform.hasScale) {
                    spec.transform.scale = prim.transform.local.scale;
                }
            }
            for (const auto &[compName, fields] : prim.components) {
                SceneComponentSpec cspec;
                cspec.present = true;
                cspec.fields  = fields;
                spec.components.emplace(compName, std::move(cspec));
            }
            prefab.prims.emplace(dst, std::move(spec));
        }

        const std::string normPrefab = NormalizePathKey(prefabAbsolutePath);
        if (const auto status = SaveSceneLayerFileAtomic(normPrefab, prefab); !status) {
            return status;
        }
        // Invalidate cached referenced layer if overwriting an existing prefab.
        impl->referencedLayers.erase(normPrefab);

        if (replaceWithReference) {
            auto *edit = impl->EditLayer();
            if (!edit || edit->inMemory) {
                return {SceneError::UNSUPPORTED, primPath, "Replacing with Prefab reference requires a file-backed edit layer"};
            }
            const Uuid         keepUuid      = rootIt->second.uuid;
            const std::string  keepName      = rootIt->second.name;
            const Transform    keepTransform = rootIt->second.transform.local;
            const bool         keepT         = rootIt->second.transform.hasTranslate;
            const bool         keepR         = rootIt->second.transform.hasOrient;
            const bool         keepS         = rootIt->second.transform.hasScale;
            std::error_code    ec;
            const fs::path     rel = fs::relative(fs::path(normPrefab), fs::path(edit->path).parent_path(), ec);
            const std::string  relStr = (!ec && !rel.empty()) ? rel.generic_string() : normPrefab;

            for (auto it = edit->data.prims.begin(); it != edit->data.prims.end();) {
                if (it->first == primPath || IsPrimPathDescendantOf(it->first, primPath)) {
                    it = edit->data.prims.erase(it);
                } else {
                    ++it;
                }
            }
            ScenePrimSpec refSpec;
            refSpec.specifier = PrimSpecifier::DEF;
            refSpec.typeName  = "Actor";
            refSpec.uuid      = keepUuid;
            if (keepName != PrimLeafName(primPath)) {
                refSpec.displayName = keepName;
            }
            if (keepT) {
                refSpec.transform.translate = keepTransform.translation;
            }
            if (keepR) {
                refSpec.transform.orient = keepTransform.rotation;
            }
            if (keepS) {
                refSpec.transform.scale = keepTransform.scale;
            }
            refSpec.references.prependItems.push_back({relStr, prefabRoot});
            edit->data.prims[primPath] = std::move(refSpec);
            edit->dirty                = true;
            return impl->Recompose(true, true);
        }
        return {};
    }

    SceneStatus SceneStage::AddPayload(const std::string &primPath, const std::string &relativePayloadPath, const std::string &targetPrimPath)
    {
        if (!IsValidPrimPath(primPath) || relativePayloadPath.empty()) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path or Payload path"};
        }
        if (!targetPrimPath.empty() && !IsValidPrimPath(targetPrimPath)) {
            return {SceneError::INVALID_INPUT, targetPrimPath, "Invalid target prim path"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const SceneLayerData backup = edit->data;
        auto                &spec   = edit->data.prims[primPath];
        SceneReference       ref{relativePayloadPath, targetPrimPath};
        std::erase_if(spec.payloads.deleteItems, [&](const SceneReference &d) {
            return d.asset == ref.asset && (d.primPath.empty() || d.primPath == ref.primPath);
        });
        auto &targetList = spec.payloads.explicitMode ? spec.payloads.explicitItems : spec.payloads.prependItems;
        if (std::find(targetList.begin(), targetList.end(), ref) == targetList.end()) {
            targetList.insert(targetList.begin(), std::move(ref));
        }
        if (const auto status = impl->Recompose(false, true); !status) {
            edit->data = backup;
            impl->Recompose(false, false);
            return status;
        }
        edit->dirty = true;
        return {};
    }

    SceneStatus SceneStage::RemovePayload(const std::string &primPath, const std::string &relativePayloadPath, const std::string &targetPrimPath)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        const auto matchRef = [&](const SceneReference &r) {
            return r.asset == relativePayloadPath && (targetPrimPath.empty() || r.primPath == targetPrimPath);
        };
        size_t removedLocal = 0;
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            removedLocal += std::erase_if(it->second.payloads.prependItems, matchRef);
            removedLocal += std::erase_if(it->second.payloads.appendItems, matchRef);
            removedLocal += std::erase_if(it->second.payloads.explicitItems, matchRef);
        }
        const auto composedIt = impl->composedPrims.find(primPath);
        const bool existsComposed =
            composedIt != impl->composedPrims.end() &&
            std::any_of(composedIt->second.payloads.begin(), composedIt->second.payloads.end(), matchRef);
        if (removedLocal == 0 && !existsComposed) {
            return {SceneError::NOT_FOUND, relativePayloadPath, "Payload not found on prim"};
        }
        if (existsComposed && removedLocal == 0) {
            auto          &spec = edit->data.prims[primPath];
            SceneReference delRef{relativePayloadPath, targetPrimPath};
            if (std::find(spec.payloads.deleteItems.begin(), spec.payloads.deleteItems.end(), delRef) == spec.payloads.deleteItems.end()) {
                spec.payloads.deleteItems.push_back(std::move(delRef));
            }
        }
        PrunePrimSpec(edit->data, primPath);
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::LoadPayload(const std::string &primPath, bool recursive)
    {
        if (!IsValidPrimPath(primPath)) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path"};
        }
        const auto prevRules = impl->payloadLoadRules;
        if (recursive) {
            for (auto it = impl->payloadLoadRules.begin(); it != impl->payloadLoadRules.end();) {
                if (IsPrimPathDescendantOf(it->first, primPath)) {
                    it = impl->payloadLoadRules.erase(it);
                } else {
                    ++it;
                }
            }
        }
        impl->payloadLoadRules[primPath] = true;
        if (const auto status = impl->Recompose(false, true); !status) {
            impl->payloadLoadRules = prevRules;
            impl->Recompose(false, false);
            return status;
        }
        return {};
    }

    SceneStatus SceneStage::UnloadPayload(const std::string &primPath)
    {
        if (!IsValidPrimPath(primPath)) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path"};
        }
        for (auto it = impl->payloadLoadRules.begin(); it != impl->payloadLoadRules.end();) {
            if (IsPrimPathDescendantOf(it->first, primPath)) {
                it = impl->payloadLoadRules.erase(it);
            } else {
                ++it;
            }
        }
        impl->payloadLoadRules[primPath] = false;
        const auto status = impl->Recompose(false, true);
        if (status) {
            std::unordered_set<std::string> stillUsed;
            for (const auto &[p, prim] : impl->composedPrims) {
                (void)p;
                if (!prim.definingLayerPath.empty()) {
                    stillUsed.insert(prim.definingLayerPath);
                }
            }
            for (auto it = impl->referencedLayers.begin(); it != impl->referencedLayers.end();) {
                if (!stillUsed.contains(it->first)) {
                    it = impl->referencedLayers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        return status;
    }

    SceneStatus SceneStage::LoadAllPayloads()
    {
        const auto prevPolicy = impl->loadPolicy;
        const auto prevRules  = impl->payloadLoadRules;
        impl->loadPolicy      = SceneLoadPolicy::LOAD_ALL;
        impl->payloadLoadRules.clear();
        if (const auto status = impl->Recompose(false, true); !status) {
            impl->loadPolicy       = prevPolicy;
            impl->payloadLoadRules = prevRules;
            impl->Recompose(false, false);
            return status;
        }
        return {};
    }

    SceneStatus SceneStage::UnloadAllPayloads()
    {
        impl->loadPolicy = SceneLoadPolicy::LOAD_NONE;
        impl->payloadLoadRules.clear();
        const auto status = impl->Recompose(false, true);
        if (status) {
            std::unordered_set<std::string> stillUsed;
            for (const auto &[p, prim] : impl->composedPrims) {
                (void)p;
                if (!prim.definingLayerPath.empty()) {
                    stillUsed.insert(prim.definingLayerPath);
                }
            }
            for (auto it = impl->referencedLayers.begin(); it != impl->referencedLayers.end();) {
                if (!stillUsed.contains(it->first)) {
                    it = impl->referencedLayers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        return status;
    }

    bool SceneStage::IsPayloadLoaded(const std::string &primPath) const
    {
        return impl->IsPrimPayloadLoaded(primPath);
    }

    std::vector<std::string> SceneStage::CollectPayloadPrimPaths() const
    {
        std::vector<std::string> paths;
        for (const auto &[path, prim] : impl->composedPrims) {
            if (prim.hasPayloads) {
                paths.push_back(path);
            }
        }
        return paths;
    }

    SceneLoadPolicy SceneStage::GetLoadPolicy() const
    {
        return impl->loadPolicy;
    }

    SceneStatus SceneStage::SetPrimStreamingCell(const std::string &primPath, const SceneCellMetadata &cell)
    {
        if (!IsValidPrimPath(primPath)) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim path"};
        }
        if (static_cast<uint32_t>(cell.initialTarget) >= static_cast<uint32_t>(SceneCellInitialTarget::END)) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid streamingCell initialTarget"};
        }
        if (!std::isfinite(cell.loadRadius) || !std::isfinite(cell.unloadRadius) || cell.loadRadius < 0.0F || cell.unloadRadius < 0.0F) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid streamingCell radii"};
        }
        if (cell.unloadRadius > 0.0F && cell.loadRadius > 0.0F && cell.unloadRadius < cell.loadRadius) {
            return {SceneError::INVALID_INPUT, primPath, "streamingCell unloadRadius cannot be smaller than loadRadius"};
        }
        if (cell.hasBounds) {
            const auto finiteVec = [](const Vector3 &v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
            if (!finiteVec(cell.boundsMin) || !finiteVec(cell.boundsMax) || cell.boundsMin.x > cell.boundsMax.x ||
                cell.boundsMin.y > cell.boundsMax.y || cell.boundsMin.z > cell.boundsMax.z) {
                return {SceneError::INVALID_INPUT, primPath, "Invalid streamingCell bounds"};
            }
        }
        if (!cell.hlodCellPrimPath.empty() && !IsValidPrimPath(cell.hlodCellPrimPath)) {
            return {SceneError::INVALID_INPUT, cell.hlodCellPrimPath, "Invalid streamingCell hlodCellPrimPath"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.prims[primPath].streamingCell = cell;
        edit->dirty                              = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ClearPrimStreamingCell(const std::string &primPath)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            it->second.streamingCell.reset();
            PrunePrimSpec(edit->data, primPath);
            edit->dirty = true;
        }
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetTransform(const std::string &primPath, const Transform &local)
    {
        if (!IsFiniteTransform(local)) {
            return {SceneError::INVALID_INPUT, primPath, "Transform contains non-finite or zero scale values"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        auto &tr     = edit->data.prims[primPath].transform;
        tr.translate = local.translation;
        tr.orient    = local.rotation;
        tr.scale     = local.scale;
        edit->dirty  = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetTransformSparse(const std::string &primPath, const Transform &before, const Transform &after)
    {
        if (!IsFiniteTransform(after)) {
            return {SceneError::INVALID_INPUT, primPath, "Transform contains non-finite or zero scale values"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        auto &tr      = edit->data.prims[primPath].transform;
        bool  changed = false;
        if (!SameVec3(before.translation, after.translation)) {
            tr.translate = after.translation;
            changed      = true;
        }
        if (!SameQuat(before.rotation, after.rotation)) {
            tr.orient = after.rotation;
            changed   = true;
        }
        if (!SameVec3(before.scale, after.scale)) {
            tr.scale = after.scale;
            changed  = true;
        }
        if (!changed) {
            return {};
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetTranslate(const std::string &primPath, const Vector3 &value)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
            return {SceneError::INVALID_INPUT, primPath, "Non-finite translation"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.prims[primPath].transform.translate = value;
        edit->dirty                                    = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetOrient(const std::string &primPath, const Quaternion &value)
    {
        if (!std::isfinite(value.w) || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
            return {SceneError::INVALID_INPUT, primPath, "Non-finite rotation"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.prims[primPath].transform.orient = value;
        edit->dirty                                 = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetScale(const std::string &primPath, const Vector3 &value)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || value.x == 0.0F || value.y == 0.0F ||
            value.z == 0.0F) {
            return {SceneError::INVALID_INPUT, primPath, "Non-finite or zero scale"};
        }
        if (!impl->composedPrims.contains(primPath)) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim not found"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.prims[primPath].transform.scale = value;
        edit->dirty                                = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ClearTransformChannel(const std::string &primPath, TransformChannel channel)
    {
        if (channel >= TransformChannel::END) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid TransformChannel"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            if (channel == TransformChannel::TRANSLATE) {
                it->second.transform.translate.reset();
            } else if (channel == TransformChannel::ORIENT) {
                it->second.transform.orient.reset();
            } else {
                it->second.transform.scale.reset();
            }
            PrunePrimSpec(edit->data, primPath);
            edit->dirty = true;
        }
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetComponentPresent(const std::string &primPath, const std::string &componentName, bool present)
    {
        if (!impl->composedPrims.contains(primPath) || componentName.empty()) {
            return {SceneError::NOT_FOUND, primPath, "Scene prim or component name is invalid"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.prims[primPath].components[componentName].present = present;
        edit->dirty                                                  = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetComponentField(const std::string &primPath,
                                              const std::string &componentName,
                                              std::string_view   fieldPath,
                                              const SceneValue  &value)
    {
        if (!impl->composedPrims.contains(primPath) || componentName.empty() || fieldPath.empty()) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim, component, or field path"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (!SetFieldPath(edit->data.prims[primPath].components[componentName].fields, fieldPath, value)) {
            return {SceneError::INVALID_INPUT, std::string(fieldPath), "Invalid field path"};
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ClearComponentField(const std::string &primPath, const std::string &componentName, std::string_view fieldPath)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            if (const auto cit = it->second.components.find(componentName); cit != it->second.components.end()) {
                ClearFieldPath(cit->second.fields, fieldPath);
            }
            PrunePrimSpec(edit->data, primPath);
            edit->dirty = true;
        }
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetComponentFields(const std::string &primPath, const std::string &componentName, const SceneValueObject &fields)
    {
        if (!impl->composedPrims.contains(primPath) || componentName.empty()) {
            return {SceneError::INVALID_INPUT, primPath, "Invalid prim or component name"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        auto &comp   = edit->data.prims[primPath].components[componentName];
        comp.present = true;
        comp.fields  = fields;
        edit->dirty  = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetWorldConfigPresent(const std::string &subSystemName, bool present)
    {
        if (subSystemName.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Subsystem name is empty"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data.worldConfig[subSystemName].present = present;
        edit->dirty                                   = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetWorldConfigEnabled(const std::string &subSystemName, bool enabled)
    {
        if (subSystemName.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Subsystem name is empty"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        auto &cfg   = edit->data.worldConfig[subSystemName];
        cfg.present = true;
        cfg.enabled = enabled;
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetWorldConfigField(const std::string &subSystemName, std::string_view fieldPath, const SceneValue &value)
    {
        if (subSystemName.empty() || fieldPath.empty()) {
            return {SceneError::INVALID_INPUT, subSystemName, "Subsystem or field name is empty"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        auto &cfg   = edit->data.worldConfig[subSystemName];
        cfg.present = true;
        if (!SetFieldPath(cfg.fields, fieldPath, value)) {
            return {SceneError::INVALID_INPUT, std::string(fieldPath), "Invalid config field path"};
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::ClearWorldConfigField(const std::string &subSystemName, std::string_view fieldPath)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.worldConfig.find(subSystemName); it != edit->data.worldConfig.end()) {
            ClearFieldPath(it->second.fields, fieldPath);
            PruneWorldConfigSpec(edit->data, subSystemName);
            edit->dirty = true;
        }
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SetWorldConfigFields(const std::string &subSystemName, const SceneValueObject &fields)
    {
        if (subSystemName.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Subsystem name is empty"};
        }
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        auto &cfg   = edit->data.worldConfig[subSystemName];
        cfg.present = true;
        cfg.fields  = fields;
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SnapshotEditLayerSubtree(const std::string &primPath, std::map<std::string, ScenePrimSpec> &outSpecs) const
    {
        outSpecs.clear();
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        for (const auto &[p, spec] : edit->data.prims) {
            if (p == primPath || IsPrimPathDescendantOf(p, primPath)) {
                outSpecs.emplace(p, spec);
            }
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerSubtree(const std::string &primPath, const std::map<std::string, ScenePrimSpec> &specs)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        for (auto it = edit->data.prims.begin(); it != edit->data.prims.end();) {
            if (it->first == primPath || IsPrimPathDescendantOf(it->first, primPath)) {
                it = edit->data.prims.erase(it);
            } else {
                ++it;
            }
        }
        for (const auto &[p, spec] : specs) {
            edit->data.prims.emplace(p, spec);
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SnapshotEditLayerDisplayName(const std::string &primPath, bool &hadOpinion, std::string &outValue) const
    {
        hadOpinion = false;
        outValue.clear();
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end() && it->second.displayName.has_value()) {
            hadOpinion = true;
            outValue   = *it->second.displayName;
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerDisplayName(const std::string &primPath, bool hadOpinion, const std::string &value)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (hadOpinion) {
            edit->data.prims[primPath].displayName = value;
        } else if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            it->second.displayName.reset();
            PrunePrimSpec(edit->data, primPath);
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SnapshotEditLayerComponent(const std::string &primPath,
                                                       const std::string &componentName,
                                                       bool              &hadSpec,
                                                       SceneComponentSpec &outSpec) const
    {
        hadSpec = false;
        outSpec = {};
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto pit = edit->data.prims.find(primPath); pit != edit->data.prims.end()) {
            if (const auto cit = pit->second.components.find(componentName); cit != pit->second.components.end()) {
                hadSpec = true;
                outSpec = cit->second;
            }
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerComponent(const std::string        &primPath,
                                                      const std::string        &componentName,
                                                      bool                      hadSpec,
                                                      const SceneComponentSpec &spec)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (hadSpec) {
            edit->data.prims[primPath].components[componentName] = spec;
        } else if (const auto pit = edit->data.prims.find(primPath); pit != edit->data.prims.end()) {
            pit->second.components.erase(componentName);
            PrunePrimSpec(edit->data, primPath);
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SnapshotEditLayerComponentField(const std::string &primPath,
                                                            const std::string &componentName,
                                                            std::string_view   fieldPath,
                                                            bool              &hadOpinion,
                                                            SceneValue        &outValue) const
    {
        hadOpinion = false;
        outValue   = {};
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto pit = edit->data.prims.find(primPath); pit != edit->data.prims.end()) {
            if (const auto cit = pit->second.components.find(componentName); cit != pit->second.components.end()) {
                if (const auto *val = LookupFieldPath(cit->second.fields, fieldPath)) {
                    hadOpinion = true;
                    outValue   = *val;
                }
            }
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerComponentField(const std::string &primPath,
                                                           const std::string &componentName,
                                                           std::string_view   fieldPath,
                                                           bool               hadOpinion,
                                                           const SceneValue  &value)
    {
        if (hadOpinion) {
            return SetComponentField(primPath, componentName, fieldPath, value);
        }
        return ClearComponentField(primPath, componentName, fieldPath);
    }

    SceneStatus SceneStage::SnapshotEditLayerConfig(const std::string &subSystemName, bool &hadSpec, SceneConfigSpec &outSpec) const
    {
        hadSpec = false;
        outSpec = {};
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.worldConfig.find(subSystemName); it != edit->data.worldConfig.end()) {
            hadSpec = true;
            outSpec = it->second;
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerConfig(const std::string &subSystemName, bool hadSpec, const SceneConfigSpec &spec)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (hadSpec) {
            edit->data.worldConfig[subSystemName] = spec;
        } else {
            edit->data.worldConfig.erase(subSystemName);
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SnapshotEditLayerConfigField(const std::string &subSystemName,
                                                         std::string_view   fieldPath,
                                                         bool              &hadOpinion,
                                                         SceneValue        &outValue) const
    {
        hadOpinion = false;
        outValue   = {};
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.worldConfig.find(subSystemName); it != edit->data.worldConfig.end()) {
            if (const auto *val = LookupFieldPath(it->second.fields, fieldPath)) {
                hadOpinion = true;
                outValue   = *val;
            }
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerConfigField(const std::string &subSystemName,
                                                        std::string_view   fieldPath,
                                                        bool               hadOpinion,
                                                        const SceneValue  &value)
    {
        if (hadOpinion) {
            return SetWorldConfigField(subSystemName, fieldPath, value);
        }
        return ClearWorldConfigField(subSystemName, fieldPath);
    }

    SceneStatus SceneStage::SnapshotEditLayerTransform(const std::string &primPath, SceneTransformSpec &outSpec) const
    {
        outSpec = {};
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
            outSpec = it->second.transform;
        }
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerTransform(const std::string &primPath, const SceneTransformSpec &spec)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        if (spec.Empty()) {
            if (const auto it = edit->data.prims.find(primPath); it != edit->data.prims.end()) {
                it->second.transform = {};
                PrunePrimSpec(edit->data, primPath);
            }
        } else {
            edit->data.prims[primPath].transform = spec;
        }
        edit->dirty = true;
        return impl->Recompose(false, true);
    }

    SceneStatus SceneStage::SnapshotEditLayerData(SceneLayerData &outData) const
    {
        const auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        outData = edit->data;
        return {};
    }

    SceneStatus SceneStage::RestoreEditLayerData(const SceneLayerData &data)
    {
        auto *edit = impl->EditLayer();
        if (!edit) {
            return {SceneError::NOT_FOUND, {}, "Active edit layer is unavailable"};
        }
        edit->data  = data;
        edit->dirty = true;
        return impl->Recompose(false, false);
    }

} // namespace sky::scene
