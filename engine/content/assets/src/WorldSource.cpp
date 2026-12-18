#include <content/assets/WorldSource.h>

#include <framework/serialization/JsonArchive.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldStreaming.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <unordered_map>

namespace sky {
    namespace {
        void SaveWorldCells(const WorldStreaming &streaming, JsonOutputArchive &archive)
        {
            archive.StartArray();
            streaming.VisitCellsWithDesc([&](const Uuid &id, const WorldCellDesc &desc, std::span<Actor *const> actors) {
                archive.StartObject();
                archive.Key("uuid");
                archive.SaveValue(id.ToString());
                archive.Key("initialTarget");
                archive.SaveEnum(desc.initialTarget);
                if (desc.hasBounds) {
                    archive.Key("bounds");
                    archive.StartObject();
                    archive.Key("min");
                    archive.StartArray();
                    archive.SaveValue(desc.bounds.min.x);
                    archive.SaveValue(desc.bounds.min.y);
                    archive.SaveValue(desc.bounds.min.z);
                    archive.EndArray();
                    archive.Key("max");
                    archive.StartArray();
                    archive.SaveValue(desc.bounds.max.x);
                    archive.SaveValue(desc.bounds.max.y);
                    archive.SaveValue(desc.bounds.max.z);
                    archive.EndArray();
                    archive.EndObject();
                }
                if (desc.loadRadius > 0.f) {
                    archive.Key("loadRadius");
                    archive.SaveValue(desc.loadRadius);
                }
                if (desc.unloadRadius > 0.f) {
                    archive.Key("unloadRadius");
                    archive.SaveValue(desc.unloadRadius);
                }
                if (desc.hlodCell) {
                    archive.Key("hlodCell");
                    archive.SaveValue(desc.hlodCell.ToString());
                }
                archive.Key("actors");
                archive.StartArray();
                for (auto *actor : actors)
                    actor->SaveJson(archive);
                archive.EndArray();
                archive.EndObject();
            });
            archive.EndArray();
        }

        bool LoadWorldCells(WorldStreaming &streaming, JsonInputArchive &archive, std::string &error, bool skipMetadataOnlyComponents)
        {
            const rapidjson::Value *manifest = nullptr;
            archive.ForEachMember([&](const std::string &name, const rapidjson::Value &value) {
                if (name == "cells")
                    manifest = &value;
            });
            const auto has = [](const rapidjson::Value &value, const char *name, rapidjson::Type type) {
                return value.IsObject() && value.HasMember(name) && value[name].GetType() == type;
            };
            if (!manifest || !manifest->IsArray()) {
                error = "World cells must be an array";
                return false;
            }
            for (const auto &cell : manifest->GetArray()) {
                if (!has(cell, "uuid", rapidjson::kStringType) || !has(cell, "actors", rapidjson::kArrayType) ||
                    (cell.HasMember("initialTarget") &&
                     (!cell["initialTarget"].IsUint() || cell["initialTarget"].GetUint() >= static_cast<uint32_t>(WorldCellTarget::END)))) {
                    error = "Malformed cell identity, actors or initial target";
                    return false;
                }
                for (const auto &actor : cell["actors"].GetArray()) {
                    if (!has(actor, "uuid", rapidjson::kStringType) || !has(actor, "name", rapidjson::kStringType) ||
                        !has(actor, "components", rapidjson::kArrayType)) {
                        error = "Malformed cell actor record";
                        return false;
                    }
                    for (const auto &component : actor["components"].GetArray()) {
                        if (!has(component, "type", rapidjson::kStringType) || !has(component, "data", rapidjson::kObjectType)) {
                            error = "Malformed cell component record";
                            return false;
                        }
                    }
                }
            }
            const auto count = archive.StartArray("cells");
            for (uint32_t i = 0; i < count; ++i) {
                if (!archive.Start("uuid")) {
                    error = "Cell identity is missing";
                    archive.End();
                    return false;
                }
                const auto id = Uuid::CreateFromString(archive.LoadString());
                archive.End();
                WorldCellDesc desc;
                if (archive.Start("initialTarget")) {
                    desc.initialTarget = static_cast<WorldCellTarget>(archive.LoadUint());
                    archive.End();
                }
                if (archive.Start("bounds")) {
                    if (archive.HasMember("min") && archive.HasMember("max")) {
                        const auto minCount = archive.StartArray("min");
                        if (minCount == 3) {
                            desc.bounds.min.x = static_cast<float>(archive.LoadDouble());
                            archive.NextArrayElement();
                            desc.bounds.min.y = static_cast<float>(archive.LoadDouble());
                            archive.NextArrayElement();
                            desc.bounds.min.z = static_cast<float>(archive.LoadDouble());
                        }
                        archive.End();
                        const auto maxCount = archive.StartArray("max");
                        if (maxCount == 3) {
                            desc.bounds.max.x = static_cast<float>(archive.LoadDouble());
                            archive.NextArrayElement();
                            desc.bounds.max.y = static_cast<float>(archive.LoadDouble());
                            archive.NextArrayElement();
                            desc.bounds.max.z = static_cast<float>(archive.LoadDouble());
                        }
                        archive.End();
                        if (minCount == 3 && maxCount == 3) {
                            desc.hasBounds = true;
                        }
                    }
                    archive.End();
                }
                if (archive.Start("loadRadius")) {
                    desc.loadRadius = static_cast<float>(archive.LoadDouble());
                    archive.End();
                }
                if (archive.Start("unloadRadius")) {
                    desc.unloadRadius = static_cast<float>(archive.LoadDouble());
                    archive.End();
                }
                if (archive.Start("hlodCell")) {
                    desc.hlodCell = Uuid::CreateFromString(archive.LoadString());
                    archive.End();
                }
                std::vector<std::unique_ptr<Actor>> definitions;
                if (!archive.HasMember("actors")) {
                    error = "Cell actor definitions are missing";
                    archive.End();
                    return false;
                }
                const auto actors = archive.StartArray("actors");
                for (uint32_t j = 0; j < actors; ++j) {
                    auto actor = std::make_unique<Actor>();
                    if (!actor->LoadJson(archive, &error, skipMetadataOnlyComponents)) {
                        archive.End();
                        archive.End();
                        return false;
                    }
                    definitions.push_back(std::move(actor));
                    archive.NextArrayElement();
                }
                archive.End();
                if (!streaming.AddCell(id, definitions, error, desc)) {
                    archive.End();
                    return false;
                }
                archive.NextArrayElement();
            }
            archive.End();
            return true;
        }
    } // namespace

    void SaveWorldJson(const World &world, JsonOutputArchive &archive)
    {
        const auto *streaming = world.FindStreaming();
        const auto *worldDesc = world.GetWorldDesc();
        const auto &actors    = world.GetActors();
        archive.StartObject();

        std::vector<ComponentAssetReference> assets;
        for (const auto &actor : actors)
            for (const auto &[type, component] : actor->GetComponents())
                component->CollectAssetReferences(assets);
        if (streaming)
            streaming->CollectAssetReferences(assets);
        archive.Key("assetRoots");
        archive.StartArray();
        for (const auto &asset : assets) {
            archive.StartObject();
            archive.Key("uuid");
            archive.SaveValue(asset.uuid.ToString());
            archive.Key("type");
            archive.SaveValue(asset.type);
            archive.EndObject();
        }
        archive.EndArray();

        archive.Key("actors");
        archive.StartArray();

        for (auto &actor : actors) {
            if (!streaming || !streaming->OwnsActor(actor->GetUuid()))
                actor->SaveJson(archive);
        }

        archive.EndArray();

        if (streaming) {
            archive.Key("cells");
            SaveWorldCells(*streaming, archive);
        }
        archive.Key("subSystems");
        archive.StartArray();
        if (worldDesc != nullptr) {
            for (const WorldSubSystemDesc &entry : worldDesc->subSystems) {
                archive.StartObject();
                archive.Key("name");
                archive.SaveValue(entry.name.GetStr());
                archive.Key("enabled");
                archive.SaveValue(entry.enabled);
                if (entry.config) {
                    archive.Key("config");
                    archive.SaveValueObject(entry.config);
                }
                archive.EndObject();
            }
        }
        archive.EndArray();

        archive.EndObject();
    }

    bool LoadWorldJson(JsonInputArchive &archive, WorldPtr &out, std::string &error, bool skipMetadataOnlyComponents)
    {
        error.clear();
        if (!archive.GetError().empty()) {
            error = archive.GetError();
            return false;
        }
        WorldPtr candidate = World::CreateWorld();
        candidate->Init();
        std::vector<std::unique_ptr<Actor>> actors;
        std::unordered_map<Uuid, size_t>    actorIndex;
        std::unique_ptr<WorldDesc>          worldDesc;
        const auto                          num = archive.StartArray("actors");
        for (uint32_t i = 0; i < num; ++i) {
            auto actor = std::make_unique<Actor>();
            if (!actor->LoadJson(archive, &error, skipMetadataOnlyComponents) || !actor->GetUuid() || actorIndex.contains(actor->GetUuid())) {
                if (error.empty()) {
                    error = "Invalid or duplicate actor UUID";
                }
                archive.End();
                return false;
            }
            actorIndex.emplace(actor->GetUuid(), actors.size());
            actors.push_back(std::move(actor));
            archive.NextArrayElement();
        }
        archive.End();

        const uint32_t subCount = archive.StartArray("subSystems");
        if (subCount > 0) {
            auto desc = std::make_unique<WorldDesc>();
            for (uint32_t i = 0; i < subCount; ++i) {
                WorldSubSystemDesc entry;
                std::string        name;
                archive.Start("name");
                name = archive.LoadString();
                archive.End();
                entry.name = Name(name.c_str());

                bool enabled = true;
                archive.Start("enabled");
                enabled = archive.LoadBool();
                archive.End();
                entry.enabled = enabled;
                if (!archive.GetError().empty()) {
                    error = archive.GetError();
                    archive.End();
                    return false;
                }

                const WorldSubSystemRegistration *registration = WorldSubSystemRegistry::Get().GetRegistration(entry.name);
                if (registration != nullptr && registration->configType != nullptr) {
                    if (archive.Start("config")) {
                        entry.config = archive.LoadValueById(registration->configType->registeredId);
                        archive.End();
                        if (!archive.GetError().empty()) {
                            error = archive.GetError();
                            archive.End();
                            return false;
                        }
                    } else {
                        entry.config = registration->makeDefaultConfig ? registration->makeDefaultConfig() : Any{};
                        if (!entry.config.Info() || entry.config.Info()->registeredId != registration->configType->registeredId) {
                            error = "Missing World subsystem config or valid default: " + name;
                            archive.End();
                            return false;
                        }
                    }
                }

                desc->subSystems.push_back(std::move(entry));
                archive.NextArrayElement();
            }
            worldDesc = std::move(desc);
        }
        archive.End();

        if (!candidate->SetInitialActors(actors)) {
            error = candidate->GetLastError();
            return false;
        }
        if (worldDesc)
            *candidate->GetMutableWorldDesc() = std::move(*worldDesc);
        if (archive.HasMember("cells") && !LoadWorldCells(candidate->GetStreaming(), archive, error, skipMetadataOnlyComponents)) {
            return false;
        }

        for (const auto &actor : candidate->GetActors()) {
            auto *trans = actor->GetComponent<TransformComponent>();
            if (trans != nullptr) {
                auto *const parentActor = candidate->GetActorByUuid(trans->GetData().parent);

                if (parentActor != nullptr) {
                    auto *parentTrans = parentActor->GetComponent<TransformComponent>();
                    if (parentTrans != nullptr) {
                        // Preserve the serialized local transform and derive the world transform.
                        trans->SetParentPreserveLocal(parentTrans);
                    }
                }
            }
        }
        if (!archive.GetError().empty()) {
            error = archive.GetError();
            return false;
        }
        out = std::move(candidate);
        return true;
    }

} // namespace sky
