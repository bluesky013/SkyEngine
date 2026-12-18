//
// Aurora-owned MCP tools: material_inspect, material_create_instance,
// model_create_procedural, model_edit_procedural, and model_import.
//

#include <aurora/editor/AuroraMcpProvider.h>

#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/cook/procedural/ProceduralMeshRecipe.h>
#include <core/archive/MemoryStreamArchive.h>
#include <core/logger/Logger.h>
#include <core/math/Matrix4.h>
#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/util/Uuid.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyChangeNotifier.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace sky::aurora::editor {
namespace {

    constexpr const char *AUDIT_TAG               = "AuroraMcpAudit";
    constexpr uint32_t    kMaxProceduralTriangles = 250000u;

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;
    using sky::mcp::McpContinuation;
    using sky::mcp::McpErrorCode;
    using sky::mcp::McpPermissionTier;
    using sky::mcp::McpRegistry;
    using sky::mcp::McpStatus;
    using sky::mcp::McpToolDesc;
    using sky::mcp::McpToolInvocation;
    using sky::mcp::McpToolResult;

    void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue v;
        v.SetString(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

    std::string ToJson(const JsonValue &val)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        val.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    bool ParseObjectArgs(std::string_view jsonText, rapidjson::Document &doc)
    {
        if (jsonText.empty()) {
            doc.SetObject();
            return true;
        }
        doc.Parse(jsonText.data(), jsonText.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    std::string ToLowerCopy(std::string_view text)
    {
        std::string out(text);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    }

    bool EndsWithCaseInsensitive(std::string_view text, std::string_view suffix)
    {
        if (text.size() < suffix.size()) {
            return false;
        }
        return ToLowerCopy(text.substr(text.size() - suffix.size())) == ToLowerCopy(suffix);
    }

    bool TryParseVec3Array(const JsonValue &val, Vector3 &out)
    {
        if (!val.IsArray() || val.Size() != 3 || !val[0].IsNumber() || !val[1].IsNumber() || !val[2].IsNumber()) {
            return false;
        }
        out = Vector3(static_cast<float>(val[0].GetDouble()),
                      static_cast<float>(val[1].GetDouble()),
                      static_cast<float>(val[2].GetDouble()));
        return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
    }

    // ---- MaterialPropertyType string & typed JSON codecs (zero hardcoded wire indices) ----

    std::string_view MaterialPropertyTypeToString(MaterialPropertyType type)
    {
        switch (type) {
        case MaterialPropertyType::FLOAT: return "float";
        case MaterialPropertyType::FLOAT2: return "float2";
        case MaterialPropertyType::FLOAT3: return "float3";
        case MaterialPropertyType::FLOAT4: return "float4";
        case MaterialPropertyType::MAT4: return "mat4";
        case MaterialPropertyType::TEXTURE2D: return "texture2d";
        case MaterialPropertyType::TEXTURE_CUBE: return "texture_cube";
        case MaterialPropertyType::SAMPLER: return "sampler";
        case MaterialPropertyType::INT: return "int";
        case MaterialPropertyType::UINT: return "uint";
        case MaterialPropertyType::BOOL: return "bool";
        case MaterialPropertyType::END: break;
        }
        return "unknown";
    }

    bool ParseMaterialPropertyType(std::string_view text, MaterialPropertyType &out)
    {
        const std::string lower = ToLowerCopy(text);
        if (lower == "float") {
            out = MaterialPropertyType::FLOAT;
            return true;
        }
        if (lower == "float2" || lower == "vec2") {
            out = MaterialPropertyType::FLOAT2;
            return true;
        }
        if (lower == "float3" || lower == "vec3") {
            out = MaterialPropertyType::FLOAT3;
            return true;
        }
        if (lower == "float4" || lower == "vec4") {
            out = MaterialPropertyType::FLOAT4;
            return true;
        }
        if (lower == "mat4" || lower == "matrix4") {
            out = MaterialPropertyType::MAT4;
            return true;
        }
        if (lower == "texture2d") {
            out = MaterialPropertyType::TEXTURE2D;
            return true;
        }
        if (lower == "texture_cube" || lower == "texturecube") {
            out = MaterialPropertyType::TEXTURE_CUBE;
            return true;
        }
        if (lower == "sampler") {
            out = MaterialPropertyType::SAMPLER;
            return true;
        }
        if (lower == "int" || lower == "int32") {
            out = MaterialPropertyType::INT;
            return true;
        }
        if (lower == "uint" || lower == "uint32") {
            out = MaterialPropertyType::UINT;
            return true;
        }
        if (lower == "bool") {
            out = MaterialPropertyType::BOOL;
            return true;
        }
        return false;
    }

    template <typename EnumT>
    bool ParseBoundedEnum(const JsonValue &obj, const char *key, EnumT &out, EnumT exclusiveEnd)
    {
        if (!obj.HasMember(key)) {
            return true;
        }
        if (!obj[key].IsUint()) {
            return false;
        }
        const uint32_t raw = obj[key].GetUint();
        if (raw >= static_cast<uint32_t>(exclusiveEnd)) {
            return false;
        }
        out = static_cast<EnumT>(raw);
        return true;
    }

    McpStatus ParseTypedMaterialValue(MaterialPropertyType type, const JsonValue &val, MaterialPropertyValue &out)
    {
        auto readFloatArray = [&](rapidjson::SizeType count, float *dst) -> bool {
            if (!val.IsArray() || val.Size() != count) {
                return false;
            }
            for (rapidjson::SizeType i = 0; i < count; ++i) {
                if (!val[i].IsNumber()) {
                    return false;
                }
                const float f = static_cast<float>(val[i].GetDouble());
                if (!std::isfinite(f)) {
                    return false;
                }
                dst[i] = f;
            }
            return true;
        };

        switch (type) {
        case MaterialPropertyType::FLOAT: {
            if (!val.IsNumber()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected finite number for float property");
            }
            const float f = static_cast<float>(val.GetDouble());
            if (!std::isfinite(f)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "float property must be finite");
            }
            out = f;
            return McpStatus::Success();
        }
        case MaterialPropertyType::FLOAT2: {
            Vector2 v{};
            if (!readFloatArray(2, v.v)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 2 finite numbers for float2 property");
            }
            out = v;
            return McpStatus::Success();
        }
        case MaterialPropertyType::FLOAT3: {
            Vector3 v{};
            if (!readFloatArray(3, v.v)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 3 finite numbers for float3 property");
            }
            out = v;
            return McpStatus::Success();
        }
        case MaterialPropertyType::FLOAT4: {
            Vector4 v{};
            if (!readFloatArray(4, v.v)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 4 finite numbers for float4 property");
            }
            out = v;
            return McpStatus::Success();
        }
        case MaterialPropertyType::MAT4: {
            Matrix4 m{};
            if (!readFloatArray(16, m.v)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 16 finite numbers for mat4 property");
            }
            out = m;
            return McpStatus::Success();
        }
        case MaterialPropertyType::INT: {
            if (!val.IsInt()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected int32 for int property");
            }
            out = static_cast<int32_t>(val.GetInt());
            return McpStatus::Success();
        }
        case MaterialPropertyType::UINT: {
            if (!val.IsUint()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected uint32 for uint property");
            }
            out = static_cast<uint32_t>(val.GetUint());
            return McpStatus::Success();
        }
        case MaterialPropertyType::BOOL: {
            if (!val.IsBool()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected boolean for bool property");
            }
            out = val.GetBool();
            return McpStatus::Success();
        }
        case MaterialPropertyType::TEXTURE2D:
        case MaterialPropertyType::TEXTURE_CUBE: {
            if (!val.IsString()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected texture asset UUID string");
            }
            if (val.GetStringLength() == 0) {
                out = Uuid{};
                return McpStatus::Success();
            }
            const Uuid texId = Uuid::CreateFromString(val.GetString());
            if (!static_cast<bool>(texId)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid texture asset UUID string");
            }
            out = texId;
            return McpStatus::Success();
        }
        case MaterialPropertyType::SAMPLER: {
            if (!val.IsObject()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected object for sampler property");
            }
            Sampler::Descriptor desc;
            if (!ParseBoundedEnum(val, "magFilter", desc.magFilter, Filter::END) ||
                !ParseBoundedEnum(val, "minFilter", desc.minFilter, Filter::END) ||
                !ParseBoundedEnum(val, "mipmapMode", desc.mipmapMode, MipFilter::END) ||
                !ParseBoundedEnum(val, "addressModeU", desc.addressModeU, WrapMode::END) ||
                !ParseBoundedEnum(val, "addressModeV", desc.addressModeV, WrapMode::END) ||
                !ParseBoundedEnum(val, "addressModeW", desc.addressModeW, WrapMode::END)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "sampler filter/wrap enum value out of range");
            }
            for (const auto &[k, field] :
                 {std::pair{"minLod", &desc.minLod}, {"maxLod", &desc.maxLod}, {"maxAnisotropy", &desc.maxAnisotropy}}) {
                if (val.HasMember(k)) {
                    if (!val[k].IsNumber()) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("sampler field must be number: ") + k);
                    }
                    *field = static_cast<float>(val[k].GetDouble());
                }
            }
            if (val.HasMember("anisotropyEnable")) {
                if (!val["anisotropyEnable"].IsBool()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "sampler anisotropyEnable must be boolean");
                }
                desc.anisotropyEnable = val["anisotropyEnable"].GetBool();
            }
            if (!IsValidMaterialSampler(desc)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "sampler descriptor failed material validation");
            }
            out = desc;
            return McpStatus::Success();
        }
        case MaterialPropertyType::END:
            break;
        }
        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unsupported material property type");
    }

    JsonValue MaterialPropertyValueToJson(const MaterialPropertyValue &val, JsonAlloc &alloc)
    {
        return std::visit(
            [&alloc](const auto &v) -> JsonValue {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, float>) {
                    return JsonValue(static_cast<double>(v));
                } else if constexpr (std::is_same_v<T, int32_t>) {
                    return JsonValue(v);
                } else if constexpr (std::is_same_v<T, uint32_t>) {
                    return JsonValue(v);
                } else if constexpr (std::is_same_v<T, bool>) {
                    return JsonValue(v);
                } else if constexpr (std::is_same_v<T, Uuid>) {
                    const std::string s = static_cast<bool>(v) ? v.ToString() : std::string();
                    JsonValue         j;
                    j.SetString(s.data(), static_cast<rapidjson::SizeType>(s.size()), alloc);
                    return j;
                } else if constexpr (std::is_same_v<T, Sampler::Descriptor>) {
                    JsonValue obj(rapidjson::kObjectType);
                    obj.AddMember("magFilter", static_cast<uint32_t>(v.magFilter), alloc);
                    obj.AddMember("minFilter", static_cast<uint32_t>(v.minFilter), alloc);
                    obj.AddMember("mipmapMode", static_cast<uint32_t>(v.mipmapMode), alloc);
                    obj.AddMember("addressModeU", static_cast<uint32_t>(v.addressModeU), alloc);
                    obj.AddMember("addressModeV", static_cast<uint32_t>(v.addressModeV), alloc);
                    obj.AddMember("addressModeW", static_cast<uint32_t>(v.addressModeW), alloc);
                    obj.AddMember("minLod", static_cast<double>(v.minLod), alloc);
                    obj.AddMember("maxLod", static_cast<double>(v.maxLod), alloc);
                    obj.AddMember("maxAnisotropy", static_cast<double>(v.maxAnisotropy), alloc);
                    obj.AddMember("anisotropyEnable", v.anisotropyEnable, alloc);
                    return obj;
                } else {
                    constexpr std::size_t n = sizeof(v.v) / sizeof(float);
                    JsonValue             arr(rapidjson::kArrayType);
                    for (std::size_t i = 0; i < n; ++i) {
                        arr.PushBack(static_cast<double>(v.v[i]), alloc);
                    }
                    return arr;
                }
            },
            val);
    }

    // ---- Source asset resolution & read helpers ----

    bool ReadRegisteredSourceText(const Uuid &id, std::string &outText, std::string &outPath)
    {
        outText.clear();
        outPath.clear();
        auto *db = AssetDataBase::Get();
        if (db == nullptr || !static_cast<bool>(id)) {
            return false;
        }
        const auto snap = db->CaptureSource(id);
        if (snap.source == nullptr) {
            return false;
        }
        outPath = snap.source->path.GetStr();
        FilePtr file;
        if (snap.filesystem != nullptr) {
            file = snap.filesystem->OpenFile(snap.source->path);
        } else {
            file = db->OpenFile(snap.source);
        }
        if (file == nullptr) {
            return false;
        }
        return file->ReadString(outText);
    }

    McpStatus ResolveExistingSource(const JsonValue &args, Uuid &outUuid, std::string &outDisplayPath)
    {
        outUuid = {};
        outDisplayPath.clear();
        auto *catalog = sky::editor::EditorAssetCatalog::Get();
        auto *db      = AssetDataBase::Get();

        if (args.HasMember("assetUuid") && args["assetUuid"].IsString() && args["assetUuid"].GetStringLength() > 0) {
            outUuid = Uuid::CreateFromString(args["assetUuid"].GetString());
            if (!static_cast<bool>(outUuid)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'assetUuid' format");
            }
            if (catalog != nullptr) {
                sky::editor::EditorAssetItem item;
                if (catalog->Find(outUuid, item)) {
                    outDisplayPath = item.path;
                    return McpStatus::Success();
                }
            }
            if (db != nullptr) {
                if (const auto src = db->FindAsset(outUuid); src != nullptr) {
                    outDisplayPath = src->path.GetStr();
                    return McpStatus::Success();
                }
            }
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "source asset not found for uuid");
        }

        if (args.HasMember("path") && args["path"].IsString() && args["path"].GetStringLength() > 0) {
            const std::string reqPath = args["path"].GetString();
            if (catalog != nullptr) {
                sky::editor::EditorAssetItem item;
                if (catalog->FindByPath(reqPath, item)) {
                    outUuid        = item.uuid;
                    outDisplayPath = item.path;
                    return McpStatus::Success();
                }
            }
            if (db != nullptr) {
                if (const auto src = db->FindAsset(FilePath(reqPath)); src != nullptr) {
                    outUuid        = src->uuid;
                    outDisplayPath = src->path.GetStr();
                    return McpStatus::Success();
                }
            }
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "source asset not found at path: " + reqPath);
        }

        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "specify either 'assetUuid' or 'path'");
    }

    McpStatus CheckWritableDisplayPath(const std::string &displayPath, bool overwrite, Uuid &outExpectedOwner)
    {
        outExpectedOwner = {};
        if (auto *catalog = sky::editor::EditorAssetCatalog::Get(); catalog != nullptr) {
            sky::editor::EditorAssetItem existing;
            if (catalog->FindByPath(displayPath, existing)) {
                if (!existing.writable) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "target mount is read-only: " + displayPath);
                }
                if (!overwrite) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "asset already exists (set overwrite=true): " + displayPath);
                }
                outExpectedOwner = existing.uuid;
            }
        }
        return McpStatus::Success();
    }

    // ---- SceneDocument-first StaticMesh spawn/attach helpers ----

    struct EditableSceneContext {
        sky::editor::EditorHostServices services;
        sky::editor::SceneDocument     *document    = nullptr;
        World                          *world       = nullptr;
        bool                            directWorld = false;

        World *CurrentWorld() const
        {
            if (document != nullptr && document->GetWorld() != nullptr) {
                return document->GetWorld();
            }
            return world;
        }

        bool UsesSceneDocumentCommands() const
        {
            return document != nullptr && !directWorld;
        }
    };

    McpStatus RequireEditableScene(EditableSceneContext &out)
    {
        out          = {};
        out.services = sky::editor::EditorHostServiceRegistry::Get()->GetServices();
        if (out.services.playSession != nullptr && out.services.playSession->GetState() != sky::editor::PlayState::Editing) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "cannot mutate edit scene while Play-In-Editor is active");
        }
        if (out.services.getSceneDocument) {
            out.document = out.services.getSceneDocument();
        }
        if (out.document != nullptr) {
            if (out.document->IsReadOnly()) {
                const std::string reason = out.document->GetReadOnlyReason();
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        reason.empty() ? "active scene document is read-only" : reason);
            }
            out.world = out.document->GetWorld();
            if (out.world == nullptr) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active scene document has no loaded world");
            }
            out.directWorld = out.document->AllowsDirectWorldEditing() && !out.document->SupportsStructureCommands();
            return McpStatus::Success();
        }

        auto *worldCtx = sky::editor::EditorWorldContext::Get();
        if (worldCtx == nullptr || worldCtx->GetWorld() == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        }
        if (!worldCtx->IsEditable()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "editor world is currently read-only");
        }
        out.world       = worldCtx->GetWorld();
        out.directWorld = true;
        return McpStatus::Success();
    }

    World *ResolveBoundEditableWorld(const Uuid &expectedRuntimeId)
    {
        auto *ctx   = sky::editor::EditorWorldContext::Get();
        auto *world = (ctx != nullptr && ctx->IsEditable()) ? ctx->GetWorld() : nullptr;
        if (world == nullptr || world->GetRuntimeId() != expectedRuntimeId) {
            return nullptr;
        }
        return world;
    }

    void RollbackCommands(std::vector<sky::editor::UndoCommandPtr> &executed)
    {
        for (size_t i = executed.size(); i > 0; --i) {
            (void)executed[i - 1]->TryUndo();
        }
        executed.clear();
    }

    class PreExecutedBatchCommand final : public sky::editor::UndoCommand {
    public:
        PreExecutedBatchCommand(std::string inName, std::vector<sky::editor::UndoCommandPtr> inCommands)
            : UndoCommand(std::move(inName)), commands(std::move(inCommands)), initiallyApplied(true)
        {
        }

        ~PreExecutedBatchCommand() override
        {
            if (initiallyApplied && !commands.empty()) {
                RollbackCommands(commands);
            }
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override
        {
            if (initiallyApplied) {
                initiallyApplied = false;
                return true;
            }
            size_t done = 0;
            for (; done < commands.size(); ++done) {
                if (!commands[done]->TryDo()) {
                    while (done > 0) {
                        (void)commands[--done]->TryUndo();
                    }
                    return false;
                }
            }
            return true;
        }

        bool TryUndo() override
        {
            for (size_t i = commands.size(); i > 0; --i) {
                if (!commands[i - 1]->TryUndo()) {
                    for (size_t restore = i; restore < commands.size(); ++restore) {
                        (void)commands[restore]->TryDo();
                    }
                    return false;
                }
            }
            return true;
        }

    private:
        std::vector<sky::editor::UndoCommandPtr> commands;
        bool                                     initiallyApplied = true;
    };

    class DirectSpawnActorCommand final : public sky::editor::UndoCommand {
    public:
        DirectSpawnActorCommand(Uuid inWorldId, std::unique_ptr<Actor> inActor, Uuid inParentUuid)
            : UndoCommand("MCP: model_create_procedural (spawn)")
            , worldRuntimeId(inWorldId)
            , actorUuid(inActor != nullptr ? inActor->GetUuid() : Uuid{})
            , parentUuid(inParentUuid)
            , detachedActor(std::move(inActor))
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            if (world == nullptr || detachedActor == nullptr) {
                return false;
            }
            Actor *attached = world->TryAttachToWorld(detachedActor);
            if (attached == nullptr) {
                return false;
            }
            if (static_cast<bool>(parentUuid)) {
                if (auto *parent = world->GetActorByUuid(parentUuid); parent != nullptr) {
                    if (auto *trans = attached->GetComponent<TransformComponent>(); trans != nullptr) {
                        const Transform local = trans->GetLocalTransform();
                        attached->SetParent(parent);
                        trans->SetLocalTransform(local);
                    } else {
                        attached->SetParent(parent);
                    }
                }
            }
            return true;
        }

        bool TryUndo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                return false;
            }
            detachedActor = world->DetachFromWorld(actor);
            return detachedActor != nullptr;
        }

    private:
        Uuid                   worldRuntimeId;
        Uuid                   actorUuid;
        Uuid                   parentUuid;
        std::unique_ptr<Actor> detachedActor;
    };

    class DirectAttachComponentCommand final : public sky::editor::UndoCommand {
    public:
        DirectAttachComponentCommand(Uuid inWorldId, Uuid inActorId, Uuid inCompTypeId)
            : UndoCommand("MCP: attach StaticMeshComponent")
            , worldRuntimeId(inWorldId)
            , actorUuid(inActorId)
            , compTypeId(inCompTypeId)
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr || actor->HasComponent(compTypeId)) {
                return false;
            }
            if (detached == nullptr) {
                detached = ComponentFactory::Get()->Create(compTypeId);
                if (detached == nullptr) {
                    return false;
                }
            }
            return actor->AttachComponent(detached);
        }

        bool TryUndo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                return false;
            }
            detached = actor->DetachComponent(compTypeId);
            return detached != nullptr;
        }

    private:
        Uuid                worldRuntimeId;
        Uuid                actorUuid;
        Uuid                compTypeId;
        Actor::ComponentPtr detached;
    };

    class DirectSetPersistentFieldCommand final : public sky::editor::UndoCommand {
    public:
        DirectSetPersistentFieldCommand(Uuid inWorldId, Uuid inActorId, Uuid inCompTypeId, std::string inField, Any inOldVal, Any inNewVal)
            : UndoCommand("MCP: set StaticMeshComponent field")
            , worldRuntimeId(inWorldId)
            , actorUuid(inActorId)
            , compTypeId(inCompTypeId)
            , fieldName(std::move(inField))
            , oldVal(std::move(inOldVal))
            , newVal(std::move(inNewVal))
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override { return Apply(newVal); }
        bool TryUndo() override { return Apply(oldVal); }

    private:
        bool Apply(const Any &val)
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            auto *comp  = actor != nullptr ? actor->GetComponent(compTypeId) : nullptr;
            if (comp == nullptr) {
                return false;
            }
            std::string err;
            return comp->SetPersistentField(fieldName, val, &err);
        }

        Uuid        worldRuntimeId;
        Uuid        actorUuid;
        Uuid        compTypeId;
        std::string fieldName;
        Any         oldVal;
        Any         newVal;
    };

    McpStatus RunAndPush(sky::editor::UndoCommandPtr cmd, std::vector<sky::editor::UndoCommandPtr> &executed, std::string_view errMsg)
    {
        if (!cmd || !cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, std::string(errMsg));
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    McpStatus ApplyStaticMeshFieldOnSceneDocument(sky::editor::SceneDocument               &doc,
                                                  const Uuid                               &actorId,
                                                  const Uuid                               &smTypeId,
                                                  const std::string                        &fieldName,
                                                  const Uuid                               &assetUuid,
                                                  std::vector<sky::editor::UndoCommandPtr> &executed)
    {
        auto *propSource = doc.GetPropertySource();
        if (propSource == nullptr) {
            return McpStatus::Error(McpErrorCode::UNSUPPORTED, "SceneDocument has no IEditorPropertySource");
        }
        const auto objects = propSource->Resolve(actorId);
        const sky::editor::PropertyObject *matched = nullptr;
        for (const auto &obj : objects) {
            if (obj.object == nullptr || obj.type == nullptr) {
                continue;
            }
            if (obj.category == "StaticMeshComponent" || obj.ownerTypeId == smTypeId ||
                (obj.type->info != nullptr && obj.type->info->name == "StaticMeshComponentData")) {
                matched = &obj;
                break;
            }
        }
        if (matched == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "StaticMeshComponent property object not exposed by SceneDocument");
        }
        const auto memIt = matched->type->members.find(fieldName);
        if (memIt == matched->type->members.end()) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "StaticMeshComponent property not found: " + fieldName);
        }
        sky::editor::PropertyDescriptor desc(matched->object,
                                             &memIt->second,
                                             fieldName,
                                             matched->category.empty() ? std::string("StaticMeshComponent") : matched->category,
                                             matched->ownerTypeId,
                                             smTypeId);
        if (!propSource->CanEditProperty(actorId, desc)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "StaticMeshComponent." + fieldName + " is not editable");
        }
        return RunAndPush(propSource->MakeEditCommand(actorId, desc, Any(assetUuid)), executed,
                          doc.GetLastError().empty() ? ("failed to set StaticMeshComponent." + fieldName) : doc.GetLastError());
    }

    struct MeshAttachOptions {
        bool        spawnActor = false;
        Uuid        attachToActorUuid;
        Uuid        parentUuid;
        Uuid        materialUuid;
        std::string actorName;
        bool        hasTranslation = false;
        bool        hasRotation    = false;
        bool        hasScale       = false;
        Vector3     translation    = VEC3_ZERO;
        Vector3     rotationEuler  = VEC3_ZERO;
        Vector3     scale          = VEC3_ONE;
    };

    McpStatus ParseMeshAttachOptions(const JsonValue &args, const std::string &displayPath, MeshAttachOptions &out)
    {
        out            = {};
        out.spawnActor = args.HasMember("spawnActor") && args["spawnActor"].IsBool() && args["spawnActor"].GetBool();
        if (args.HasMember("attachToActorUuid") && args["attachToActorUuid"].IsString() &&
            args["attachToActorUuid"].GetStringLength() > 0) {
            out.attachToActorUuid = Uuid::CreateFromString(args["attachToActorUuid"].GetString());
            if (!static_cast<bool>(out.attachToActorUuid)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'attachToActorUuid'");
            }
        }
        if (out.spawnActor && static_cast<bool>(out.attachToActorUuid)) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "specify either 'spawnActor' or 'attachToActorUuid', not both");
        }
        if (args.HasMember("parentUuid") && args["parentUuid"].IsString() && args["parentUuid"].GetStringLength() > 0) {
            out.parentUuid = Uuid::CreateFromString(args["parentUuid"].GetString());
            if (!static_cast<bool>(out.parentUuid)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'parentUuid'");
            }
        }
        if (args.HasMember("materialUuid") && args["materialUuid"].IsString() && args["materialUuid"].GetStringLength() > 0) {
            out.materialUuid = Uuid::CreateFromString(args["materialUuid"].GetString());
            if (!static_cast<bool>(out.materialUuid)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'materialUuid'");
            }
        }
        if (args.HasMember("actorName") && args["actorName"].IsString() && args["actorName"].GetStringLength() > 0) {
            out.actorName = args["actorName"].GetString();
        } else {
            out.actorName = std::filesystem::path(displayPath).stem().string();
            if (out.actorName.empty()) {
                out.actorName = "ProceduralMesh";
            }
        }
        if (args.HasMember("translation")) {
            if (!TryParseVec3Array(args["translation"], out.translation)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'translation' must be a 3-number array");
            }
            out.hasTranslation = true;
        }
        if (args.HasMember("rotationEuler")) {
            if (!TryParseVec3Array(args["rotationEuler"], out.rotationEuler)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rotationEuler' must be a 3-number array");
            }
            out.hasRotation = true;
        }
        if (args.HasMember("scale")) {
            if (!TryParseVec3Array(args["scale"], out.scale)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'scale' must be a 3-number array");
            }
            out.hasScale = true;
        }
        return McpStatus::Success();
    }

    McpStatus SpawnOrAttachProceduralMesh(const EditableSceneContext &ctx,
                                          const MeshAttachOptions    &opts,
                                          const Uuid                 &meshUuid,
                                          Uuid                       &outActorUuid)
    {
        outActorUuid = opts.attachToActorUuid;
        const Uuid smTypeId = MakeComponentTypeId("StaticMeshComponent");

        if (ctx.services.beforeSceneEdit) {
            ctx.services.beforeSceneEdit();
        }

        std::vector<sky::editor::UndoCommandPtr> executed;
        auto                                     fail = [&](const McpStatus &st) -> McpStatus {
            RollbackCommands(executed);
            return st;
        };

        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto *doc = ctx.document;
            if (opts.spawnActor) {
                sky::editor::SceneStructureRequest req;
                req.operation     = sky::editor::SceneStructureOperation::CREATE;
                req.parent        = opts.parentUuid;
                req.createdEntity = Uuid::Create();
                req.name          = opts.actorName;
                if (static_cast<bool>(opts.parentUuid)) {
                    if (auto *pActor = ctx.CurrentWorld()->GetActorByUuid(opts.parentUuid); pActor != nullptr) {
                        req.parentIncarnation = pActor->GetIncarnation();
                    }
                }
                if (!doc->CanStructure(req)) {
                    return fail(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        doc->GetLastError().empty() ? "scene document rejected spawning mesh actor" : doc->GetLastError()));
                }
                if (const auto st = RunAndPush(doc->MakeStructureCommand(req), executed, "failed to create actor for procedural mesh");
                    !st) {
                    return fail(st);
                }
                outActorUuid = req.createdEntity;

                if (opts.hasTranslation || opts.hasRotation || opts.hasScale) {
                    sky::editor::SceneTransformState trState;
                    if (!doc->ReadTransform(outActorUuid, trState)) {
                        return fail(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "created actor transform state unavailable"));
                    }
                    Transform after = trState.local;
                    if (opts.hasTranslation) {
                        after.translation = opts.translation;
                    }
                    if (opts.hasRotation) {
                        after.rotation.FromEulerYZX(opts.rotationEuler);
                    }
                    if (opts.hasScale) {
                        after.scale = opts.scale;
                    }
                    if (const auto st = RunAndPush(doc->MakeTransformCommand(trState, after), executed, "failed to set actor transform");
                        !st) {
                        return fail(st);
                    }
                }
            }

            auto *world = ctx.CurrentWorld();
            auto *actor = world != nullptr ? world->GetActorByUuid(outActorUuid) : nullptr;
            if (actor == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found"));
            }

            if (!actor->HasComponent(smTypeId)) {
                if (const auto *info = ComponentFactory::Get()->Find(smTypeId); info != nullptr) {
                    for (const auto &reqSub : info->requiredSubSystems) {
                        if (!WorldSubSystemRegistry::Get().IsRegistered(reqSub)) {
                            return fail(McpStatus::Error(
                                McpErrorCode::CONFLICT_STATE,
                                "required subsystem is unavailable: " + std::string(reqSub.GetStr())));
                        }
                        bool              enabled = false;
                        const std::string subStr(reqSub.GetStr());
                        if (!doc->IsSubSystemEnabled(subStr, enabled) || !enabled) {
                            if (const auto st = RunAndPush(doc->MakeSubSystemEnabledCommand(subStr, true), executed,
                                                           "failed to enable required subsystem: " + subStr);
                                !st) {
                                return fail(st);
                            }
                        }
                    }
                }
                world = ctx.CurrentWorld();
                actor = world != nullptr ? world->GetActorByUuid(outActorUuid) : nullptr;
                if (actor == nullptr) {
                    return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "actor unavailable after subsystem update"));
                }
                sky::editor::SceneComponentRequest compReq;
                compReq.operation     = sky::editor::SceneComponentOperation::ADD;
                compReq.entity        = outActorUuid;
                compReq.incarnation   = actor->GetIncarnation();
                compReq.componentType = smTypeId;
                compReq.revision      = doc->GetEditRevision();
                if (!doc->CanComponent(compReq)) {
                    return fail(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        doc->GetLastError().empty() ? "scene document rejected adding StaticMeshComponent" : doc->GetLastError()));
                }
                if (const auto st = RunAndPush(doc->MakeComponentCommand(compReq), executed, "failed to add StaticMeshComponent"); !st) {
                    return fail(st);
                }
            }

            if (const auto st = ApplyStaticMeshFieldOnSceneDocument(*doc, outActorUuid, smTypeId, "mesh", meshUuid, executed); !st) {
                return fail(st);
            }
            if (static_cast<bool>(opts.materialUuid)) {
                if (const auto st =
                        ApplyStaticMeshFieldOnSceneDocument(*doc, outActorUuid, smTypeId, "material", opts.materialUuid, executed);
                    !st) {
                    return fail(st);
                }
            }
        } else {
            // Direct-world fallback for headless World-only tests.
            auto *world = ctx.CurrentWorld();
            if (opts.spawnActor) {
                auto newActor = std::make_unique<Actor>(Uuid::Create());
                newActor->SetName(opts.actorName);
                auto *trans = newActor->AddComponent<TransformComponent>();
                if (trans != nullptr) {
                    if (opts.hasTranslation) {
                        trans->SetLocalTranslation(opts.translation);
                    }
                    if (opts.hasRotation) {
                        trans->SetLocalRotationEuler(opts.rotationEuler);
                    }
                    if (opts.hasScale) {
                        trans->SetLocalScale(opts.scale);
                    }
                }
                outActorUuid = newActor->GetUuid();
                if (const auto st = RunAndPush(std::make_unique<DirectSpawnActorCommand>(
                                                   world->GetRuntimeId(), std::move(newActor), opts.parentUuid),
                                               executed, "failed to attach spawned actor");
                    !st) {
                    return fail(st);
                }
            }

            auto *actor = world->GetActorByUuid(outActorUuid);
            if (actor == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found"));
            }
            if (!actor->HasComponent(smTypeId)) {
                if (!ComponentFactory::Get()->Contains(smTypeId)) {
                    return fail(McpStatus::Error(McpErrorCode::UNSUPPORTED, "StaticMeshComponent is not registered in ComponentFactory"));
                }
                if (const auto st = RunAndPush(std::make_unique<DirectAttachComponentCommand>(
                                                   world->GetRuntimeId(), outActorUuid, smTypeId),
                                               executed, "failed to attach StaticMeshComponent");
                    !st) {
                    return fail(st);
                }
            }
            auto *comp = actor->GetComponent(smTypeId);
            if (comp == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "StaticMeshComponent unavailable after attach"));
            }
            Uuid oldMesh;
            if (const auto *pType = comp->GetPersistentDataType(); pType != nullptr && comp->GetPersistentData() != nullptr) {
                if (const auto *node = GetTypeNode(pType); node != nullptr) {
                    if (const auto it = node->members.find("mesh"); it != node->members.end() && it->second.getterConstFn != nullptr) {
                        if (Any prev = it->second.getterConstFn(comp->GetPersistentData()); prev.GetAsConst<Uuid>() != nullptr) {
                            oldMesh = *prev.GetAsConst<Uuid>();
                        }
                    }
                }
            }
            if (const auto st = RunAndPush(std::make_unique<DirectSetPersistentFieldCommand>(
                                               world->GetRuntimeId(), outActorUuid, smTypeId, "mesh", Any(oldMesh), Any(meshUuid)),
                                           executed, "failed to set StaticMeshComponent.mesh");
                !st) {
                return fail(st);
            }
            if (static_cast<bool>(opts.materialUuid)) {
                Uuid oldMat;
                if (const auto *pType = comp->GetPersistentDataType(); pType != nullptr && comp->GetPersistentData() != nullptr) {
                    if (const auto *node = GetTypeNode(pType); node != nullptr) {
                        if (const auto it = node->members.find("material");
                            it != node->members.end() && it->second.getterConstFn != nullptr) {
                            if (Any prev = it->second.getterConstFn(comp->GetPersistentData()); prev.GetAsConst<Uuid>() != nullptr) {
                                oldMat = *prev.GetAsConst<Uuid>();
                            }
                        }
                    }
                }
                if (const auto st = RunAndPush(std::make_unique<DirectSetPersistentFieldCommand>(
                                                   world->GetRuntimeId(), outActorUuid, smTypeId, "material", Any(oldMat), Any(opts.materialUuid)),
                                               executed, "failed to set StaticMeshComponent.material");
                    !st) {
                    return fail(st);
                }
            }
        }

        auto      &cmdSvc   = sky::editor::EditorCore::GetCommandService();
        const bool recorded = cmdSvc.Execute(std::make_unique<PreExecutedBatchCommand>(
            opts.spawnActor ? "MCP: model_create_procedural (spawn)" : "MCP: model_create_procedural (attach)", std::move(executed)));
        if (!recorded) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to record procedural mesh scene edit in CommandService");
        }

        if (ctx.services.afterSceneEdit) {
            ctx.services.afterSceneEdit(true);
        }
        sky::editor::EditorCore::GetPropertyChanges().Notify();
        if (auto *reg = McpRegistry::Get(); reg != nullptr) {
            reg->NotifyResourceUpdated("sky://world/hierarchy");
        }
        return McpStatus::Success();
    }

} // namespace

    std::string_view AuroraMcpProvider::GetProviderId() const
    {
        return "sky.mcp.aurora";
    }

    bool AuroraMcpProvider::Register(McpRegistry &reg)
    {
        const auto owner = GetProviderId();
        bool       ok    = true;

        // Tool: material_inspect (Tier 0)
        {
            McpToolDesc desc;
            desc.name = "material_inspect";
            desc.description =
                "Inspect an Aurora .mat or .mati source asset using Aurora's MaterialReflection codec, returning techniques and strictly typed properties.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string","default":""},"path":{"type":"string","default":""}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                Uuid        assetId;
                std::string displayPath;
                if (const auto st = ResolveExistingSource(args, assetId, displayPath); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                std::string text;
                std::string relPath;
                if (!ReadRegisteredSourceText(assetId, text, relPath)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to read material source file")));
                    return;
                }
                const bool isMat  = EndsWithCaseInsensitive(relPath, ".mat");
                const bool isMati = EndsWithCaseInsensitive(relPath, ".mati");
                if (!isMat && !isMati) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "material_inspect supports only .mat and .mati sources")));
                    return;
                }

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", assetId.ToString(), alloc);
                AddStr(outDoc, "path", displayPath.empty() ? relPath : displayPath, alloc);

                IMemoryArchive   mem(text.data(), text.size());
                JsonInputArchive ar(mem);

                if (isMat) {
                    if (GetTypeNode(TypeInfoObj<MaterialAssetData>::Get()->RtInfo()) == nullptr) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "Aurora MaterialAssetData reflection is not initialized")));
                        return;
                    }
                    MaterialAssetData data;
                    ar.LoadValueObject(data);
                    if (!ar.GetError().empty()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "corrupted or invalid .mat source: " + ar.GetError())));
                        return;
                    }
                    std::string valErr;
                    if (!ValidateMaterialAssetData(data, valErr)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, valErr.empty() ? "invalid .mat schema" : valErr)));
                        return;
                    }
                    AddStr(outDoc, "kind", "material", alloc);
                    outDoc.AddMember("version", data.version, alloc);

                    JsonValue techs(rapidjson::kArrayType);
                    for (const auto &t : data.techniques) {
                        JsonValue tObj(rapidjson::kObjectType);
                        AddStr(tObj, "tag", t.tag, alloc);
                        AddStr(tObj, "vertex", t.program.vertex.relativePath, alloc);
                        AddStr(tObj, "fragment", t.program.fragment.relativePath, alloc);
                        JsonValue aliases(rapidjson::kArrayType);
                        for (const auto &a : t.aliases) {
                            JsonValue aObj(rapidjson::kObjectType);
                            AddStr(aObj, "alias", a.alias, alloc);
                            AddStr(aObj, "target", a.target, alloc);
                            aliases.PushBack(aObj, alloc);
                        }
                        tObj.AddMember("aliases", aliases, alloc);
                        techs.PushBack(tObj, alloc);
                    }
                    outDoc.AddMember("techniques", techs, alloc);

                    JsonValue props(rapidjson::kArrayType);
                    for (const auto &p : data.properties) {
                        JsonValue pObj(rapidjson::kObjectType);
                        AddStr(pObj, "name", p.name, alloc);
                        AddStr(pObj, "type", MaterialPropertyTypeToString(p.type), alloc);
                        pObj.AddMember("value", MaterialPropertyValueToJson(p.value, alloc), alloc);
                        props.PushBack(pObj, alloc);
                    }
                    outDoc.AddMember("properties", props, alloc);
                    done(McpToolResult::OkJson(ToJson(outDoc)));
                    return;
                }

                if (GetTypeNode(TypeInfoObj<MaterialInstanceSource>::Get()->RtInfo()) == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "Aurora MaterialInstanceSource reflection is not initialized")));
                    return;
                }
                MaterialInstanceSource src;
                ar.LoadValueObject(src);
                if (!ar.GetError().empty()) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST, "corrupted or invalid .mati source: " + ar.GetError())));
                    return;
                }
                for (const auto &p : src.properties) {
                    if (p.name.empty() || !MaterialPropertyValueMatches(p.type, p.value)) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST, "corrupted or invalid .mati property entry: " + p.name)));
                        return;
                    }
                }
                AddStr(outDoc, "kind", "material_instance", alloc);
                AddStr(outDoc, "materialUuid", static_cast<bool>(src.material) ? src.material.ToString() : std::string(), alloc);

                JsonValue props(rapidjson::kArrayType);
                for (const auto &p : src.properties) {
                    JsonValue pObj(rapidjson::kObjectType);
                    AddStr(pObj, "name", p.name, alloc);
                    AddStr(pObj, "type", MaterialPropertyTypeToString(p.type), alloc);
                    pObj.AddMember("value", MaterialPropertyValueToJson(p.value, alloc), alloc);
                    props.PushBack(pObj, alloc);
                }
                outDoc.AddMember("properties", props, alloc);

                if (static_cast<bool>(src.material)) {
                    std::string parentText;
                    std::string parentPath;
                    if (ReadRegisteredSourceText(src.material, parentText, parentPath)) {
                        IMemoryArchive    pMem(parentText.data(), parentText.size());
                        JsonInputArchive  pAr(pMem);
                        MaterialAssetData parentData;
                        pAr.LoadValueObject(parentData);
                        std::string pErr;
                        if (ValidateMaterialAssetData(parentData, pErr)) {
                            AddStr(outDoc, "parentPath", parentPath, alloc);
                            JsonValue parentProps(rapidjson::kArrayType);
                            for (const auto &pp : parentData.properties) {
                                JsonValue ppObj(rapidjson::kObjectType);
                                AddStr(ppObj, "name", pp.name, alloc);
                                AddStr(ppObj, "type", MaterialPropertyTypeToString(pp.type), alloc);
                                parentProps.PushBack(ppObj, alloc);
                            }
                            outDoc.AddMember("parentProperties", parentProps, alloc);
                        }
                    }
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: material_create_instance (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "material_create_instance";
            desc.description =
                "Create or update a schema-validated .mati MaterialInstance source using Aurora's MaterialReflection codec (no untyped JSON type guessing).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"path":{"type":"string","description":"Writable mount path, e.g. Project/Materials/oak.mati"},"materialUuid":{"type":"string"},"properties":{"description":"Array of {name, type?, value} or object map. When parent .mat exists in AssetDataBase, types and property names are validated against it; otherwise explicit 'type' is required."},"overwrite":{"type":"boolean","default":true},"cook":{"type":"boolean","default":true}},"required":["path","materialUuid"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("path") || !args["path"].IsString() ||
                    args["path"].GetStringLength() == 0 || !args.HasMember("materialUuid") || !args["materialUuid"].IsString() ||
                    args["materialUuid"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST, "expected non-empty string arguments 'path' and 'materialUuid'")));
                    return;
                }
                if (GetTypeNode(TypeInfoObj<MaterialInstanceSource>::Get()->RtInfo()) == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "Aurora MaterialInstanceSource reflection is not initialized")));
                    return;
                }
                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }

                const Uuid parentMatUuid = Uuid::CreateFromString(args["materialUuid"].GetString());
                if (!static_cast<bool>(parentMatUuid)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'materialUuid'")));
                    return;
                }

                std::string displayPath = args["path"].GetString();
                if (!EndsWithCaseInsensitive(displayPath, ".mati")) {
                    displayPath += ".mati";
                }
                const bool overwrite = !args.HasMember("overwrite") || !args["overwrite"].IsBool() || args["overwrite"].GetBool();
                const bool cook      = !args.HasMember("cook") || !args["cook"].IsBool() || args["cook"].GetBool();

                Uuid expectedOwner;
                if (const auto wSt = CheckWritableDisplayPath(displayPath, overwrite, expectedOwner); !wSt) {
                    done(McpToolResult::FromError(wSt));
                    return;
                }

                // Load parent .mat schema when available in AssetDataBase to enforce declared names and types.
                bool                                                   hasParentSchema = false;
                std::unordered_map<std::string, MaterialPropertyType>  parentSchema;
                if (GetTypeNode(TypeInfoObj<MaterialAssetData>::Get()->RtInfo()) != nullptr) {
                    std::string parentText;
                    std::string parentPath;
                    if (ReadRegisteredSourceText(parentMatUuid, parentText, parentPath) && EndsWithCaseInsensitive(parentPath, ".mat")) {
                        IMemoryArchive    pMem(parentText.data(), parentText.size());
                        JsonInputArchive  pAr(pMem);
                        MaterialAssetData parentData;
                        pAr.LoadValueObject(parentData);
                        std::string pErr;
                        if (!ValidateMaterialAssetData(parentData, pErr)) {
                            done(McpToolResult::FromError(McpStatus::Error(
                                McpErrorCode::CONFLICT_STATE,
                                "parent .mat asset failed validation: " + (pErr.empty() ? "invalid schema" : pErr))));
                            return;
                        }
                        hasParentSchema = true;
                        for (const auto &p : parentData.properties) {
                            parentSchema.emplace(p.name, p.type);
                        }
                    }
                }

                MaterialInstanceSource source;
                source.material = parentMatUuid;
                std::unordered_set<std::string> seenNames;

                auto appendProperty = [&](const std::string &propName, const std::string *explicitTypeStr,
                                          const JsonValue &valJson) -> McpStatus {
                    if (propName.empty()) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "property name must not be empty");
                    }
                    if (!seenNames.insert(propName).second) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "duplicate material property override: " + propName);
                    }
                    MaterialPropertyType resolvedType = MaterialPropertyType::END;
                    if (hasParentSchema) {
                        const auto it = parentSchema.find(propName);
                        if (it == parentSchema.end()) {
                            return McpStatus::Error(
                                McpErrorCode::INVALID_REQUEST,
                                "property '" + propName + "' is not declared in parent material (use material_inspect to list properties)");
                        }
                        resolvedType = it->second;
                        if (explicitTypeStr != nullptr && !explicitTypeStr->empty()) {
                            MaterialPropertyType parsedExplicit = MaterialPropertyType::END;
                            if (!ParseMaterialPropertyType(*explicitTypeStr, parsedExplicit)) {
                                return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                                        "unknown material property type: " + *explicitTypeStr);
                            }
                            if (parsedExplicit != resolvedType) {
                                return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                                        "property '" + propName + "' type mismatch: expected '" +
                                                            std::string(MaterialPropertyTypeToString(resolvedType)) + "'");
                            }
                        }
                    } else {
                        if (explicitTypeStr == nullptr || explicitTypeStr->empty()) {
                            return McpStatus::Error(
                                McpErrorCode::INVALID_REQUEST,
                                "parent material source not found in AssetDataBase; explicit 'type' is required for property '" +
                                    propName + "'");
                        }
                        if (!ParseMaterialPropertyType(*explicitTypeStr, resolvedType)) {
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                                    "unknown material property type: " + *explicitTypeStr);
                        }
                    }

                    MaterialPropertyValue typedVal;
                    if (const auto st = ParseTypedMaterialValue(resolvedType, valJson, typedVal); !st) {
                        return McpStatus::Error(st.code, "property '" + propName + "': " + st.message);
                    }
                    if (!MaterialPropertyValueMatches(resolvedType, typedVal)) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                                "property '" + propName + "' value does not match declared MaterialPropertyType");
                    }
                    source.properties.push_back(MaterialPropertyData{propName, resolvedType, std::move(typedVal)});
                    return McpStatus::Success();
                };

                if (args.HasMember("properties")) {
                    const auto &props = args["properties"];
                    if (props.IsArray()) {
                        for (rapidjson::SizeType i = 0; i < props.Size(); ++i) {
                            const auto &entry = props[i];
                            if (!entry.IsObject() || !entry.HasMember("name") || !entry["name"].IsString() || !entry.HasMember("value")) {
                                done(McpToolResult::FromError(McpStatus::Error(
                                    McpErrorCode::INVALID_REQUEST,
                                    "array 'properties' entries must be objects with 'name', optional 'type', and 'value'")));
                                return;
                            }
                            std::string        typeStr;
                            const std::string *typePtr = nullptr;
                            if (entry.HasMember("type")) {
                                if (!entry["type"].IsString()) {
                                    done(McpToolResult::FromError(
                                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "property 'type' must be a string")));
                                    return;
                                }
                                typeStr = entry["type"].GetString();
                                typePtr = &typeStr;
                            }
                            if (const auto st = appendProperty(entry["name"].GetString(), typePtr, entry["value"]); !st) {
                                done(McpToolResult::FromError(st));
                                return;
                            }
                        }
                    } else if (props.IsObject()) {
                        for (auto it = props.MemberBegin(); it != props.MemberEnd(); ++it) {
                            const std::string propName(it->name.GetString(), it->name.GetStringLength());
                            if (it->value.IsObject() && it->value.HasMember("value") &&
                                (it->value.HasMember("type") || it->value.MemberCount() == 1)) {
                                std::string        typeStr;
                                const std::string *typePtr = nullptr;
                                if (it->value.HasMember("type")) {
                                    if (!it->value["type"].IsString()) {
                                        done(McpToolResult::FromError(
                                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "property 'type' must be a string")));
                                        return;
                                    }
                                    typeStr = it->value["type"].GetString();
                                    typePtr = &typeStr;
                                }
                                if (const auto st = appendProperty(propName, typePtr, it->value["value"]); !st) {
                                    done(McpToolResult::FromError(st));
                                    return;
                                }
                            } else {
                                if (const auto st = appendProperty(propName, nullptr, it->value); !st) {
                                    done(McpToolResult::FromError(st));
                                    return;
                                }
                            }
                        }
                    } else {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST, "'properties' must be an array of {name,type?,value} or an object")));
                        return;
                    }
                }

                // Emit canonical .mati JSON through Aurora's registered MaterialInstanceSource codec.
                OMemoryArchive saveMem;
                {
                    JsonOutputArchive outAr(saveMem);
                    outAr.SaveValueObject(source);
                }
                const std::string matiJson(saveMem.Data(), saveMem.Size());
                if (matiJson.empty()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to serialize MaterialInstanceSource")));
                    return;
                }

                Uuid       savedUuid;
                const auto saveStatus = mutSvc->SaveGeneratedSource(displayPath, expectedOwner, matiJson, savedUuid);
                if (!static_cast<bool>(saveStatus) || !static_cast<bool>(savedUuid)) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        saveStatus.message.empty() ? "failed to save .mati source (check writable mount)" : saveStatus.message)));
                    return;
                }

                bool cookQueued = false;
                if (cook) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }

                LOG_I(AUDIT_TAG, "tool=material_create_instance path=%s uuid=%s parent=%s props=%u validatedAgainstParent=%d",
                      displayPath.c_str(), savedUuid.ToString().c_str(), parentMatUuid.ToString().c_str(),
                      static_cast<uint32_t>(source.properties.size()), hasParentSchema ? 1 : 0);

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", displayPath, alloc);
                AddStr(outDoc, "materialUuid", parentMatUuid.ToString(), alloc);
                outDoc.AddMember("propertyCount", static_cast<uint64_t>(source.properties.size()), alloc);
                outDoc.AddMember("validatedAgainstParent", hasParentSchema, alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: model_create_procedural (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "model_create_procedural";
            desc.description =
                "Validate and save a declarative .skymesh procedural mesh recipe (primitives, organic sdf_sculpt, and modifiers), optionally cook it, and optionally spawn/attach an actor via SceneDocument.";
            desc.inputSchemaJson =
                R"json({"type":"object","properties":{"path":{"type":"string","description":"Writable mount path, e.g. Project/Models/chair.skymesh"},"recipe":{"type":"object"},"recipeJson":{"type":"string"},"overwrite":{"type":"boolean","default":true},"cook":{"type":"boolean","default":true},"spawnActor":{"type":"boolean","default":false},"attachToActorUuid":{"type":"string","default":""},"actorName":{"type":"string","default":""},"parentUuid":{"type":"string","default":""},"materialUuid":{"type":"string","default":""},"translation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"rotationEuler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Euler rotation in degrees (YZX order)"},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},"required":["path"]})json";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("path") || !args["path"].IsString() ||
                    args["path"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected non-empty string 'path'")));
                    return;
                }
                std::string recipeText;
                if (args.HasMember("recipe") && args["recipe"].IsObject()) {
                    recipeText = ToJson(args["recipe"]);
                } else if (args.HasMember("recipeJson") && args["recipeJson"].IsString()) {
                    recipeText = args["recipeJson"].GetString();
                } else {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected object 'recipe' or string 'recipeJson'")));
                    return;
                }

                cook::ProceduralMeshResult evalResult;
                const auto                 evalSt = cook::EvaluateProceduralMeshRecipe(recipeText, evalResult);
                if (!evalSt) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, evalSt.message)));
                    return;
                }
                if (evalResult.triangleCount > kMaxProceduralTriangles) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST,
                        "procedural recipe exceeds interactive triangle budget (" + std::to_string(kMaxProceduralTriangles) + ")")));
                    return;
                }

                std::string displayPath = args["path"].GetString();
                if (!EndsWithCaseInsensitive(displayPath, ".skymesh")) {
                    displayPath += ".skymesh";
                }
                const bool overwrite = !args.HasMember("overwrite") || !args["overwrite"].IsBool() || args["overwrite"].GetBool();
                const bool cookFlag  = !args.HasMember("cook") || !args["cook"].IsBool() || args["cook"].GetBool();

                MeshAttachOptions attachOpts;
                if (const auto aSt = ParseMeshAttachOptions(args, displayPath, attachOpts); !aSt) {
                    done(McpToolResult::FromError(aSt));
                    return;
                }
                const bool needsScene = attachOpts.spawnActor || static_cast<bool>(attachOpts.attachToActorUuid);
                EditableSceneContext sceneCtx;
                if (needsScene) {
                    if (const auto sSt = RequireEditableScene(sceneCtx); !sSt) {
                        done(McpToolResult::FromError(sSt));
                        return;
                    }
                    auto *world = sceneCtx.CurrentWorld();
                    if (static_cast<bool>(attachOpts.attachToActorUuid) &&
                        world->GetActorByUuid(attachOpts.attachToActorUuid) == nullptr) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "attachToActorUuid not found")));
                        return;
                    }
                    if (static_cast<bool>(attachOpts.parentUuid) && world->GetActorByUuid(attachOpts.parentUuid) == nullptr) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "parentUuid not found")));
                        return;
                    }
                }

                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }
                Uuid expectedOwner;
                if (const auto wSt = CheckWritableDisplayPath(displayPath, overwrite, expectedOwner); !wSt) {
                    done(McpToolResult::FromError(wSt));
                    return;
                }

                Uuid       savedUuid;
                const auto saveSt = mutSvc->SaveGeneratedSource(displayPath, expectedOwner, recipeText, savedUuid);
                if (!static_cast<bool>(saveSt) || !static_cast<bool>(savedUuid)) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        saveSt.message.empty() ? "failed to save .skymesh source (check writable mount)" : saveSt.message)));
                    return;
                }

                bool cookQueued = false;
                if (cookFlag) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }

                Uuid actorUuid;
                if (needsScene) {
                    if (const auto scSt = SpawnOrAttachProceduralMesh(sceneCtx, attachOpts, savedUuid, actorUuid); !scSt) {
                        done(McpToolResult::FromError(scSt));
                        return;
                    }
                }

                LOG_I(AUDIT_TAG, "tool=model_create_procedural path=%s uuid=%s verts=%u tris=%u parts=%u",
                      displayPath.c_str(), savedUuid.ToString().c_str(), evalResult.vertexCount, evalResult.triangleCount,
                      static_cast<uint32_t>(evalResult.parts.size()));

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", displayPath, alloc);
                outDoc.AddMember("vertexCount", evalResult.vertexCount, alloc);
                outDoc.AddMember("triangleCount", evalResult.triangleCount, alloc);
                outDoc.AddMember("partCount", static_cast<uint64_t>(evalResult.parts.size()), alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                JsonValue bMin(rapidjson::kArrayType);
                bMin.PushBack(evalResult.boundsMin.x, alloc).PushBack(evalResult.boundsMin.y, alloc).PushBack(evalResult.boundsMin.z, alloc);
                JsonValue bMax(rapidjson::kArrayType);
                bMax.PushBack(evalResult.boundsMax.x, alloc).PushBack(evalResult.boundsMax.y, alloc).PushBack(evalResult.boundsMax.z, alloc);
                outDoc.AddMember("boundsMin", bMin, alloc);
                outDoc.AddMember("boundsMax", bMax, alloc);
                if (static_cast<bool>(actorUuid)) {
                    AddStr(outDoc, "actorUuid", actorUuid.ToString(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: model_edit_procedural (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "model_edit_procedural";
            desc.description =
                "Incrementally patch an existing .skymesh recipe (upsertNodes, removeNodeIds, materials, pivot, optimize) while preserving its asset UUID.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string","default":""},"path":{"type":"string","default":""},"patch":{"type":"object"},"patchJson":{"type":"string"},"cook":{"type":"boolean","default":true}}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                std::string patchText;
                if (args.HasMember("patch") && args["patch"].IsObject()) {
                    patchText = ToJson(args["patch"]);
                } else if (args.HasMember("patchJson") && args["patchJson"].IsString()) {
                    patchText = args["patchJson"].GetString();
                } else {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected object 'patch' or string 'patchJson'")));
                    return;
                }

                Uuid        existingUuid;
                std::string displayPath;
                if (const auto st = ResolveExistingSource(args, existingUuid, displayPath); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                std::string existingJson;
                std::string relPath;
                if (!ReadRegisteredSourceText(existingUuid, existingJson, relPath)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to read existing .skymesh file")));
                    return;
                }
                if (!EndsWithCaseInsensitive(relPath, ".skymesh")) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "model_edit_procedural requires a .skymesh source asset")));
                    return;
                }

                std::string updatedJson;
                if (const auto pSt = cook::PatchProceduralMeshRecipeJson(existingJson, patchText, updatedJson); !pSt) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, pSt.message)));
                    return;
                }
                cook::ProceduralMeshResult evalResult;
                if (const auto eSt = cook::EvaluateProceduralMeshRecipe(updatedJson, evalResult); !eSt) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, eSt.message)));
                    return;
                }
                if (evalResult.triangleCount > kMaxProceduralTriangles) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST,
                        "patched procedural recipe exceeds interactive triangle budget (" + std::to_string(kMaxProceduralTriangles) + ")")));
                    return;
                }

                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }

                Uuid       savedUuid;
                const auto saveSt = mutSvc->SaveGeneratedSource(displayPath, existingUuid, updatedJson, savedUuid);
                if (!static_cast<bool>(saveSt) || !static_cast<bool>(savedUuid)) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        saveSt.message.empty() ? "failed to save patched .skymesh (check writable mount)" : saveSt.message)));
                    return;
                }

                const bool cookFlag   = !args.HasMember("cook") || !args["cook"].IsBool() || args["cook"].GetBool();
                bool       cookQueued = false;
                if (cookFlag) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }

                LOG_I(AUDIT_TAG, "tool=model_edit_procedural path=%s uuid=%s verts=%u tris=%u",
                      displayPath.c_str(), savedUuid.ToString().c_str(), evalResult.vertexCount, evalResult.triangleCount);

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", displayPath, alloc);
                outDoc.AddMember("vertexCount", evalResult.vertexCount, alloc);
                outDoc.AddMember("triangleCount", evalResult.triangleCount, alloc);
                outDoc.AddMember("partCount", static_cast<uint64_t>(evalResult.parts.size()), alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                JsonValue bMin(rapidjson::kArrayType);
                bMin.PushBack(evalResult.boundsMin.x, alloc).PushBack(evalResult.boundsMin.y, alloc).PushBack(evalResult.boundsMin.z, alloc);
                JsonValue bMax(rapidjson::kArrayType);
                bMax.PushBack(evalResult.boundsMax.x, alloc).PushBack(evalResult.boundsMax.y, alloc).PushBack(evalResult.boundsMax.z, alloc);
                outDoc.AddMember("boundsMin", bMin, alloc);
                outDoc.AddMember("boundsMax", bMax, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: model_import (Tier 2)
        {
            McpToolDesc desc;
            desc.name        = "model_import";
            desc.description = "Import an external 3D model file (.glb, .gltf, .fbx, .obj, .skymesh) into a writable project mount via AssetMutationService.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"sourceFile":{"type":"string"},"destPath":{"type":"string","description":"Writable mount path, e.g. Project/Models/prop.glb"},"cook":{"type":"boolean","default":true}},"required":["sourceFile","destPath"]})";
            desc.requiredTier    = McpPermissionTier::ASSET_AND_CONSOLE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("sourceFile") || !args["sourceFile"].IsString() ||
                    args["sourceFile"].GetStringLength() == 0 || !args.HasMember("destPath") || !args["destPath"].IsString() ||
                    args["destPath"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST, "expected non-empty string arguments 'sourceFile' and 'destPath'")));
                    return;
                }
                const std::string sourceFile = args["sourceFile"].GetString();
                const std::string destPath   = args["destPath"].GetString();
                const std::string ext        = ToLowerCopy(std::filesystem::path(sourceFile).extension().string());
                if (ext != ".glb" && ext != ".gltf" && ext != ".fbx" && ext != ".obj" && ext != ".skymesh") {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST, "unsupported model extension (expected .glb/.gltf/.fbx/.obj/.skymesh): " + ext)));
                    return;
                }
                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }
                const bool cook = !args.HasMember("cook") || !args["cook"].IsBool() || args["cook"].GetBool();
                const Uuid id   = mutSvc->Import(sourceFile, destPath, cook);
                if (!static_cast<bool>(id)) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE, "model import rejected or destination mount is read-only")));
                    return;
                }
                LOG_I(AUDIT_TAG, "tool=model_import src=%s dest=%s uuid=%s cook=%d",
                      sourceFile.c_str(), destPath.c_str(), id.ToString().c_str(), cook ? 1 : 0);

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", id.ToString(), alloc);
                AddStr(outDoc, "destPath", destPath, alloc);
                outDoc.AddMember("cookQueued", cook, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        return ok;
    }

    void AuroraMcpProvider::Unregister(McpRegistry &reg)
    {
        reg.UnregisterByOwner(GetProviderId());
    }

} // namespace sky::aurora::editor
