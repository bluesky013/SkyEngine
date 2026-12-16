//
// Created on 2026/12/13.
//

#include <navigation/components/NavigationComponents.h>

#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

#include <cmath>

namespace sky::ai {

    namespace {
        bool CollectNoAssetReferences(const void *, std::vector<ComponentAssetReference> &out, std::string &)
        {
            out.clear();
            return true;
        }

        float ExtractYawRadians(const Quaternion &q)
        {
            const float siny = 2.f * (q.w * q.y + q.x * q.z);
            const float cosy = 1.f - 2.f * (q.y * q.y + q.z * q.z);
            return std::atan2(siny, cosy);
        }

        bool Vec3Differs(const Vector3 &a, const Vector3 &b, float eps = 1e-3f)
        {
            return std::abs(a.x - b.x) > eps || std::abs(a.y - b.y) > eps || std::abs(a.z - b.z) > eps;
        }

        Transform ReadActorTransform(Actor *actor)
        {
            if (actor != nullptr) {
                if (auto *tc = actor->GetComponent<TransformComponent>()) {
                    return tc->GetWorldTransform();
                }
            }
            return Transform::GetIdentity();
        }
    } // namespace

    // ---- NavObstacleComponent ----

    void NavObstacleComponent::Reflect(SerializationContext *context)
    {
        context->Register<NavObstacleComponent>("NavObstacleComponent")
            .Member<&NavObstacleComponent::SetObstacleData, &NavObstacleComponent::GetObstacleData>("obstacle");
        auto validate = [](const void *value, std::string &error) {
            if (!value) {
                error = "Missing NavObstacleData value";
                return false;
            }
            return ValidateNavObstacleData(*static_cast<const NavObstacleData *>(value), error);
        };
        ComponentFactory::Get()->RegisterComponent<NavObstacleComponent>(
            "Navigation", {Name(INavigationSystem::NAME.data())}, validate);
        ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<NavObstacleComponent>::RegisteredId(), TypeInfoObj<NavObstacleData>::Get()->RtInfo(), &CollectNoAssetReferences, validate);
    }

    void NavObstacleComponent::OnDataChanged(std::string_view)
    {
        dirty = true;
    }

    bool NavObstacleComponent::SetObstacleData(const NavObstacleData &value)
    {
        std::string error;
        if (!ValidateNavObstacleData(value, error)) {
            return false;
        }
        data  = value;
        dirty = true;
        NotifyDataChanged("obstacle");
        return true;
    }

    void NavObstacleComponent::LoadJson(JsonInputArchive &archive)
    {
        NavObstacleData loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty()) {
            return;
        }
        std::string error;
        if (!ValidateNavObstacleData(loaded, error)) {
            archive.SetError(error);
            return;
        }
        data  = loaded;
        dirty = true;
    }

    INavigationSystem *NavObstacleComponent::GetNavigationSystem() const
    {
        auto *world = actor != nullptr ? actor->GetWorld() : nullptr;
        return world ? static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data()))) : nullptr;
    }

    void NavObstacleComponent::RemoveActiveObstacle()
    {
        if (obstacleId != INVALID_NAVI_OBSTACLE) {
            if (auto *nav = GetNavigationSystem()) {
                const auto mesh = nav->GetNaviMesh();
                if (mesh && mesh->GetMeshGeneration() == boundMeshGeneration) {
                    nav->RemoveObstacle(obstacleId);
                }
            }
            obstacleId          = INVALID_NAVI_OBSTACLE;
            boundMeshGeneration = 0;
        }
    }

    void NavObstacleComponent::SyncObstacle(bool forceRecreate)
    {
        auto *nav = GetNavigationSystem();
        if (!nav) {
            return;
        }
        const auto     mesh    = nav->GetNaviMesh();
        const uint64_t meshGen = mesh ? mesh->GetMeshGeneration() : 0;
        if (obstacleId != INVALID_NAVI_OBSTACLE && boundMeshGeneration != meshGen) {
            obstacleId          = INVALID_NAVI_OBSTACLE;
            boundMeshGeneration = 0;
            forceRecreate       = true;
        }
        if (!data.enabled) {
            RemoveActiveObstacle();
            dirty = false;
            return;
        }
        const Transform xf  = ReadActorTransform(actor);
        const float     yaw = ExtractYawRadians(xf.rotation);
        if (!forceRecreate && obstacleId != INVALID_NAVI_OBSTACLE && !dirty && !Vec3Differs(xf.translation, lastPos) &&
            !Vec3Differs(xf.scale, lastScale) && std::abs(yaw - lastYaw) <= 1e-3f) {
            return;
        }
        RemoveActiveObstacle();
        if (data.shape == NaviObstacleShape::Cylinder) {
            const float scaleXZ = std::max(std::abs(xf.scale.x), std::abs(xf.scale.z));
            const float scaleY  = std::abs(xf.scale.y);
            obstacleId          = nav->AddCylinderObstacle(xf.translation, data.radius * std::max(scaleXZ, 1e-3f),
                                                           data.height * std::max(scaleY, 1e-3f));
        } else {
            const Vector3 scaledHalf(data.halfExtents.x * std::max(std::abs(xf.scale.x), 1e-3f),
                                     data.halfExtents.y * std::max(std::abs(xf.scale.y), 1e-3f),
                                     data.halfExtents.z * std::max(std::abs(xf.scale.z), 1e-3f));
            obstacleId = nav->AddBoxObstacle(xf.translation, scaledHalf, yaw);
        }
        boundMeshGeneration = obstacleId != INVALID_NAVI_OBSTACLE ? meshGen : 0;
        lastPos             = xf.translation;
        lastScale           = xf.scale;
        lastYaw             = yaw;
        dirty               = false;
    }

    bool NavObstacleComponent::TryAttachToWorld(std::string &error)
    {
        if (!ValidateNavObstacleData(data, error)) {
            return false;
        }
        if (!GetNavigationSystem()) {
            error = "NavObstacleComponent requires an attached Navigation world subsystem";
            return false;
        }
        SyncObstacle(true);
        return true;
    }

    void NavObstacleComponent::OnDetachFromWorld()
    {
        RemoveActiveObstacle();
    }

    void NavObstacleComponent::Tick(float)
    {
        SyncObstacle(false);
    }

    // ---- NavModifierVolumeComponent ----

    void NavModifierVolumeComponent::Reflect(SerializationContext *context)
    {
        context->Register<NavModifierVolumeComponent>("NavModifierVolumeComponent")
            .Member<&NavModifierVolumeComponent::SetModifierData, &NavModifierVolumeComponent::GetModifierData>("modifier");
        auto validate = [](const void *value, std::string &error) {
            if (!value) {
                error = "Missing NavModifierVolumeData value";
                return false;
            }
            return ValidateNavModifierVolumeData(*static_cast<const NavModifierVolumeData *>(value), error);
        };
        ComponentFactory::Get()->RegisterComponent<NavModifierVolumeComponent>(
            "Navigation", {Name(INavigationSystem::NAME.data())}, validate);
        ComponentFactory::Get()->RegisterPersistentDataType(TypeInfo<NavModifierVolumeComponent>::RegisteredId(),
                                                            TypeInfoObj<NavModifierVolumeData>::Get()->RtInfo(), &CollectNoAssetReferences, validate);
    }

    void NavModifierVolumeComponent::OnDataChanged(std::string_view)
    {
        dirty = true;
    }

    bool NavModifierVolumeComponent::SetModifierData(const NavModifierVolumeData &value)
    {
        std::string error;
        if (!ValidateNavModifierVolumeData(value, error)) {
            return false;
        }
        data  = value;
        dirty = true;
        NotifyDataChanged("modifier");
        return true;
    }

    void NavModifierVolumeComponent::LoadJson(JsonInputArchive &archive)
    {
        NavModifierVolumeData loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty()) {
            return;
        }
        std::string error;
        if (!ValidateNavModifierVolumeData(loaded, error)) {
            archive.SetError(error);
            return;
        }
        data  = loaded;
        dirty = true;
    }

    INavigationSystem *NavModifierVolumeComponent::GetNavigationSystem() const
    {
        auto *world = actor != nullptr ? actor->GetWorld() : nullptr;
        return world ? static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data()))) : nullptr;
    }

    NaviModifierVolume NavModifierVolumeComponent::ComputeWorldVolume() const
    {
        const Transform xf = ReadActorTransform(actor);
        const AABB      local(-data.halfExtents, data.halfExtents);
        NaviModifierVolume vol;
        vol.bounds = AABB::Transform(local, xf.ToMatrix());
        vol.area   = data.area;
        return vol;
    }

    bool NavModifierVolumeComponent::TryAttachToWorld(std::string &error)
    {
        if (!ValidateNavModifierVolumeData(data, error)) {
            return false;
        }
        auto *nav = GetNavigationSystem();
        if (!nav) {
            error = "NavModifierVolumeComponent requires an attached Navigation world subsystem";
            return false;
        }
        if (data.enabled) {
            const auto vol = ComputeWorldVolume();
            modifierId     = nav->AddModifierVolume(vol);
            lastBounds     = vol.bounds;
        }
        dirty = false;
        return true;
    }

    void NavModifierVolumeComponent::OnDetachFromWorld()
    {
        if (modifierId != INVALID_NAVI_MODIFIER) {
            if (auto *nav = GetNavigationSystem()) {
                nav->RemoveModifierVolume(modifierId);
            }
            modifierId = INVALID_NAVI_MODIFIER;
        }
    }

    void NavModifierVolumeComponent::Tick(float)
    {
        auto *nav = GetNavigationSystem();
        if (!nav) {
            return;
        }
        if (!data.enabled) {
            if (modifierId != INVALID_NAVI_MODIFIER) {
                nav->RemoveModifierVolume(modifierId);
                modifierId = INVALID_NAVI_MODIFIER;
            }
            dirty = false;
            return;
        }
        const auto vol = ComputeWorldVolume();
        if (modifierId == INVALID_NAVI_MODIFIER) {
            modifierId = nav->AddModifierVolume(vol);
            lastBounds = vol.bounds;
            dirty      = false;
        } else if (dirty || Vec3Differs(vol.bounds.min, lastBounds.min) || Vec3Differs(vol.bounds.max, lastBounds.max)) {
            nav->UpdateModifierVolume(modifierId, vol);
            lastBounds = vol.bounds;
            dirty      = false;
        }
    }

    // ---- NavOffMeshLinkComponent ----

    void NavOffMeshLinkComponent::Reflect(SerializationContext *context)
    {
        context->Register<NavOffMeshLinkComponent>("NavOffMeshLinkComponent")
            .Member<&NavOffMeshLinkComponent::SetOffMeshLinkData, &NavOffMeshLinkComponent::GetOffMeshLinkData>("offMeshLink");
        auto validate = [](const void *value, std::string &error) {
            if (!value) {
                error = "Missing NavOffMeshLinkData value";
                return false;
            }
            return ValidateNavOffMeshLinkData(*static_cast<const NavOffMeshLinkData *>(value), error);
        };
        ComponentFactory::Get()->RegisterComponent<NavOffMeshLinkComponent>(
            "Navigation", {Name(INavigationSystem::NAME.data())}, validate);
        ComponentFactory::Get()->RegisterPersistentDataType(TypeInfo<NavOffMeshLinkComponent>::RegisteredId(),
                                                            TypeInfoObj<NavOffMeshLinkData>::Get()->RtInfo(), &CollectNoAssetReferences, validate);
    }

    void NavOffMeshLinkComponent::OnDataChanged(std::string_view)
    {
        dirty = true;
    }

    bool NavOffMeshLinkComponent::SetOffMeshLinkData(const NavOffMeshLinkData &value)
    {
        std::string error;
        if (!ValidateNavOffMeshLinkData(value, error)) {
            return false;
        }
        data  = value;
        dirty = true;
        NotifyDataChanged("offMeshLink");
        return true;
    }

    void NavOffMeshLinkComponent::LoadJson(JsonInputArchive &archive)
    {
        NavOffMeshLinkData loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty()) {
            return;
        }
        std::string error;
        if (!ValidateNavOffMeshLinkData(loaded, error)) {
            archive.SetError(error);
            return;
        }
        data  = loaded;
        dirty = true;
    }

    INavigationSystem *NavOffMeshLinkComponent::GetNavigationSystem() const
    {
        auto *world = actor != nullptr ? actor->GetWorld() : nullptr;
        return world ? static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data()))) : nullptr;
    }

    NaviOffMeshLink NavOffMeshLinkComponent::ComputeWorldLink() const
    {
        const Transform xf = ReadActorTransform(actor);
        NaviOffMeshLink link;
        link.start         = xf.Translate(data.startOffset);
        link.end           = xf.Translate(data.endOffset);
        link.radius        = data.radius;
        link.bidirectional = data.bidirectional;
        link.area          = data.area;
        link.flags         = DefaultPolyFlagsForArea(data.area);
        return link;
    }

    bool NavOffMeshLinkComponent::TryAttachToWorld(std::string &error)
    {
        if (!ValidateNavOffMeshLinkData(data, error)) {
            return false;
        }
        auto *nav = GetNavigationSystem();
        if (!nav) {
            error = "NavOffMeshLinkComponent requires an attached Navigation world subsystem";
            return false;
        }
        if (data.enabled) {
            const auto link = ComputeWorldLink();
            linkId          = nav->AddOffMeshLink(link);
            lastStart       = link.start;
            lastEnd         = link.end;
        }
        dirty = false;
        return true;
    }

    void NavOffMeshLinkComponent::OnDetachFromWorld()
    {
        if (linkId != INVALID_NAVI_OFFMESH_LINK) {
            if (auto *nav = GetNavigationSystem()) {
                nav->RemoveOffMeshLink(linkId);
            }
            linkId = INVALID_NAVI_OFFMESH_LINK;
        }
    }

    void NavOffMeshLinkComponent::Tick(float)
    {
        auto *nav = GetNavigationSystem();
        if (!nav) {
            return;
        }
        if (!data.enabled) {
            if (linkId != INVALID_NAVI_OFFMESH_LINK) {
                nav->RemoveOffMeshLink(linkId);
                linkId = INVALID_NAVI_OFFMESH_LINK;
            }
            dirty = false;
            return;
        }
        const auto link = ComputeWorldLink();
        if (linkId == INVALID_NAVI_OFFMESH_LINK) {
            linkId    = nav->AddOffMeshLink(link);
            lastStart = link.start;
            lastEnd   = link.end;
            dirty     = false;
        } else if (dirty || Vec3Differs(link.start, lastStart) || Vec3Differs(link.end, lastEnd)) {
            nav->UpdateOffMeshLink(linkId, link);
            lastStart = link.start;
            lastEnd   = link.end;
            dirty     = false;
        }
    }

    // ---- NavAgentComponent ----

    void NavAgentComponent::Reflect(SerializationContext *context)
    {
        context->Register<NavAgentComponent>("NavAgentComponent")
            .Member<&NavAgentComponent::SetAgentData, &NavAgentComponent::GetAgentData>("agent");
        auto validate = [](const void *value, std::string &error) {
            if (!value) {
                error = "Missing NavAgentData value";
                return false;
            }
            return ValidateNavAgentData(*static_cast<const NavAgentData *>(value), error);
        };
        ComponentFactory::Get()->RegisterComponent<NavAgentComponent>(
            "Navigation", {Name(INavigationSystem::NAME.data())}, validate);
        ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<NavAgentComponent>::RegisteredId(), TypeInfoObj<NavAgentData>::Get()->RtInfo(), &CollectNoAssetReferences, validate);
    }

    void NavAgentComponent::OnDataChanged(std::string_view)
    {
        configDirty        = true;
        pendingTargetApply = data.autoMove;
        pendingStop        = !data.autoMove;
        if (!data.autoMove && agentId != INVALID_CROWD_AGENT) {
            auto *nav   = GetNavigationSystem();
            auto *crowd = nav ? nav->GetCrowd() : nullptr;
            if (crowd && crowd->IsInitialized() && crowd->GetGeneration() == boundCrowdGeneration) {
                crowd->ResetMoveTarget(agentId);
                pendingStop = false;
            }
        }
    }

    bool NavAgentComponent::SetAgentData(const NavAgentData &value)
    {
        std::string error;
        if (!ValidateNavAgentData(value, error)) {
            return false;
        }
        data = value;
        NotifyDataChanged("agent");
        return true;
    }

    void NavAgentComponent::LoadJson(JsonInputArchive &archive)
    {
        NavAgentData loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty()) {
            return;
        }
        std::string error;
        if (!ValidateNavAgentData(loaded, error)) {
            archive.SetError(error);
            return;
        }
        data               = loaded;
        configDirty        = true;
        pendingTargetApply = data.autoMove;
        pendingStop        = !data.autoMove;
    }

    INavigationSystem *NavAgentComponent::GetNavigationSystem() const
    {
        auto *world = actor != nullptr ? actor->GetWorld() : nullptr;
        return world ? static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data()))) : nullptr;
    }

    NaviCrowdAgentConfig NavAgentComponent::MakeCrowdConfig() const
    {
        NaviCrowdAgentConfig cfg;
        cfg.radius           = data.radius;
        cfg.height           = data.height;
        cfg.maxSpeed         = data.maxSpeed;
        cfg.maxAcceleration  = data.maxAcceleration;
        cfg.separationWeight = data.separationWeight;
        cfg.avoidanceQuality = data.avoidanceQuality;
        return cfg;
    }

    void NavAgentComponent::EnsureRegistered()
    {
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        if (!crowd || !crowd->IsInitialized()) {
            agentId              = INVALID_CROWD_AGENT;
            boundCrowdGeneration = 0;
            return;
        }
        const uint64_t crowdGen = crowd->GetGeneration();
        if (agentId != INVALID_CROWD_AGENT && boundCrowdGeneration != crowdGen) {
            agentId              = INVALID_CROWD_AGENT;
            boundCrowdGeneration = 0;
        }
        NaviCrowdAgentState existing;
        if (agentId != INVALID_CROWD_AGENT && !crowd->GetAgentState(agentId, existing)) {
            agentId              = INVALID_CROWD_AGENT;
            boundCrowdGeneration = 0;
        }
        if (agentId == INVALID_CROWD_AGENT) {
            const Transform xf = ReadActorTransform(actor);
            agentId            = crowd->AddAgent(xf.translation, MakeCrowdConfig());
            configDirty        = false;
            if (agentId != INVALID_CROWD_AGENT) {
                boundCrowdGeneration = crowdGen;
                pendingStop          = false;
                if (pendingTargetApply || data.autoMove) {
                    pendingTargetApply = !crowd->SetMoveTarget(agentId, data.targetPosition);
                }
            }
        }
    }

    bool NavAgentComponent::SetMoveTarget(const Vector3 &target)
    {
        if (!std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z)) {
            return false;
        }
        data.targetPosition = target;
        data.autoMove       = true;
        pendingTargetApply  = true;
        pendingStop         = false;
        EnsureRegistered();
        if (!pendingTargetApply && agentId != INVALID_CROWD_AGENT) {
            return true;
        }
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        if (crowd && crowd->IsInitialized() && agentId != INVALID_CROWD_AGENT && crowd->GetGeneration() == boundCrowdGeneration) {
            const bool ok      = crowd->SetMoveTarget(agentId, target);
            pendingTargetApply = !ok;
            return ok;
        }
        return false;
    }

    void NavAgentComponent::Stop()
    {
        data.autoMove      = false;
        pendingTargetApply = false;
        pendingStop        = false;
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        if (crowd && crowd->IsInitialized() && agentId != INVALID_CROWD_AGENT && crowd->GetGeneration() == boundCrowdGeneration) {
            crowd->ResetMoveTarget(agentId);
        }
    }

    Vector3 NavAgentComponent::GetVelocity() const
    {
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        NaviCrowdAgentState state;
        if (crowd && crowd->IsInitialized() && agentId != INVALID_CROWD_AGENT && crowd->GetGeneration() == boundCrowdGeneration &&
            crowd->GetAgentState(agentId, state)) {
            return state.velocity;
        }
        return VEC3_ZERO;
    }

    bool NavAgentComponent::HasReachedTarget() const
    {
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        NaviCrowdAgentState state;
        if (crowd && crowd->IsInitialized() && agentId != INVALID_CROWD_AGENT && crowd->GetGeneration() == boundCrowdGeneration &&
            crowd->GetAgentState(agentId, state)) {
            return state.reachedTarget;
        }
        return false;
    }

    bool NavAgentComponent::TryAttachToWorld(std::string &error)
    {
        if (!ValidateNavAgentData(data, error)) {
            return false;
        }
        if (!GetNavigationSystem()) {
            error = "NavAgentComponent requires an attached Navigation world subsystem";
            return false;
        }
        pendingTargetApply = data.autoMove;
        pendingStop        = !data.autoMove;
        EnsureRegistered();
        return true;
    }

    void NavAgentComponent::OnDetachFromWorld()
    {
        if (agentId != INVALID_CROWD_AGENT) {
            if (auto *nav = GetNavigationSystem()) {
                if (auto *crowd = nav->GetCrowd(); crowd && crowd->IsInitialized() && crowd->GetGeneration() == boundCrowdGeneration) {
                    crowd->RemoveAgent(agentId);
                }
            }
            agentId              = INVALID_CROWD_AGENT;
            boundCrowdGeneration = 0;
        }
        pendingTargetApply = false;
        pendingStop        = false;
    }

    void NavAgentComponent::Tick(float)
    {
        EnsureRegistered();
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        if (!crowd || !crowd->IsInitialized() || agentId == INVALID_CROWD_AGENT || crowd->GetGeneration() != boundCrowdGeneration) {
            return;
        }
        if (configDirty) {
            crowd->UpdateAgentConfig(agentId, MakeCrowdConfig());
            configDirty = false;
        }
        if (pendingStop) {
            crowd->ResetMoveTarget(agentId);
            pendingStop = false;
        }
        if (pendingTargetApply) {
            if (crowd->SetMoveTarget(agentId, data.targetPosition)) {
                pendingTargetApply = false;
            }
        }
    }

    void NavAgentComponent::PostTick(float)
    {
        auto *nav   = GetNavigationSystem();
        auto *crowd = nav ? nav->GetCrowd() : nullptr;
        if (!crowd || !crowd->IsInitialized() || agentId == INVALID_CROWD_AGENT || crowd->GetGeneration() != boundCrowdGeneration) {
            return;
        }
        NaviCrowdAgentState state;
        if (crowd->GetAgentState(agentId, state) && actor != nullptr) {
            if (auto *tc = actor->GetComponent<TransformComponent>()) {
                tc->SetWorldTranslation(state.position);
            }
        }
    }

    void RegisterNavigationComponents(SerializationContext *context)
    {
        NavObstacleComponent::Reflect(context);
        NavModifierVolumeComponent::Reflect(context);
        NavOffMeshLinkComponent::Reflect(context);
        NavAgentComponent::Reflect(context);
    }

} // namespace sky::ai
