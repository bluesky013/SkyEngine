//
// Created by Zach Lee on 2021/11/13.
//

#include <framework/world/TransformComponent.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>

#include <cmath>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace sky {

    static const char *TAG = "TransformComponent";

    namespace {
        bool FiniteTransform(const Transform &value)
        {
            for (uint32_t i = 0; i < 3; ++i)
                if (!std::isfinite(value.translation[i]) || !std::isfinite(value.scale[i]))
                    return false;
            for (const auto component : value.rotation.v)
                if (!std::isfinite(component))
                    return false;
            return true;
        }

        bool EqualTransform(const Transform &a, const Transform &b)
        {
            for (uint32_t i = 0; i < 3; ++i)
                if (a.translation[i] != b.translation[i] || a.scale[i] != b.scale[i])
                    return false;
            for (uint32_t i = 0; i < 4; ++i)
                if (a.rotation.v[i] != b.rotation.v[i])
                    return false;
            return true;
        }
    } // namespace

    struct PreparedTransformUpdates::Impl {
        struct Entry {
            Uuid                actor, actorIncarnation, componentIncarnation, parent;
            Transform           beforeLocal, beforeGlobal, afterLocal, afterGlobal;
            std::vector<Uuid>   children;
            TransformComponent *checkedTarget = nullptr;
            bool                apply         = false;
        };
        WorldPtr           world;
        Uuid               worldId;
        std::thread::id    owner = std::this_thread::get_id();
        std::vector<Entry> entries;
        bool               checked = false, committed = false, notified = false;
    };

    bool PreparedTransformUpdates::Prepare(std::span<const TransformUpdate> updates, PreparedTransformUpdates &out, std::string &error)
    {
        const auto fail = [&](const char *message) {
            error = message;
            return false;
        };
        if (updates.empty() || updates.size() > 65536)
            return fail("Transform batch must contain between 1 and 65536 targets");
        auto                                                state = std::make_shared<Impl>();
        std::unordered_map<TransformComponent *, Transform> requested;
        std::unordered_map<TransformComponent *, size_t>    indices;
        std::vector<TransformComponent *>                   affected;
        const auto                                          append = [&](TransformComponent *component) -> bool {
            auto *actor = component ? component->GetActor() : nullptr;
            if (!actor || !actor->GetWorld() || actor->GetWorld()->GetActorByUuid(actor->GetUuid()) != actor ||
                actor->GetComponent<TransformComponent>() != component)
                return false;
            if (!state->world) {
                state->world   = actor->GetWorld();
                state->worldId = state->world->GetRuntimeId();
            }
            if (actor->GetWorld() != state->world.Get() || !FiniteTransform(component->data.local) || !FiniteTransform(component->data.global))
                return false;
            if (indices.contains(component))
                return true;
            if (state->entries.size() >= 65536)
                return false;
            Impl::Entry entry;
            entry.actor                = actor->GetUuid();
            entry.actorIncarnation     = actor->GetIncarnation();
            entry.componentIncarnation = component->GetIncarnation();
            if (component->parent) {
                const auto *parentActor = component->parent->GetActor();
                if (!parentActor)
                    return false;
                entry.parent = parentActor->GetUuid();
            }
            entry.beforeLocal = entry.afterLocal = component->data.local;
            entry.beforeGlobal = entry.afterGlobal = component->data.global;
            indices.emplace(component, state->entries.size());
            state->entries.push_back(std::move(entry));
            return true;
        };
        for (const auto &update : updates) {
            if (!update.target || !FiniteTransform(update.local) || !requested.emplace(update.target, update.local).second)
                return fail("Transform batch contains invalid or duplicate targets");
            std::unordered_set<TransformComponent *> ancestors;
            for (auto *node = update.target; node; node = node->parent)
                if (!ancestors.insert(node).second || !append(node))
                    return fail("Transform batch has invalid ownership, hierarchy or capacity");
            affected.push_back(update.target);
        }
        std::unordered_set<TransformComponent *> visited;
        for (size_t i = 0; i < affected.size(); ++i) {
            auto *component = affected[i];
            if (!visited.insert(component).second)
                continue;
            if (!append(component))
                return fail("Transform descendant ownership or capacity is invalid");
            const auto index            = indices.at(component);
            state->entries[index].apply = true;
            if (const auto value = requested.find(component); value != requested.end())
                state->entries[index].afterLocal = value->second;
            for (auto *child : component->children) {
                if (!child || child->parent != component || !append(child))
                    return fail("Transform descendant hierarchy is inconsistent");
                state->entries[index].children.push_back(child->GetActor()->GetUuid());
                affected.push_back(child);
            }
        }
        std::unordered_map<Uuid, size_t> actors;
        std::vector<std::vector<size_t>> children(state->entries.size());
        std::vector<size_t>              order;
        for (size_t i = 0; i < state->entries.size(); ++i)
            if (!actors.emplace(state->entries[i].actor, i).second)
                return fail("Transform batch actor identity is duplicated");
        for (size_t i = 0; i < state->entries.size(); ++i) {
            const auto parent = state->entries[i].parent;
            if (!parent)
                order.push_back(i);
            else if (const auto found = actors.find(parent); found != actors.end())
                children[found->second].push_back(i);
            else
                return fail("Transform batch ancestor is unavailable");
        }
        for (size_t i = 0; i < order.size(); ++i) {
            const auto index = order[i];
            auto      &entry = state->entries[index];
            if (entry.apply) {
                entry.afterGlobal = entry.parent ? state->entries[actors.at(entry.parent)].afterGlobal * entry.afterLocal : entry.afterLocal;
                if (!FiniteTransform(entry.afterGlobal))
                    return fail("Transform batch produces a non-finite world transform");
            }
            order.insert(order.end(), children[index].begin(), children[index].end());
        }
        if (order.size() != state->entries.size())
            return fail("Transform batch hierarchy contains a cycle");
        PreparedTransformUpdates candidate;
        candidate.impl = std::move(state);
        if (!candidate.Check(error))
            return false;
        out = std::move(candidate);
        error.clear();
        return true;
    }

    bool PreparedTransformUpdates::Check(std::string &error) const
    {
        const auto state = impl;
        if (!state || state->owner != std::this_thread::get_id() || state->committed || !state->world ||
            state->world->GetRuntimeId() != state->worldId) {
            error = "Transform batch owner or state is invalid";
            return false;
        }
        state->checked = false;
        for (auto &entry : state->entries) {
            auto       *actor     = state->world->GetActorByUuid(entry.actor);
            auto       *component = actor && actor->GetIncarnation() == entry.actorIncarnation ? actor->GetComponent<TransformComponent>() : nullptr;
            const auto *parentActor = component && component->parent ? component->parent->GetActor() : nullptr;
            if (!component || component->GetIncarnation() != entry.componentIncarnation || (component->parent && !parentActor) ||
                (parentActor ? parentActor->GetUuid() : Uuid{}) != entry.parent || !EqualTransform(component->data.local, entry.beforeLocal) ||
                !EqualTransform(component->data.global, entry.beforeGlobal)) {
                error = "Transform batch target, hierarchy or baseline changed";
                return false;
            }
            if (entry.apply) {
                if (entry.children.size() != component->children.size()) {
                    error = "Transform batch descendants changed";
                    return false;
                }
                for (size_t i = 0; i < entry.children.size(); ++i) {
                    auto *child = component->children[i];
                    if (!child || child->parent != component || !child->GetActor() || child->GetActor()->GetUuid() != entry.children[i]) {
                        error = "Transform batch descendants changed";
                        return false;
                    }
                }
            }
            entry.checkedTarget = component;
        }
        state->checked = true;
        error.clear();
        return true;
    }

    void PreparedTransformUpdates::Commit()
    {
        const auto state = impl;
        SKY_ASSERT(state && state->owner == std::this_thread::get_id() && state->checked && !state->committed)
        for (const auto &entry : state->entries) {
            if (entry.apply) {
                entry.checkedTarget->data.local  = entry.afterLocal;
                entry.checkedTarget->data.global = entry.afterGlobal;
            }
        }
        state->committed = true;
        state->checked   = false;
    }

    void PreparedTransformUpdates::Notify()
    {
        const auto state = impl;
        SKY_ASSERT(state && state->owner == std::this_thread::get_id() && state->committed && !state->notified)
        state->notified = true;
        for (const auto &entry : state->entries) {
            if (!entry.apply)
                continue;
            auto *actor     = state->world->GetActorByUuid(entry.actor);
            auto *component = actor && actor->GetIncarnation() == entry.actorIncarnation ? actor->GetComponent<TransformComponent>() : nullptr;
            if (!component || component->GetIncarnation() != entry.componentIncarnation || !EqualTransform(component->data.local, entry.afterLocal) ||
                !EqualTransform(component->data.global, entry.afterGlobal))
                continue;
            const auto global = entry.afterGlobal;
            const auto local  = entry.afterLocal;
            TransformEvent::BroadCast(actor, &ITransformEvent::OnTransformChanged, global, local);
        }
    }

    void TransformComponent::Reflect(SerializationContext *context)
    {
        context->Register<TransformData>("TransformData").Member<&TransformData::local>("data").Member<&TransformData::parent>("parent");

        REGISTER_BEGIN(TransformComponent, context)
        REGISTER_MEMBER(translation, SetLocalTranslation, GetLocalTranslation)
        SET_REPLICATED()
        REGISTER_MEMBER(rotation, SetLocalRotationEuler, GetLocalRotationEuler)
        SET_REPLICATED()
        REGISTER_MEMBER(scale, SetLocalScale, GetLocalScale)
        SET_REPLICATED();

        ComponentFactory::Get()->RegisterComponent<TransformComponent>(*context, "Base");
        const bool references = ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<TransformComponent>::RegisteredId(), TypeInfoObj<TransformData>::Get()->RtInfo(),
            [](const void *, std::vector<ComponentAssetReference> &, std::string &) { return true; });
        SKY_ASSERT(references)
    }

    TransformComponent::~TransformComponent()
    {
        if (parent != nullptr) {
            auto &siblings = parent->children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
            parent = nullptr;
        }

        // Reparent children to the root before this component dies, so they neither keep a dangling
        // parent pointer nor a stale serialized parent id.
        auto childCopy = children;
        children.clear();
        for (auto *child : childCopy) {
            if (child != nullptr) {
                child->LinkParent(nullptr);
                child->UpdateGlobal();
            }
        }
    }

    Matrix4 TransformComponent::GetWorldMatrix() const
    {
        return data.global.ToMatrix();
    }

    const Transform &TransformComponent::GetWorldTransform() const
    {
        return data.global;
    }

    bool TransformComponent::HasAncestor(const TransformComponent *target) const
    {
        for (auto *node = parent; node != nullptr; node = node->parent) {
            if (node == target) {
                return true;
            }
        }
        return false;
    }

    bool TransformComponent::LinkParent(TransformComponent *parent_)
    {
        if (parent_ == parent || parent_ == this) {
            return false;
        }
        // Reject links that would create a cycle (parent_ is already a descendant of this).
        if (parent_ != nullptr && parent_->HasAncestor(this)) {
            return false;
        }

        if (parent != nullptr) {
            auto &siblings = parent->children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
        }

        parent      = parent_;
        data.parent = (parent_ != nullptr && parent_->actor != nullptr) ? parent_->actor->GetUuid() : Uuid::GetEmpty();

        if (parent_ != nullptr) {
            parent_->children.emplace_back(this);
        }
        return true;
    }

    void TransformComponent::SetParent(TransformComponent *parent_)
    {
        // Preserve the current world transform (used for runtime re-parenting).
        if (LinkParent(parent_)) {
            UpdateLocal();
        }
    }

    void TransformComponent::SetParentPreserveLocal(TransformComponent *parent_)
    {
        // Preserve the authored/serialized local transform and derive the world transform.
        if (LinkParent(parent_)) {
            UpdateGlobal();
        }
    }

    void TransformComponent::OnTransformChanged() // NOLINT
    {
        TransformEvent::BroadCast(actor, &ITransformEvent::OnTransformChanged, data.global, data.local);
        for (auto *child : children) {
            if (child != nullptr) {
                child->data.global = child->parent != nullptr ? child->parent->data.global * child->data.local : child->data.local;
                child->OnTransformChanged();
            }
        }
    }

    void TransformComponent::SetWorldTransform(const Transform &trans)
    {
        data.global = trans;
        UpdateLocal();
        OnTransformChanged();
    }

    void TransformComponent::SetWorldTranslation(const Vector3 &translation)
    {
        data.global.translation = translation;
        UpdateLocal();
        OnTransformChanged();
    }
    void TransformComponent::SetWorldRotation(const Quaternion &rotation)
    {
        data.global.rotation = rotation;
        UpdateLocal();
        OnTransformChanged();
    }
    void TransformComponent::SetWorldScale(const Vector3 &scale)
    {
        data.global.scale = scale;
        UpdateLocal();
        OnTransformChanged();
    }
    void TransformComponent::SetLocalTransform(const Transform &trans)
    {
        data.local = trans;
        UpdateGlobal();
        OnTransformChanged();
    }
    void TransformComponent::SetLocalTranslation(const Vector3 &translation)
    {
        data.local.translation = translation;
        UpdateGlobal();
        OnTransformChanged();
    }
    void TransformComponent::SetLocalRotationEuler(const Vector3 &euler)
    {
        data.local.rotation.FromEulerYZX(euler);
        UpdateGlobal();
        OnTransformChanged();
    }
    void TransformComponent::SetLocalRotation(const Quaternion &rotation)
    {
        data.local.rotation = rotation;
        UpdateGlobal();
        OnTransformChanged();
    }
    void TransformComponent::SetLocalScale(const Vector3 &scale)
    {
        data.local.scale = scale;
        UpdateGlobal();
        OnTransformChanged();
    }

    Vector3 TransformComponent::GetLocalRotationEuler() const
    {
        return data.local.rotation.ToEulerYZX();
    }

    const Quaternion &TransformComponent::GetLocalRotation() const
    {
        return data.local.rotation;
    }
    const Vector3 &TransformComponent::GetLocalTranslation() const
    {
        return data.local.translation;
    }
    const Vector3 &TransformComponent::GetLocalScale() const
    {
        return data.local.scale;
    }

    void TransformComponent::UpdateLocal()
    {
        data.local = parent != nullptr ? parent->data.global.GetInverse() * data.global : data.global;
    }

    void TransformComponent::UpdateGlobal()
    {
        data.global = parent != nullptr ? parent->data.global * data.local : data.local;
    }

    void TransformComponent::OnSerialized()
    {
        UpdateGlobal();
    }
} // namespace sky
