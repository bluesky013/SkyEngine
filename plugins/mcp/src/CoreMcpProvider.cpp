//
// Created on 2026/12/15.
//

#include "CoreMcpProvider.h"

#include <core/console/CVar.h>
#include <core/console/CommandRegistry.h>
#include <framework/serialization/SerializationContext.h>
#include <mcp/McpRegistry.h>
#include <mcp/McpSchemaBuilder.h>
#include <mcp_ipc/McpIpc.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <script/IScriptBackend.h>
#include <script/ScriptBackendRegistry.h>

#include <algorithm>
#include <string>
#include <vector>

namespace sky::mcp {
namespace {

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    void AddStr(JsonValue &obj, const char *key, std::string_view value, JsonAlloc &alloc)
    {
        JsonValue v;
        v.SetString(value.data(), static_cast<rapidjson::SizeType>(value.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

    std::string ToJson(const rapidjson::Document &doc)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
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

} // namespace

    CoreMcpProvider::CoreMcpProvider(std::string inHostAppName, McpPermissionTier inMaxTier)
        : state(std::make_shared<State>())
    {
        state->hostAppName = std::move(inHostAppName);
        state->maxTier     = inMaxTier;
    }

    std::string_view CoreMcpProvider::GetProviderId() const
    {
        return "sky.mcp.core";
    }

    bool CoreMcpProvider::Register(McpRegistry &reg)
    {
        const auto owner     = GetProviderId();
        bool       ok        = true;
        auto       weakState = std::weak_ptr<State>(state);

        // Resource: sky://engine/info
        {
            McpResourceDesc desc;
            desc.uri          = "sky://engine/info";
            desc.name         = "Engine Info";
            desc.description  = "Runtime process metadata, active MCP permission tier, and registered script backends.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [weakState](const McpResourceReadRequest &req) {
                const auto s = weakState.lock();
                if (s == nullptr) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::CANCELLED, "core MCP provider stopped"));
                }
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                AddStr(doc, "engine", "SkyEngine2", alloc);
                AddStr(doc, "hostApp", s->hostAppName, alloc);
                doc.AddMember("pid", GetCurrentProcessIdPortable(), alloc);
                AddStr(doc, "maxTier", McpPermissionTierToString(s->maxTier), alloc);

                JsonValue backends(rapidjson::kArrayType);
                for (const auto &lang : script::ScriptBackendRegistry::Get().GetLanguageIds()) {
                    JsonValue v;
                    v.SetString(lang.data(), static_cast<rapidjson::SizeType>(lang.size()), alloc);
                    backends.PushBack(v, alloc);
                }
                doc.AddMember("scriptBackends", backends, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Resource: sky://reflection/types
        {
            McpResourceDesc desc;
            desc.uri          = "sky://reflection/types";
            desc.name         = "Reflected Types";
            desc.description  = "Sorted list of all C++ types registered in SerializationContext.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                auto *ctx = SerializationContext::Get();
                if (ctx == nullptr) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "SerializationContext unavailable"));
                }
                std::vector<std::string> names;
                const auto              &all = ctx->GetAllTypes();
                names.reserve(all.size());
                for (const auto &entry : all) {
                    names.emplace_back(entry.first);
                }
                std::sort(names.begin(), names.end());

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("count", static_cast<uint64_t>(names.size()), alloc);
                JsonValue arr(rapidjson::kArrayType);
                for (const auto &n : names) {
                    JsonValue v;
                    v.SetString(n.data(), static_cast<rapidjson::SizeType>(n.size()), alloc);
                    arr.PushBack(v, alloc);
                }
                doc.AddMember("types", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Resource template: sky://reflection/type/{name}
        {
            McpResourceDesc desc;
            desc.uri          = "sky://reflection/type/{name}";
            desc.isTemplate   = true;
            desc.name         = "Reflected Type Schema";
            desc.description  = "JSON Schema and reflected member/function metadata for a registered C++ type.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                const auto it = req.pathParams.find("name");
                if (it == req.pathParams.end() || it->second.empty()) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing type name parameter"));
                }
                std::string descJson;
                const auto  status = McpSchemaBuilder::DescribeTypeJson(it->second, descJson);
                if (!status) {
                    return McpResourceResult::FromError(req.uri, status);
                }
                return McpResourceResult::Ok(req.uri, std::move(descJson));
            }) && ok;
        }

        // Resource: sky://console/cvars
        {
            McpResourceDesc desc;
            desc.uri          = "sky://console/cvars";
            desc.name         = "Console CVars";
            desc.description  = "Registered engine CVars with current values, types, and descriptions.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                auto *regPtr = CommandRegistry::Get();
                if (regPtr == nullptr) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "CommandRegistry unavailable"));
                }
                std::vector<ICVar *> cvars;
                regPtr->ForEachCVar([&cvars](ICVar *cvar) {
                    if (cvar != nullptr) {
                        cvars.push_back(cvar);
                    }
                });
                std::sort(cvars.begin(), cvars.end(), [](const ICVar *a, const ICVar *b) {
                    return a->GetName() < b->GetName();
                });

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto *cvar : cvars) {
                    JsonValue item(rapidjson::kObjectType);
                    AddStr(item, "name", cvar->GetName(), alloc);
                    AddStr(item, "type", cvar->GetTypeName(), alloc);
                    AddStr(item, "value", cvar->ToString(), alloc);
                    AddStr(item, "description", cvar->GetDesc(), alloc);
                    arr.PushBack(item, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(cvars.size()), alloc);
                doc.AddMember("cvars", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Resource: sky://script/backends
        {
            McpResourceDesc desc;
            desc.uri          = "sky://script/backends";
            desc.name         = "Script Backends";
            desc.description  = "Registered language backends in ScriptBackendRegistry.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                const auto         &scriptReg = script::ScriptBackendRegistry::Get();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto &lang : scriptReg.GetLanguageIds()) {
                    auto *backend = scriptReg.Find(lang);
                    if (backend == nullptr) {
                        continue;
                    }
                    const auto &bDesc = backend->GetDesc();
                    JsonValue   item(rapidjson::kObjectType);
                    AddStr(item, "languageId", bDesc.languageId, alloc);
                    AddStr(item, "displayName", bDesc.displayName, alloc);
                    JsonValue exts(rapidjson::kArrayType);
                    for (const auto &ext : bDesc.fileExtensions) {
                        JsonValue ev;
                        ev.SetString(ext.data(), static_cast<rapidjson::SizeType>(ext.size()), alloc);
                        exts.PushBack(ev, alloc);
                    }
                    item.AddMember("fileExtensions", exts, alloc);
                    arr.PushBack(item, alloc);
                }
                doc.AddMember("backends", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Tool: reflection_describe (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "reflection_describe";
            desc.description = "Return JSON Schema, members, and member functions for a registered C++ type.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"typeName":{"type":"string"},"includeReadOnly":{"type":"boolean","default":true}},"required":["typeName"]})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("typeName") ||
                    !args["typeName"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'typeName'")));
                    return;
                }
                McpSchemaOptions opts;
                if (args.HasMember("includeReadOnly") && args["includeReadOnly"].IsBool()) {
                    opts.includeReadOnly = args["includeReadOnly"].GetBool();
                }
                std::string descJson;
                const auto  status = McpSchemaBuilder::DescribeTypeJson(args["typeName"].GetString(), descJson, opts);
                if (!status) {
                    done(McpToolResult::FromError(status));
                    return;
                }
                done(McpToolResult::OkJson(std::move(descJson)));
            }) && ok;
        }

        // Tool: cvar_get (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "cvar_get";
            desc.description = "Read a registered engine CVar value and metadata by name.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"]})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("name") || !args["name"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'name'")));
                    return;
                }
                auto *cmdReg = CommandRegistry::Get();
                auto *cvar   = cmdReg != nullptr ? cmdReg->FindCVar(args["name"].GetString()) : nullptr;
                if (cvar == nullptr) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::NOT_FOUND, std::string("cvar not found: ") + args["name"].GetString())));
                    return;
                }
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                AddStr(doc, "name", cvar->GetName(), alloc);
                AddStr(doc, "type", cvar->GetTypeName(), alloc);
                AddStr(doc, "value", cvar->ToString(), alloc);
                AddStr(doc, "description", cvar->GetDesc(), alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: cvar_list (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "cvar_list";
            desc.description = "List registered CVars filtered by optional prefix.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"prefix":{"type":"string","default":""}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON object arguments")));
                    return;
                }
                std::string prefix;
                if (args.HasMember("prefix") && args["prefix"].IsString()) {
                    prefix = args["prefix"].GetString();
                }
                auto                *cmdReg = CommandRegistry::Get();
                std::vector<ICVar *> cvars;
                if (cmdReg != nullptr) {
                    cmdReg->ForEachCVar([&](ICVar *cvar) {
                        if (cvar != nullptr &&
                            (prefix.empty() || cvar->GetName().rfind(prefix, 0) == 0)) {
                            cvars.push_back(cvar);
                        }
                    });
                }
                std::sort(cvars.begin(), cvars.end(), [](const ICVar *a, const ICVar *b) {
                    return a->GetName() < b->GetName();
                });

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto *cvar : cvars) {
                    JsonValue item(rapidjson::kObjectType);
                    AddStr(item, "name", cvar->GetName(), alloc);
                    AddStr(item, "type", cvar->GetTypeName(), alloc);
                    AddStr(item, "value", cvar->ToString(), alloc);
                    arr.PushBack(item, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(cvars.size()), alloc);
                doc.AddMember("cvars", arr, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: console_exec (Tier 2 ASSET_AND_CONSOLE)
        {
            McpToolDesc desc;
            desc.name        = "console_exec";
            desc.description = "Execute an engine console command or CVar assignment via CommandShell.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"command":{"type":"string"}},"required":["command"]})";
            desc.requiredTier    = McpPermissionTier::ASSET_AND_CONSOLE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [weakState](const McpToolInvocation &inv, McpContinuation done) {
                const auto s = weakState.lock();
                if (s == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::CANCELLED, "core MCP provider stopped")));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("command") ||
                    !args["command"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'command'")));
                    return;
                }
                const auto          cmdRes = s->commandShell.Execute(args["command"].GetString());
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("ok", cmdRes.status == CommandResult::Status::OK, alloc);
                AddStr(doc, "output", cmdRes.output, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: script_eval (Tier 3 SCRIPT_EXEC, backend-neutral)
        {
            McpToolDesc desc;
            desc.name        = "script_eval";
            desc.description = "Evaluate script source via a registered engine/script backend (disabled unless Tier 3).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"language":{"type":"string"},"source":{"type":"string"},"sourceName":{"type":"string","default":"<mcp>"}},"required":["source"]})";
            desc.requiredTier    = McpPermissionTier::SCRIPT_EXEC;
            desc.readOnlyHint    = false;
            desc.destructiveHint = true;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("source") ||
                    !args["source"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'source'")));
                    return;
                }
                std::string language;
                std::string sourceName = "<mcp>";
                if (args.HasMember("language") && args["language"].IsString()) {
                    language = args["language"].GetString();
                }
                if (args.HasMember("sourceName") && args["sourceName"].IsString()) {
                    sourceName = args["sourceName"].GetString();
                }

                auto &scriptReg = script::ScriptBackendRegistry::Get();
                if (language.empty()) {
                    std::vector<std::string> evalCapable;
                    for (const auto &lang : scriptReg.GetLanguageIds()) {
                        auto *candidate = scriptReg.Find(lang);
                        if (candidate != nullptr &&
                            script::HasCapability(candidate->GetDesc().capabilities, script::ScriptCapabilities::EVAL_STRING)) {
                            evalCapable.push_back(lang);
                        }
                    }
                    if (evalCapable.size() == 1) {
                        language = evalCapable.front();
                    } else if (evalCapable.empty()) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::NOT_FOUND, "no EVAL_STRING-capable script backend is registered")));
                        return;
                    } else {
                        std::string joined;
                        for (size_t i = 0; i < evalCapable.size(); ++i) {
                            if (i > 0) {
                                joined += ", ";
                            }
                            joined += evalCapable[i];
                        }
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST,
                            "specify 'language'; available eval backends: " + joined)));
                        return;
                    }
                }

                auto *backend = scriptReg.Find(language);
                if (backend == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::NOT_FOUND, "script backend not registered: " + language)));
                    return;
                }
                auto *runtime = backend->GetDefaultRuntime();
                if (runtime == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::CONFLICT_STATE, "script backend has no default runtime")));
                    return;
                }
                if (!runtime->IsInitialized()) {
                    const auto initDiag = runtime->Init(script::ScriptRuntimeConfig{});
                    if (!initDiag) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INTERNAL_ERROR, initDiag.message)));
                        return;
                    }
                }

                const auto          diag = runtime->EvalString(args["source"].GetString(), sourceName);
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("ok", diag.Ok(), alloc);
                AddStr(doc, "language", language, alloc);
                if (!diag.Ok()) {
                    AddStr(doc, "message", diag.message, alloc);
                    AddStr(doc, "sourceName", diag.sourceName, alloc);
                    doc.AddMember("line", diag.line, alloc);
                    AddStr(doc, "traceback", diag.traceback, alloc);
                }
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        return ok;
    }

    void CoreMcpProvider::Unregister(McpRegistry &reg)
    {
        reg.UnregisterByOwner(GetProviderId());
    }

} // namespace sky::mcp
