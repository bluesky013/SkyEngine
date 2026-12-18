#pragma once

#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace sky::scene {

    enum class SceneError : uint32_t {
        NONE,
        INVALID_INPUT,
        NOT_FOUND,
        ALREADY_EXISTS,
        IO_ERROR,
        PARSE_ERROR,
        COMPOSITION_FAILED,
        UNSUPPORTED,
        END
    };

    struct SceneStatus {
        SceneError  code = SceneError::NONE;
        std::string path;
        std::string message;

        explicit operator bool() const
        {
            return code == SceneError::NONE;
        }
    };

    enum class LayerRole : uint32_t {
        ASSEMBLY,
        SUBLAYER,
        PREFAB,
        END
    };

    enum class WorldFileKind : uint32_t {
        UNKNOWN,
        LAYERED_ASSEMBLY,
        LAYERED_SUBLAYER,
        LAYERED_PREFAB,
        END
    };

    enum class PrimSpecifier : uint32_t {
        DEF,
        OVER,
        END
    };

    enum class TransformChannel : uint32_t {
        TRANSLATE,
        ORIENT,
        SCALE,
        END
    };

    enum class SceneLoadPolicy : uint32_t {
        LOAD_ALL,
        LOAD_NONE,
        END
    };

    enum class SceneCellInitialTarget : uint32_t {
        UNLOADED,
        READY,
        ACTIVE,
        END
    };

    struct SceneCellMetadata {
        bool                   hasBounds        = false;
        Vector3                boundsMin        = VEC3_ZERO;
        Vector3                boundsMax        = VEC3_ZERO;
        float                  loadRadius       = 0.0F;
        float                  unloadRadius     = 0.0F;
        Uuid                   hlodCell;
        std::string            hlodCellPrimPath;
        SceneCellInitialTarget initialTarget    = SceneCellInitialTarget::UNLOADED;

        bool operator==(const SceneCellMetadata &other) const
        {
            return hasBounds == other.hasBounds && boundsMin.x == other.boundsMin.x && boundsMin.y == other.boundsMin.y &&
                   boundsMin.z == other.boundsMin.z && boundsMax.x == other.boundsMax.x && boundsMax.y == other.boundsMax.y &&
                   boundsMax.z == other.boundsMax.z && loadRadius == other.loadRadius && unloadRadius == other.unloadRadius &&
                   hlodCell == other.hlodCell && hlodCellPrimPath == other.hlodCellPrimPath && initialTarget == other.initialTarget;
        }
    };

    struct SceneAssetRef {
        std::string path;
        bool        operator==(const SceneAssetRef &) const = default;
    };

    struct SceneValue;
    using SceneValueArray  = std::vector<SceneValue>;
    using SceneValueObject = std::map<std::string, SceneValue>;

    struct SceneValue {
        using Storage = std::variant<std::monostate,
                                     bool,
                                     int64_t,
                                     uint64_t,
                                     double,
                                     std::string,
                                     SceneAssetRef,
                                     SceneValueArray,
                                     SceneValueObject>;

        Storage data;

        SceneValue() = default;
        SceneValue(std::monostate) : data(std::monostate{}) {}
        SceneValue(bool v) : data(v) {}
        SceneValue(int32_t v) : data(static_cast<int64_t>(v)) {}
        SceneValue(uint32_t v) : data(static_cast<uint64_t>(v)) {}
        SceneValue(int64_t v) : data(v) {}
        SceneValue(uint64_t v) : data(v) {}
        SceneValue(float v) : data(static_cast<double>(v)) {}
        SceneValue(double v) : data(v) {}
        SceneValue(const char *v) : data(std::string(v ? v : "")) {}
        SceneValue(std::string v) : data(std::move(v)) {}
        SceneValue(SceneAssetRef v) : data(std::move(v)) {}
        SceneValue(SceneValueArray v) : data(std::move(v)) {}
        SceneValue(SceneValueObject v) : data(std::move(v)) {}

        bool IsNull() const { return std::holds_alternative<std::monostate>(data); }
        bool IsBool() const { return std::holds_alternative<bool>(data); }
        bool IsInt64() const { return std::holds_alternative<int64_t>(data); }
        bool IsUint64() const { return std::holds_alternative<uint64_t>(data); }
        bool IsDouble() const { return std::holds_alternative<double>(data); }
        bool IsNumber() const { return IsInt64() || IsUint64() || IsDouble(); }
        bool IsString() const { return std::holds_alternative<std::string>(data); }
        bool IsAssetRef() const { return std::holds_alternative<SceneAssetRef>(data); }
        bool IsArray() const { return std::holds_alternative<SceneValueArray>(data); }
        bool IsObject() const { return std::holds_alternative<SceneValueObject>(data); }

        bool operator==(const SceneValue &other) const = default;
    };

    struct SceneReference {
        std::string asset;
        std::string primPath;
        bool        operator==(const SceneReference &) const = default;
    };

    // OpenUSD SdfListOp semantics: explicit replaces weaker lists; otherwise delete removes matches,
    // prepend inserts stronger than weaker entries, and append inserts weaker than weaker entries.
    struct SceneReferenceListOp {
        bool                        explicitMode = false;
        std::vector<SceneReference> explicitItems;
        std::vector<SceneReference> prependItems;
        std::vector<SceneReference> appendItems;
        std::vector<SceneReference> deleteItems;

        bool Empty() const
        {
            return !explicitMode && explicitItems.empty() && prependItems.empty() && appendItems.empty() && deleteItems.empty();
        }
        bool operator==(const SceneReferenceListOp &) const = default;
    };

    struct SceneTransformSpec {
        std::optional<Vector3>    translate;
        std::optional<Quaternion> orient;
        std::optional<Vector3>    scale;

        bool Empty() const
        {
            return !translate.has_value() && !orient.has_value() && !scale.has_value();
        }
        bool operator==(const SceneTransformSpec &other) const
        {
            const auto sameVec3 = [](const std::optional<Vector3> &a, const std::optional<Vector3> &b) {
                return a.has_value() == b.has_value() && (!a || (a->x == b->x && a->y == b->y && a->z == b->z));
            };
            const auto sameQuat = [](const std::optional<Quaternion> &a, const std::optional<Quaternion> &b) {
                return a.has_value() == b.has_value() && (!a || (a->w == b->w && a->x == b->x && a->y == b->y && a->z == b->z));
            };
            return sameVec3(translate, other.translate) && sameQuat(orient, other.orient) && sameVec3(scale, other.scale);
        }
    };

    struct SceneComponentSpec {
        std::optional<bool> present;
        SceneValueObject    fields;

        bool Empty() const
        {
            return !present.has_value() && fields.empty();
        }
        bool operator==(const SceneComponentSpec &) const = default;
    };

    struct SceneConfigSpec {
        std::optional<bool> present;
        std::optional<bool> enabled;
        SceneValueObject    fields;

        bool Empty() const
        {
            return !present.has_value() && !enabled.has_value() && fields.empty();
        }
        bool operator==(const SceneConfigSpec &) const = default;
    };

    struct ScenePrimSpec {
        PrimSpecifier                        specifier = PrimSpecifier::OVER;
        std::string                          typeName;
        std::optional<Uuid>                  uuid;
        std::optional<std::string>           displayName;
        std::optional<bool>                  active;
        SceneReferenceListOp                 references;
        // LIVRPS P arc (Payloads) and reserved VariantSets slots.
        SceneReferenceListOp                 payloads;
        std::optional<SceneCellMetadata>     streamingCell;
        SceneValueObject                     variantSets;
        std::map<std::string, std::string>   variantSelections;
        SceneTransformSpec                   transform;
        std::map<std::string, SceneComponentSpec> components;

        bool Empty() const
        {
            return specifier == PrimSpecifier::OVER && typeName.empty() && !uuid.has_value() && !displayName.has_value() &&
                   !active.has_value() && references.Empty() && payloads.Empty() && !streamingCell.has_value() && variantSets.empty() &&
                   variantSelections.empty() && transform.Empty() && components.empty();
        }
        bool operator==(const ScenePrimSpec &) const = default;
    };

    struct SceneLayerData {
        static constexpr uint32_t CURRENT_VERSION = 1;
        static constexpr uint32_t MAX_PRIMS       = 65536;
        static constexpr uint32_t MAX_SUBLAYERS   = 256;
        static constexpr uint32_t MAX_REFERENCES  = 64;
        static constexpr uint32_t MAX_DEPTH       = 32;
        static constexpr uint32_t MAX_ARRAY_ELEMS = 65536;

        uint32_t                             version       = CURRENT_VERSION;
        LayerRole                            role          = LayerRole::ASSEMBLY;
        std::string                          defaultPrim   = "/World";
        std::string                          upAxis        = "Y";
        double                               metersPerUnit = 1.0;
        std::vector<std::string>             subLayers;
        std::map<std::string, ScenePrimSpec> prims;
        std::map<std::string, SceneConfigSpec> worldConfig;

        bool operator==(const SceneLayerData &) const = default;
    };

    struct ScenePropertyOrigin {
        bool        exists              = false;
        bool        authoredInEditLayer = false;
        bool        fromReference       = false;
        std::string resolvedLayerPath;
        SceneValue  value;
    };

    struct ComposedTransform {
        Transform local;
        bool      hasTranslate            = false;
        bool      hasOrient               = false;
        bool      hasScale                = false;
        bool      translateAuthoredInEdit = false;
        bool      orientAuthoredInEdit    = false;
        bool      scaleAuthoredInEdit     = false;
    };

    struct ComposedPrim {
        std::string                              path;
        std::string                              parentPath;
        std::string                              name;
        std::string                              typeName;
        Uuid                                     uuid;
        bool                                     active        = true;
        bool                                     fromReference = false;
        bool                                     fromPayload   = false;
        bool                                     hasPayloads   = false;
        bool                                     payloadLoaded = false;
        std::string                              definingLayerPath;
        std::vector<SceneReference>              references;
        std::vector<SceneReference>              payloads;
        std::optional<SceneCellMetadata>         streamingCell;
        ComposedTransform                        transform;
        std::map<std::string, SceneValueObject>  components;
    };

    struct ComposedSubSystemConfig {
        std::string      name;
        bool             enabled = true;
        SceneValueObject fields;
    };

    struct SceneComponentChange {
        std::string primPath;
        std::string componentName;
        bool        removed = false;
    };

    struct SceneChangeList {
        bool                              fullResync         = false;
        bool                              worldConfigChanged = false;
        std::vector<std::string>          addedPrims;
        std::vector<std::string>          removedPrims;
        std::vector<std::string>          renamedPrims;
        std::vector<std::string>          transformChangedPrims;
        std::vector<SceneComponentChange> componentChanges;

        bool Empty() const
        {
            return !fullResync && !worldConfigChanged && addedPrims.empty() && removedPrims.empty() && renamedPrims.empty() &&
                   transformChangedPrims.empty() && componentChanges.empty();
        }
    };

    struct SceneReloadResult {
        bool                     changed        = false;
        bool                     editLayerReset = false;
        std::vector<std::string> reloadedLayers;
        std::vector<std::string> skippedDirtyLayers;
    };

    // Deterministic SHA-256 derived UUID from canonical composed prim path (collision-free across multi-instance Prefabs).
    Uuid        DeriveDeterministicPrimUuid(std::string_view canonicalPrimPath);
    std::string SanitizePrimName(std::string_view name);
    bool        IsValidPrimPath(std::string_view path);
    std::string ParentPrimPath(std::string_view path);
    std::string PrimLeafName(std::string_view path);
    std::string JoinPrimPath(std::string_view parent, std::string_view childName);
    bool        IsPrimPathDescendantOf(std::string_view path, std::string_view ancestor);

    const char *LayerRoleName(LayerRole role);
    bool        ParseLayerRole(std::string_view text, LayerRole &out);
    const char *PrimSpecifierName(PrimSpecifier spec);
    bool        ParsePrimSpecifier(std::string_view text, PrimSpecifier &out);
    const char *SceneCellInitialTargetName(SceneCellInitialTarget target);
    bool        ParseSceneCellInitialTarget(std::string_view text, SceneCellInitialTarget &out);

} // namespace sky::scene
