//
// Created on 2026/11/28.
//

#pragma once

#include <editor/core/document/SceneDocument.h>
#include <framework/world/TransformComponent.h>

namespace sky::editor::test {
    class StructureDocument final : public SceneDocument {
    public:
        StructureDocument() : SceneDocument("test.world"), world(World::CreateWorld())
        {
        }
        World *GetWorld() const override
        {
            return world.Get();
        }
        WorldPtr CreatePlayWorld() override
        {
            return {};
        }
        const std::string &GetLastError() const override
        {
            return error;
        }
        bool IsReadOnly() const override
        {
            return false;
        }
        bool AllowsStructuralEditing() const override
        {
            return true;
        }
        bool SupportsStructureCommands() const override
        {
            return true;
        }
        uint64_t GetEditRevision() const override
        {
            return revision;
        }
        uint64_t GetProjectionGeneration() const override
        {
            return revision;
        }
        std::vector<SceneCreationType> GetCreationTypes() const override
        {
            return {{"source-empty", "Source Empty", "Scene", 0}};
        }
        bool CanStructure(const SceneStructureRequest &request) const override
        {
            return request.expected.revision == revision &&
                   (request.operation == SceneStructureOperation::CREATE ? request.creatorId == "source-empty"
                                                                         : world->GetActorByUuid(request.expected.entity) != nullptr);
        }
        UndoCommandPtr MakeStructureCommand(const SceneStructureRequest &request) override
        {
            ++made;
            if (!CanStructure(request))
                return {};
            class Edit final : public UndoCommand {
            public:
                Edit(StructureDocument &owner, SceneStructureRequest request)
                    : owner(owner), lifetime(owner.GetLifetime()), request(std::move(request)), before(owner.world)
                {
                }
                CommandExecutionMode GetExecutionMode() const override
                {
                    return CommandExecutionMode::HOST_SAFE_TICK;
                }
                void Do() override
                {
                    TryDo();
                }
                void Undo() override
                {
                    TryUndo();
                }
                bool TryDo() override
                {
                    if (lifetime.expired())
                        return false;
                    if (!after) {
                        after = World::CreateWorld();
                        for (const auto &actor : before->GetActors()) {
                            if (request.operation == SceneStructureOperation::DELETE_SUBTREE && actor->GetUuid() == request.expected.entity)
                                continue;
                            auto *copy = after->CreateActor(actor->GetUuid());
                            copy->SetName(actor->GetName());
                        }
                        if (request.operation == SceneStructureOperation::CREATE)
                            after->CreateActor(request.createdEntity)->SetName("Source Empty");
                    }
                    owner.retired = owner.world;
                    owner.world   = after;
                    ++owner.revision;
                    return true;
                }
                bool TryUndo() override
                {
                    if (lifetime.expired())
                        return false;
                    owner.retired = owner.world;
                    owner.world   = before;
                    ++owner.revision;
                    return true;
                }

            private:
                StructureDocument    &owner;
                std::weak_ptr<void>   lifetime;
                SceneStructureRequest request;
                WorldPtr              before, after;
            };
            return std::make_unique<Edit>(*this, request);
        }
        void ReleaseRetiredProjection() override
        {
            retired.Reset(nullptr);
            ++released;
        }
        WorldPtr    world, retired;
        uint64_t    revision = 0;
        int         made     = 0;
        int         released = 0;
        std::string error;
    };
} // namespace sky::editor::test
