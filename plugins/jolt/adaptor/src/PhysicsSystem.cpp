//
// Created on 2026/09/23.
//

#include <jolt/PhysicsSystem.h>
#include <jolt/components/PhysicsBodyComponent.h>

#include <physics/PhysicsBackendRegistry.h>

#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>

#include <algorithm>
#include <cmath>
#include <core/logger/Logger.h>
#include <core/math/MathUtil.h>
#include <core/profile/Profiler.h>
#include <cstring>

namespace sky::phy {

    namespace {
        CounterPtr<TriangleMesh> BuildTriangleMesh(const std::vector<Vector3> &vertices, const std::vector<uint32_t> &indices)
        {
            if (vertices.empty() || indices.size() < 3 || indices.size() % 3 != 0) {
                return {};
            }
            CounterPtr<TriangleMesh> mesh = new TriangleMesh();
            mesh->position.resize(vertices.size() * sizeof(Vector3));
            std::memcpy(mesh->position.data(), vertices.data(), mesh->position.size());
            mesh->indexRaw.resize(indices.size() * sizeof(uint32_t));
            std::memcpy(mesh->indexRaw.data(), indices.data(), mesh->indexRaw.size());
            mesh->indexType = IndexType::U32;
            mesh->vtxStride = sizeof(Vector3);

            AABB box{vertices[0], vertices[0]};
            for (size_t i = 1; i < vertices.size(); ++i) {
                box.min = {std::min(box.min.x, vertices[i].x), std::min(box.min.y, vertices[i].y), std::min(box.min.z, vertices[i].z)};
                box.max = {std::max(box.max.x, vertices[i].x), std::max(box.max.y, vertices[i].y), std::max(box.max.z, vertices[i].z)};
            }
            mesh->AddView(0, static_cast<uint32_t>(vertices.size()), 0, static_cast<uint32_t>(indices.size()), box);
            return mesh;
        }

        CounterPtr<TriangleMesh> BuildBoxMesh(const Vector3 &halfExt)
        {
            const float x = halfExt.x, y = halfExt.y, z = halfExt.z;
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || x <= 0.f || y <= 0.f || z <= 0.f) {
                return {};
            }
            const std::vector<Vector3> vertices = {
                {-x, -y, -z}, {+x, -y, -z}, {+x, +y, -z}, {-x, +y, -z},
                {-x, -y, +z}, {+x, -y, +z}, {+x, +y, +z}, {-x, +y, +z},
            };
            // Right-handed CCW outward-facing winding: +Y top uses (3,7,6)/(3,6,2).
            const std::vector<uint32_t> indices = {
                3, 7, 6, 3, 6, 2, // +Y top
                0, 1, 5, 0, 5, 4, // -Y bottom
                1, 2, 6, 1, 6, 5, // +X
                0, 4, 7, 0, 7, 3, // -X
                4, 5, 6, 4, 6, 7, // +Z
                0, 3, 2, 0, 2, 1, // -Z
            };
            return BuildTriangleMesh(vertices, indices);
        }

        CounterPtr<TriangleMesh> BuildSphereMesh(float radius)
        {
            if (!std::isfinite(radius) || radius <= 0.f) {
                return {};
            }
            constexpr uint32_t   slices = 12;
            constexpr uint32_t   stacks = 8;
            constexpr float      pi     = 3.14159265358979323846f;
            std::vector<Vector3> vertices;
            vertices.reserve((stacks + 1) * (slices + 1));
            for (uint32_t st = 0; st <= stacks; ++st) {
                const float phi  = pi * static_cast<float>(st) / static_cast<float>(stacks);
                const float sinP = std::sin(phi);
                const float cosP = std::cos(phi);
                for (uint32_t sl = 0; sl <= slices; ++sl) {
                    const float theta = 2.f * pi * static_cast<float>(sl) / static_cast<float>(slices);
                    vertices.emplace_back(radius * sinP * std::cos(theta), radius * cosP, radius * sinP * std::sin(theta));
                }
            }
            std::vector<uint32_t> indices;
            const uint32_t        stride = slices + 1;
            for (uint32_t st = 0; st < stacks; ++st) {
                for (uint32_t sl = 0; sl < slices; ++sl) {
                    const uint32_t a = st * stride + sl;
                    const uint32_t b = a + 1;
                    const uint32_t c = (st + 1) * stride + sl;
                    const uint32_t d = c + 1;
                    if (st > 0) {
                        indices.push_back(a);
                        indices.push_back(b);
                        indices.push_back(c);
                    }
                    if (st + 1 < stacks) {
                        indices.push_back(b);
                        indices.push_back(d);
                        indices.push_back(c);
                    }
                }
            }
            return BuildTriangleMesh(vertices, indices);
        }

        CounterPtr<TriangleMesh> BuildCapsuleMesh(float radius, float cylHeight)
        {
            if (!std::isfinite(radius) || radius <= 0.f || !std::isfinite(cylHeight) || cylHeight < 0.f) {
                return {};
            }
            constexpr uint32_t   slices    = 12;
            constexpr uint32_t   hemiRings = 4;
            constexpr float      pi        = 3.14159265358979323846f;
            const float          halfCyl   = cylHeight * 0.5f;
            std::vector<Vector3> vertices;
            auto                 addRing   = [&](float y, float r) {
                for (uint32_t sl = 0; sl <= slices; ++sl) {
                    const float theta = 2.f * pi * static_cast<float>(sl) / static_cast<float>(slices);
                    vertices.emplace_back(r * std::cos(theta), y, r * std::sin(theta));
                }
            };
            for (uint32_t i = 0; i <= hemiRings; ++i) {
                const float phi = (pi * 0.5f) * static_cast<float>(i) / static_cast<float>(hemiRings);
                addRing(halfCyl + radius * std::cos(phi), radius * std::sin(phi));
            }
            for (uint32_t i = 0; i <= hemiRings; ++i) {
                const float phi = (pi * 0.5f) + (pi * 0.5f) * static_cast<float>(i) / static_cast<float>(hemiRings);
                addRing(-halfCyl + radius * std::cos(phi), radius * std::sin(phi));
            }
            const uint32_t        ringCount = (hemiRings + 1) * 2;
            const uint32_t        stride    = slices + 1;
            std::vector<uint32_t> indices;
            for (uint32_t r = 0; r + 1 < ringCount; ++r) {
                for (uint32_t sl = 0; sl < slices; ++sl) {
                    const uint32_t a = r * stride + sl;
                    const uint32_t b = a + 1;
                    const uint32_t c = (r + 1) * stride + sl;
                    const uint32_t d = c + 1;
                    if (r > 0) {
                        indices.push_back(a);
                        indices.push_back(b);
                        indices.push_back(c);
                    }
                    if (r + 2 < ringCount) {
                        indices.push_back(b);
                        indices.push_back(d);
                        indices.push_back(c);
                    }
                }
            }
            return BuildTriangleMesh(vertices, indices);
        }

        CounterPtr<TriangleMesh> BuildHeightFieldMesh(const ShapeDesc &shape)
        {
            if (shape.cols < 2 || shape.rows < 2 || static_cast<uint64_t>(shape.cols) * shape.rows > shape.samples.size() || shape.upAxis > 2 ||
                !std::isfinite(shape.scaleX) || shape.scaleX <= 0.f || !std::isfinite(shape.scaleZ) || shape.scaleZ <= 0.f ||
                !std::isfinite(shape.heightScale) || shape.heightScale == 0.f || !std::isfinite(shape.heightOffset)) {
                return {};
            }
            std::vector<Vector3>  vertices;
            std::vector<uint32_t> indices;
            vertices.reserve(static_cast<size_t>(shape.cols) * shape.rows);
            for (uint32_t rz = 0; rz < shape.rows; ++rz) {
                for (uint32_t cx = 0; cx < shape.cols; ++cx) {
                    const float raw = shape.samples[static_cast<size_t>(rz) * shape.cols + cx];
                    const float h   = std::isfinite(raw) ? raw * shape.heightScale + shape.heightOffset : 0.f;
                    const float a   = (static_cast<float>(cx) - static_cast<float>(shape.cols - 1) * 0.5f) * shape.scaleX;
                    const float b   = (static_cast<float>(rz) - static_cast<float>(shape.rows - 1) * 0.5f) * shape.scaleZ;
                    if (shape.upAxis == 1) {
                        vertices.emplace_back(a, h, b);
                    } else if (shape.upAxis == 0) {
                        vertices.emplace_back(h, -a, b);
                    } else {
                        vertices.emplace_back(a, -b, h);
                    }
                }
            }
            for (uint32_t rz = 0; rz + 1 < shape.rows; ++rz) {
                for (uint32_t cx = 0; cx + 1 < shape.cols; ++cx) {
                    const uint32_t i00 = rz * shape.cols + cx;
                    const uint32_t i10 = i00 + 1;
                    const uint32_t i01 = (rz + 1) * shape.cols + cx;
                    const uint32_t i11 = i01 + 1;
                    if (!std::isfinite(shape.samples[i00]) || !std::isfinite(shape.samples[i10]) || !std::isfinite(shape.samples[i01]) ||
                        !std::isfinite(shape.samples[i11])) {
                        continue;
                    }
                    indices.push_back(i00);
                    indices.push_back(i01);
                    indices.push_back(i10);
                    indices.push_back(i10);
                    indices.push_back(i01);
                    indices.push_back(i11);
                }
            }
            return BuildTriangleMesh(vertices, indices);
        }

        CounterPtr<TriangleMesh> BuildCenteredBoxMesh(const Vector3 &center, const Vector3 &half)
        {
            const Vector3 safeHalf(std::max(half.x, 1e-3f), std::max(half.y, 1e-3f), std::max(half.z, 1e-3f));
            auto          box = BuildBoxMesh(safeHalf);
            if (box && (center.x != 0.f || center.y != 0.f || center.z != 0.f)) {
                const size_t count = box->position.size() / sizeof(Vector3);
                for (size_t i = 0; i < count; ++i) {
                    Vector3 v;
                    std::memcpy(&v, box->position.data() + i * sizeof(Vector3), sizeof(v));
                    v += center;
                    std::memcpy(box->position.data() + i * sizeof(Vector3), &v, sizeof(v));
                }
                if (!box->views.empty()) {
                    box->views[0].aabb = {center - safeHalf, center + safeHalf};
                }
            }
            return box;
        }

        CounterPtr<TriangleMesh> BuildConvexHullMesh(const std::vector<Vector3> &points)
        {
            if (points.empty()) {
                return {};
            }
            AABB bounds{points[0], points[0]};
            for (const auto &p : points) {
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
                    return {};
                }
                bounds.min = {std::min(bounds.min.x, p.x), std::min(bounds.min.y, p.y), std::min(bounds.min.z, p.z)};
                bounds.max = {std::max(bounds.max.x, p.x), std::max(bounds.max.y, p.y), std::max(bounds.max.z, p.z)};
            }
            // Build an exact incremental convex hull when non-degenerate; fall back to conservative AABB box.
            const Vector3 center = (bounds.min + bounds.max) * 0.5f;
            const Vector3 half   = (bounds.max - bounds.min) * 0.5f;
            if (points.size() < 4 || points.size() > 48 || half.x <= 1e-4f || half.y <= 1e-4f || half.z <= 1e-4f) {
                return BuildCenteredBoxMesh(center, half);
            }
            const size_t          n = points.size();
            std::vector<uint32_t> indices;
            for (size_t i = 0; i < n; ++i) {
                for (size_t j = i + 1; j < n; ++j) {
                    for (size_t k = j + 1; k < n; ++k) {
                        const Vector3 rawNormal = (points[j] - points[i]).Cross(points[k] - points[i]);
                        const float   lenSq     = rawNormal.Dot(rawNormal);
                        if (lenSq <= 1e-12f) {
                            continue;
                        }
                        const Vector3 normal = rawNormal * (1.f / std::sqrt(lenSq));
                        int           pos = 0, neg = 0;
                        for (size_t m = 0; m < n; ++m) {
                            if (m == i || m == j || m == k) {
                                continue;
                            }
                            const float d = normal.Dot(points[m] - points[i]);
                            if (d > 1e-4f) {
                                ++pos;
                            } else if (d < -1e-4f) {
                                ++neg;
                            }
                            if (pos > 0 && neg > 0) {
                                break;
                            }
                        }
                        if (pos == 0) {
                            indices.push_back(static_cast<uint32_t>(i));
                            indices.push_back(static_cast<uint32_t>(j));
                            indices.push_back(static_cast<uint32_t>(k));
                        } else if (neg == 0) {
                            indices.push_back(static_cast<uint32_t>(i));
                            indices.push_back(static_cast<uint32_t>(k));
                            indices.push_back(static_cast<uint32_t>(j));
                        }
                    }
                }
            }
            if (!indices.empty()) {
                return BuildTriangleMesh({points.begin(), points.begin() + static_cast<ptrdiff_t>(n)}, indices);
            }
            return BuildCenteredBoxMesh(center, half);
        }

        bool IsIdentityRigid(const Transform &xf)
        {
            return xf.translation.x == 0.f && xf.translation.y == 0.f && xf.translation.z == 0.f && xf.rotation.x == 0.f &&
                   xf.rotation.y == 0.f && xf.rotation.z == 0.f && xf.rotation.w == 1.f;
        }

        CounterPtr<TriangleMesh> TransformMeshVertices(const CounterPtr<TriangleMesh> &src, const Transform &localXf)
        {
            if (!src || IsIdentityRigid(localXf) || src->vtxStride < sizeof(Vector3) || src->position.size() % src->vtxStride != 0) {
                return src;
            }
            CounterPtr<TriangleMesh> dst = new TriangleMesh();
            const size_t             vtxCount = src->position.size() / src->vtxStride;
            dst->position.resize(vtxCount * sizeof(Vector3));
            dst->indexRaw  = src->indexRaw;
            dst->vtxStride = sizeof(Vector3);
            dst->indexType = src->indexType;
            dst->views     = src->views;
            for (size_t i = 0; i < vtxCount; ++i) {
                Vector3 v;
                std::memcpy(&v, src->position.data() + i * src->vtxStride, sizeof(v));
                const Vector3 moved = localXf.Translate(v);
                std::memcpy(dst->position.data() + i * sizeof(Vector3), &moved, sizeof(moved));
            }
            const Matrix4 mat = localXf.ToMatrix();
            for (auto &view : dst->views) {
                view.aabb = AABB::Transform(view.aabb, mat);
            }
            return dst;
        }

        void CollectShapeMeshes(const ShapeDesc                  &shape,
                                const Transform                  &actorTransform,
                                const Transform                  &parentLocalRigid,
                                std::vector<CollisionMeshInstance> &out,
                                uint32_t                          depth)
        {
            if (depth > 32) {
                return;
            }
            Transform local;
            local.translation = shape.pivot;
            local.rotation    = shape.rotation;
            local.scale       = VEC3_ONE;
            // Match Jolt's cooking order: compose rigid pivot/rotation hierarchy first, then apply actor scale/world transform.
            const Transform localRigid = parentLocalRigid * local;

            CounterPtr<TriangleMesh> mesh;
            switch (shape.type) {
            case ShapeType::TriangleMesh:
                mesh = shape.meshData;
                break;
            case ShapeType::Box:
                mesh = BuildBoxMesh(shape.halfExt);
                break;
            case ShapeType::Sphere:
                mesh = BuildSphereMesh(shape.radius);
                break;
            case ShapeType::Capsule:
                mesh = BuildCapsuleMesh(shape.radius, shape.height);
                break;
            case ShapeType::HeightField:
                mesh = BuildHeightFieldMesh(shape);
                break;
            case ShapeType::ConvexHull:
                mesh = BuildConvexHullMesh(shape.points);
                break;
            case ShapeType::Compound:
                for (const auto &child : shape.children) {
                    CollectShapeMeshes(child, actorTransform, localRigid, out, depth + 1);
                }
                return;
            default:
                return;
            }
            if (mesh) {
                CollisionMeshInstance instance;
                instance.mesh      = TransformMeshVertices(mesh, localRigid);
                instance.transform = actorTransform;
                out.push_back(std::move(instance));
            }
        }
    } // namespace

    PhysicsSystem::~PhysicsSystem()
    {
        closing      = true;
        auto closing = std::move(stepListeners);
        if (world) {
            for (const auto &listener : closing) {
                listener->OnPhysicsWorldClosing(*world);
            }
        }
    }

    bool PhysicsSystem::Init(const PhysicsWorldDesc &desc)
    {
        if (world || stepping || closing) {
            status = {PhysicsError::InvalidState, "Physics system is already initialized"};
            return false;
        }
        world  = std::unique_ptr<IPhysicsWorld>(PhysicsBackendRegistry::Get().CreateWorld(desc));
        status = world ? PhysicsStatus{} : PhysicsStatus{PhysicsError::BackendFailure, "Physics world creation failed"};
        return world != nullptr;
    }

    void PhysicsSystem::OnAttachToWorld(World &world)
    {
        attachedWorld = &world;
    }

    void PhysicsSystem::OnDetachFromWorld(World &world)
    {
        attachedWorld = nullptr;
    }

    void PhysicsSystem::StartSimulation()
    {
        SetSimulating(true);
    }

    void PhysicsSystem::StopSimulation()
    {
        SetSimulating(false);
    }

    void PhysicsSystem::SetSimulating(bool value)
    {
        simulating = value;
    }

    bool PhysicsSystem::IsSimulating() const
    {
        return simulating;
    }

    void PhysicsSystem::SingleStep()
    {
        RunSteps(1, 1.f);
    }

    void PhysicsSystem::Tick(float time)
    {
        SKY_PROFILE_NAME("Physics::Tick")
        if (stepping || closing) {
            status = {PhysicsError::InvalidState, "Physics stepping is reentrant or closing"};
            return;
        }
        pendingEvents.clear();
        if (world == nullptr || !simulating || !std::isfinite(time) || time < 0) {
            return;
        }
        const uint32_t steps = stepper.Advance(time);
        RunSteps(steps, stepper.GetInterpolationAlpha());
    }

    void PhysicsSystem::RunSteps(uint32_t count, float alpha)
    {
        if (stepping || closing) {
            status = {PhysicsError::InvalidState, "Recursive physics stepping is unsupported"};
            return;
        }
        pendingEvents.clear();
        if (!world) {
            status = {PhysicsError::InvalidState, "Physics world is unavailable"};
            return;
        }
        std::vector<PhysicsEvent> completed;
        stepping = true;
        for (uint32_t i = 0; i < count; ++i) {
            const float delta    = stepper.GetConfig().fixedDelta;
            const auto  snapshot = stepListeners;
            status               = {};
            for (const auto &listener : snapshot) {
                if (std::find(stepListeners.begin(), stepListeners.end(), listener) != stepListeners.end()) {
                    status = listener->BeforePhysicsStep(*world, delta);
                    if (!status) {
                        break;
                    }
                }
            }
            if (status) {
                status = world->Step(delta);
            }
            if (!status) {
                simulating = false;
                LOG_E("Jolt", "%s", status.message.c_str());
                break;
            }
            world->DrainEvents(completed);
            for (const auto &listener : snapshot) {
                if (std::find(stepListeners.begin(), stepListeners.end(), listener) != stepListeners.end()) {
                    const auto published = listener->AfterPhysicsStep(*world, delta);
                    if (!published && status) {
                        status = published;
                    }
                }
            }
            if (!status) {
                simulating = false;
                LOG_E("Jolt", "%s", status.message.c_str());
                break;
            }
        }
        if (status) {
            world->SetInterpolationAlpha(alpha);
            presentationAlpha = alpha;
        }
        stepping = false;
        pendingEvents.insert(pendingEvents.end(), completed.begin(), completed.end());
        if (!completed.empty()) {
            const auto snapshot = listeners;
            for (auto *listener : snapshot) {
                if (std::find(listeners.begin(), listeners.end(), listener) != listeners.end())
                    listener->OnPhysicsEvents(completed);
            }
        }
    }

    PhysicsStatus PhysicsSystem::AddStepListener(std::shared_ptr<IPhysicsStepListener> listener)
    {
        if (closing) {
            return {PhysicsError::InvalidState, "Physics world is closing"};
        }
        if (!listener) {
            return {PhysicsError::InvalidArgument, "Physics step listener is null"};
        }
        if (std::find(stepListeners.begin(), stepListeners.end(), listener) != stepListeners.end()) {
            return {PhysicsError::InvalidArgument, "Physics step listener is already registered"};
        }
        stepListeners.push_back(std::move(listener));
        return {};
    }

    void PhysicsSystem::RemoveStepListener(const IPhysicsStepListener *listener)
    {
        std::erase_if(stepListeners, [listener](const auto &entry) { return entry.get() == listener; });
    }

    PhysicsStatus PhysicsSystem::SetOptions(const PhysicsOptions &options)
    {
        if (world != nullptr) {
            status = world->SetOptions(options);
        } else {
            status = {PhysicsError::InvalidState, "Physics world is unavailable"};
        }
        return status;
    }

    PhysicsOptions PhysicsSystem::GetOptions() const
    {
        return world != nullptr ? world->GetOptions() : PhysicsOptions{};
    }

    void PhysicsSystem::AddEventListener(IPhysicsEventListener *listener)
    {
        if (listener != nullptr && std::find(listeners.begin(), listeners.end(), listener) == listeners.end()) {
            listeners.push_back(listener);
        }
    }

    void PhysicsSystem::RemoveEventListener(IPhysicsEventListener *listener)
    {
        listeners.erase(std::remove(listeners.begin(), listeners.end(), listener), listeners.end());
    }

    void PhysicsSystem::DrainEvents(std::vector<PhysicsEvent> &out)
    {
        out.insert(out.end(), pendingEvents.begin(), pendingEvents.end());
        pendingEvents.clear();
    }

    PhysicsWorldStats PhysicsSystem::GetStats() const
    {
        return world != nullptr ? world->GetStats() : PhysicsWorldStats{};
    }

    void PhysicsSystem::GatherCollisionMeshes(std::vector<CollisionMeshInstance> &out) const
    {
        if (attachedWorld == nullptr) {
            return;
        }
        for (const auto &actor : attachedWorld->GetActors()) {
            auto *body = actor->GetComponent<PhysicsBodyComponent>();
            if (body == nullptr || !IsValid(body->GetObjectId()) || body->GetKind() != BodyKind::Static || body->GetData().isTrigger) {
                continue;
            }
            Transform worldTransform;
            if (auto *transform = actor->GetComponent<TransformComponent>()) {
                worldTransform = transform->GetWorldTransform();
            }
            CollectShapeMeshes(body->GetResolvedShape(), worldTransform, Transform::GetIdentity(), out, 0);
        }
    }

    bool PhysicsSystem::BeginAttachmentGroup(std::span<Actor *const> actors, std::string &error)
    {
        if (!world) {
            error = "Physics world is unavailable";
            return false;
        }
        uint32_t count = 0;
        for (auto *actor : actors)
            count += actor->GetComponent<PhysicsBodyComponent>() ? 1 : 0;
        status = world->BeginActivation(count);
        error  = status.message;
        return static_cast<bool>(status);
    }
    void PhysicsSystem::EndAttachmentGroup(bool commit)
    {
        if (world)
            world->EndActivation(commit);
    }
    void PhysicsSystem::BeforeDetachGroup(std::span<Actor *const> actors)
    {
        for (auto *actor : actors)
            if (auto *body = actor->GetComponent<PhysicsBodyComponent>(); body && IsValid(body->GetObjectId()))
                world->DestroyObject(body->GetObjectId());
    }
    bool PhysicsSystem::CanDetachGroup(std::span<Actor *const> actors) const
    {
        if (!world)
            return false;
        std::vector<PhysicsObjectId> bodies;
        for (auto *actor : actors)
            if (auto *body = actor->GetComponent<PhysicsBodyComponent>(); body && IsValid(body->GetObjectId()))
                bodies.push_back(body->GetObjectId());
        return world->CanRetire(bodies);
    }

    PhysicsSystem *AttachPhysicsSystem(World &world, const PhysicsWorldDesc &desc)
    {
        auto system = std::make_unique<PhysicsSystem>();
        if (!system->Init(desc)) {
            return nullptr;
        }
        auto *raw = system.get();
        world.AddSubSystem(Name(PhysicsSystem::NAME.data()), system.release());
        return raw;
    }

} // namespace sky::phy
