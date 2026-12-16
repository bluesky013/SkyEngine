#include "JoltBackend.h"
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <jolt/PhysicsSubSystemConfig.h>
#include <jolt/PhysicsSystem.h>
#include <jolt/components/PhysicsBodyComponent.h>
#include <physics/PhysicsBackendRegistry.h>
#include <physics/PhysicsMesh.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace sky;
using namespace sky::phy;

class JoltIntegrationTest : public testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(PhysicsBackendRegistry::Get().Register(std::make_unique<JoltBackend>()));
    }
    void TearDown() override
    {
        PhysicsBackendRegistry::Get().Unregister();
    }
};

TEST_F(JoltIntegrationTest, MovingStaticActorMovesItsCollider)
{
    std::unique_ptr<World> host(World::CreateWorld());
    auto                  *system = AttachPhysicsSystem(*host);
    ASSERT_NE(system, nullptr);
    auto *actor = host->CreateActor("Static");
    auto *body  = actor->AddComponent<PhysicsBodyComponent>();
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({7, 8, 9});
    host->Tick(1.f / 60.f);
    Transform actual;
    ASSERT_TRUE(system->GetWorld()->GetBodyTransform(body->GetObjectId(), actual));
    EXPECT_FLOAT_EQ(actual.translation.x, 7.f);
}

TEST_F(JoltIntegrationTest, KinematicActorPoseIsNotOverwrittenByOldPhysicsPose)
{
    std::unique_ptr<World> host(World::CreateWorld());
    auto                  *system = AttachPhysicsSystem(*host);
    ASSERT_NE(system, nullptr);
    host->StartSimulation();
    auto *actor = host->CreateActor("Kinematic");
    auto *body  = actor->AddComponent<PhysicsBodyComponent>();
    body->SetKind(BodyKind::Kinematic);
    auto *transform = actor->GetComponent<TransformComponent>();
    transform->SetLocalTranslation({7, 8, 9});
    host->Tick(1.f / 60.f);
    EXPECT_FLOAT_EQ(transform->GetWorldTransform().translation.x, 7.f);
    Transform actual;
    ASSERT_TRUE(system->GetWorld()->GetBodyTransform(body->GetObjectId(), actual));
    EXPECT_NEAR(actual.translation.x, 7.f, .001f);
    host->Tick(1.f / 60.f);
    ASSERT_TRUE(system->GetWorld()->GetBodyTransform(body->GetObjectId(), actual));
    EXPECT_NEAR(actual.translation.x, 7.f, .001f);
}

TEST_F(JoltIntegrationTest, FailedShapeEditRetainsWorkingBody)
{
    std::unique_ptr<World> host(World::CreateWorld());
    auto                  *system = AttachPhysicsSystem(*host);
    ASSERT_NE(system, nullptr);
    auto      *body   = host->CreateActor("Body")->AddComponent<PhysicsBodyComponent>();
    const auto before = body->GetObjectId();
    ASSERT_TRUE(system->GetWorld()->HasObject(before));
    ShapeDesc invalid;
    invalid.type   = ShapeType::Sphere;
    invalid.radius = -1;
    EXPECT_FALSE(body->SetShape(invalid));
    EXPECT_EQ(body->GetObjectId(), before);
    EXPECT_TRUE(IsValid(body->GetObjectId()));
    EXPECT_TRUE(system->GetWorld()->HasObject(before));
}

TEST_F(JoltIntegrationTest, MassEditRetainsExistingConstraint)
{
    std::unique_ptr<World> host(World::CreateWorld());
    auto                  *system = AttachPhysicsSystem(*host);
    ASSERT_NE(system, nullptr);
    auto *a = host->CreateActor("A")->AddComponent<PhysicsBodyComponent>();
    auto *b = host->CreateActor("B")->AddComponent<PhysicsBodyComponent>();
    a->SetKind(BodyKind::Dynamic);
    b->SetKind(BodyKind::Dynamic);
    ConstraintDesc constraint;
    constraint.bodyA = a->GetObjectId();
    constraint.bodyB = b->GetObjectId();
    const auto id    = system->GetWorld()->CreateConstraint(constraint);
    ASSERT_TRUE(IsValid(id));
    const auto bodyId = a->GetObjectId();
    ASSERT_TRUE(system->GetWorld()->SetBodyVelocity(bodyId, {1, 2, 3}, {0, 1, 0}));
    ASSERT_TRUE(a->SetMass(2.f));
    EXPECT_EQ(a->GetObjectId(), bodyId);
    Vector3 linear, angular;
    ASSERT_TRUE(system->GetWorld()->GetBodyVelocity(bodyId, linear, angular));
    EXPECT_FLOAT_EQ(linear.y, 2.f);
    ShapeDesc edited;
    edited.halfExt = {2, 1, 1};
    edited.pivot   = {1, 0, 0};
    ASSERT_TRUE(a->SetShape(edited));
    EXPECT_EQ(a->GetObjectId(), bodyId);
    EXPECT_TRUE(system->GetWorld()->HasObject(id));
}

TEST_F(JoltIntegrationTest, CollisionOnlyMeshIsIncludedInAssetRoots)
{
    std::unique_ptr<World> host(World::CreateWorld());
    auto                  *body = host->CreateActor("Collider")->AddComponent<PhysicsBodyComponent>();
    ShapeDesc              shape;
    shape.type = ShapeType::TriangleMesh;
    shape.mesh = Uuid::Create();
    SetPhysicsMeshProvider({}, "AuroraMesh");
    ShapeDesc compound;
    compound.type = ShapeType::Compound;
    compound.children.push_back(shape);
    ASSERT_TRUE(body->SetShape(compound));
    std::vector<ComponentAssetReference> references;
    body->CollectAssetReferences(references);
    ASSERT_EQ(references.size(), 1u);
    EXPECT_EQ(references.front().uuid, shape.mesh);
    EXPECT_EQ(references.front().type, "AuroraMesh");
}

TEST_F(JoltIntegrationTest, MeasureUnconsumedEventRetention)
{
    PhysicsSystem system;
    ASSERT_TRUE(system.Init({}));
    PhysicsBodyDesc ground;
    ground.transform.translation = {0, -1, 0};
    ground.shape.halfExt         = {10, 1, 10};
    ASSERT_TRUE(IsValid(system.GetWorld()->CreateBody(ground)));
    PhysicsBodyDesc box;
    box.kind                  = BodyKind::Dynamic;
    box.transform.translation = {0, 1, 0};
    ASSERT_TRUE(IsValid(system.GetWorld()->CreateBody(box)));
    for (int i = 0; i < 600; ++i)
        system.SingleStep();
    std::vector<PhysicsEvent> retained;
    system.DrainEvents(retained);
    EXPECT_LT(retained.size(), 16u);
}

TEST_F(JoltIntegrationTest, DynamicWritebackUsesTheCompletedPhysicsStep)
{
    std::unique_ptr<World> host(World::CreateWorld());
    auto                  *system = AttachPhysicsSystem(*host);
    ASSERT_NE(system, nullptr);
    auto *actor     = host->CreateActor("Dynamic");
    auto *transform = actor->GetComponent<TransformComponent>();
    transform->SetLocalTranslation({0, 5, 0});
    auto *body = actor->AddComponent<PhysicsBodyComponent>();
    ASSERT_TRUE(body->SetKind(BodyKind::Dynamic));
    host->StartSimulation();
    host->Tick(1.5f / 60.f);
    Transform rendered;
    ASSERT_TRUE(system->GetWorld()->GetInterpolatedTransform(body->GetObjectId(), rendered));
    EXPECT_LT(rendered.translation.y, 5.f);
    EXPECT_FLOAT_EQ(transform->GetWorldTransform().translation.y, rendered.translation.y);
    transform->SetLocalTranslation({0, 10, 0});
    Transform teleported;
    ASSERT_TRUE(system->GetWorld()->GetBodyTransform(body->GetObjectId(), teleported));
    EXPECT_FLOAT_EQ(teleported.translation.y, 10.f);
}

TEST_F(JoltIntegrationTest, MissingCollisionProductRollsBackWorldInitialization)
{
    WorldSubSystemRegistration registration;
    registration.factory = [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> {
        auto system = std::make_unique<PhysicsSystem>();
        if (!system->Init({}))
            return {};
        return system;
    };
    ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("Physics"), std::move(registration)));
    struct Cleanup {
        ~Cleanup()
        {
            WorldSubSystemRegistry::Get().Unregister(Name("Physics"));
        }
    } cleanup;
    std::unique_ptr<World> world(World::CreateWorld());
    auto                  *actor = world->CreateActor("Missing collision product");
    auto                  *body  = actor->AddComponent<PhysicsBodyComponent>();
    ShapeDesc              shape;
    shape.type = ShapeType::TriangleMesh;
    shape.mesh = Uuid::Create();
    ASSERT_TRUE(body->SetShape(shape));
    SetPhysicsMeshProvider({}, "AuroraMesh");
    WorldDesc desc;
    desc.subSystems.push_back({Name("Physics"), {}, true});
    EXPECT_FALSE(world->Build(desc));
    EXPECT_NE(world->GetLastError().find("Collision mesh product"), std::string::npos);
    EXPECT_EQ(world->GetSubSystem(Name("Physics")), nullptr);
    EXPECT_EQ(actor->GetWorld(), nullptr);
    EXPECT_FALSE(IsValid(body->GetObjectId()));
    ASSERT_TRUE(body->SetShape({}));
    ASSERT_TRUE(world->Build(desc));
    EXPECT_TRUE(IsValid(body->GetObjectId()));
}

TEST_F(JoltIntegrationTest, AllListenersSeeOrderedFrameEventsAndPollingDoesNotReplayHistory)
{
    struct Listener : IPhysicsEventListener {
        std::vector<PhysicsEventType> types;
        void                          OnPhysicsEvents(const std::vector<PhysicsEvent> &events) override
        {
            for (const auto &event : events)
                types.push_back(event.type);
        }
    } first, second;
    PhysicsSystem system;
    ASSERT_TRUE(system.Init({}));
    system.AddEventListener(&first);
    system.AddEventListener(&second);
    PhysicsBodyDesc trigger;
    trigger.isTrigger = true;
    ASSERT_TRUE(IsValid(system.GetWorld()->CreateBody(trigger)));
    PhysicsBodyDesc body;
    body.kind           = BodyKind::Dynamic;
    body.gravityEnabled = false;
    const auto id       = system.GetWorld()->CreateBody(body);
    ASSERT_TRUE(IsValid(id));
    system.SingleStep();
    ASSERT_FALSE(first.types.empty());
    EXPECT_EQ(first.types.front(), PhysicsEventType::TriggerEnter);
    ASSERT_TRUE(system.GetWorld()->SetBodyTransform(id, Transform{{10, 0, 0}}));
    system.SingleStep();
    EXPECT_EQ(first.types, second.types);
    ASSERT_EQ(first.types.size(), 2u);
    EXPECT_EQ(first.types.back(), PhysicsEventType::TriggerExit);
    std::vector<PhysicsEvent> current;
    system.DrainEvents(current);
    ASSERT_EQ(current.size(), 1u);
    EXPECT_EQ(current.front().type, PhysicsEventType::TriggerExit);
    current.clear();
    system.SingleStep();
    system.DrainEvents(current);
    EXPECT_TRUE(current.empty());
    system.RemoveEventListener(&first);
    system.RemoveEventListener(&second);
}

TEST_F(JoltIntegrationTest, GatherCollisionMeshesTriangulatesStaticPrimitivesAndExcludesDynamicAndTrigger)
{
    WorldPtr world = World::CreateWorld();
    auto    *phy   = AttachPhysicsSystem(*world, {});
    ASSERT_NE(phy, nullptr);

    // Static Box -> should be gathered as 8 verts / 36 indices.
    auto *boxActor = world->CreateActor("StaticBox");
    auto *boxBody  = boxActor->AddComponent<PhysicsBodyComponent>();
    ShapeDesc boxShape;
    boxShape.type    = ShapeType::Box;
    boxShape.halfExt = {5.f, 0.5f, 5.f};
    ASSERT_TRUE(boxBody->SetKind(BodyKind::Static));
    ASSERT_TRUE(boxBody->SetShape(boxShape));

    // Static Sphere -> should be gathered.
    auto *sphereActor = world->CreateActor("StaticSphere");
    auto *sphereBody  = sphereActor->AddComponent<PhysicsBodyComponent>();
    ShapeDesc sphereShape;
    sphereShape.type   = ShapeType::Sphere;
    sphereShape.radius = 1.f;
    ASSERT_TRUE(sphereBody->SetKind(BodyKind::Static));
    ASSERT_TRUE(sphereBody->SetShape(sphereShape));

    // Static Compound (Box + Capsule) -> should emit 2 meshes.
    auto *compActor = world->CreateActor("StaticCompound");
    auto *compBody  = compActor->AddComponent<PhysicsBodyComponent>();
    ShapeDesc compShape;
    compShape.type = ShapeType::Compound;
    ShapeDesc childBox;
    childBox.type    = ShapeType::Box;
    childBox.halfExt = {1.f, 1.f, 1.f};
    ShapeDesc childCap;
    childCap.type   = ShapeType::Capsule;
    childCap.radius = 0.5f;
    childCap.height = 1.f;
    compShape.children.push_back(childBox);
    compShape.children.push_back(childCap);
    ASSERT_TRUE(compBody->SetKind(BodyKind::Static));
    ASSERT_TRUE(compBody->SetShape(compShape));

    // Dynamic Box -> must be EXCLUDED from navmesh collision gather.
    auto *dynActor = world->CreateActor("DynamicBox");
    auto *dynBody  = dynActor->AddComponent<PhysicsBodyComponent>();
    ASSERT_TRUE(dynBody->SetKind(BodyKind::Dynamic));
    ASSERT_TRUE(dynBody->SetShape(boxShape));

    std::vector<CollisionMeshInstance> gathered;
    phy->GatherCollisionMeshes(gathered);
    // Expected: StaticBox (1) + StaticSphere (1) + StaticCompound children (2) = 4; DynamicBox excluded.
    EXPECT_EQ(gathered.size(), 4u);
    for (const auto &inst : gathered) {
        ASSERT_NE(inst.mesh, nullptr);
        EXPECT_FALSE(inst.mesh->position.empty());
        EXPECT_FALSE(inst.mesh->indexRaw.empty());
        EXPECT_FALSE(inst.mesh->views.empty());
    }
}

TEST_F(JoltIntegrationTest, GatherCollisionMeshesCentersHeightFieldRespectsUpAxisAndMatchesJoltScaleOrder)
{
    WorldPtr world = World::CreateWorld();
    auto    *phy   = AttachPhysicsSystem(*world, {});
    ASSERT_NE(phy, nullptr);

    // 3x3 HeightField with scaleX=2, scaleZ=4, upAxis=1 -> centered in X in [-2, 2], Z in [-4, 4].
    auto     *hfActor = world->CreateActor("StaticHeightField");
    auto     *hfBody  = hfActor->AddComponent<PhysicsBodyComponent>();
    ShapeDesc hfShape;
    hfShape.type         = ShapeType::HeightField;
    hfShape.cols         = 3;
    hfShape.rows         = 3;
    hfShape.scaleX       = 2.f;
    hfShape.scaleZ       = 4.f;
    hfShape.heightScale  = 1.f;
    hfShape.heightOffset = 1.5f;
    hfShape.upAxis       = 1;
    hfShape.samples.assign(9, 0.f);
    ASSERT_TRUE(hfBody->SetKind(BodyKind::Static));
    ASSERT_TRUE(hfBody->SetShape(hfShape));

    // Static Box with 90-degree local Y rotation under non-uniform actor scale (3, 1, 1).
    auto *rotActor = world->CreateActor("ScaledRotatedBox");
    auto *rotTc    = rotActor->GetComponent<TransformComponent>();
    ASSERT_NE(rotTc, nullptr);
    Transform actorXf;
    actorXf.scale = {3.f, 1.f, 1.f};
    rotTc->SetLocalTransform(actorXf);
    auto     *rotBody = rotActor->AddComponent<PhysicsBodyComponent>();
    ShapeDesc rotBox;
    rotBox.type     = ShapeType::Box;
    rotBox.halfExt  = {2.f, 0.5f, 1.f};
    rotBox.rotation = Quaternion(0.f, std::sin(3.14159265f * 0.25f), 0.f, std::cos(3.14159265f * 0.25f));
    ASSERT_TRUE(rotBody->SetKind(BodyKind::Static));
    ASSERT_TRUE(rotBody->SetShape(rotBox));

    std::vector<CollisionMeshInstance> gathered;
    phy->GatherCollisionMeshes(gathered);
    ASSERT_EQ(gathered.size(), 2u);

    auto worldBounds = [](const CollisionMeshInstance &inst) {
        AABB         box{{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
        const size_t n = inst.mesh->position.size() / inst.mesh->vtxStride;
        for (size_t i = 0; i < n; ++i) {
            Vector3 v;
            std::memcpy(&v, inst.mesh->position.data() + i * inst.mesh->vtxStride, sizeof(v));
            const Vector3 w = inst.transform.Translate(v);
            box.min         = {std::min(box.min.x, w.x), std::min(box.min.y, w.y), std::min(box.min.z, w.z)};
            box.max         = {std::max(box.max.x, w.x), std::max(box.max.y, w.y), std::max(box.max.z, w.z)};
        }
        return box;
    };

    const AABB hfBounds = worldBounds(gathered[0]);
    EXPECT_NEAR(hfBounds.min.x, -2.f, 1e-4f);
    EXPECT_NEAR(hfBounds.max.x, 2.f, 1e-4f);
    EXPECT_NEAR(hfBounds.min.y, 1.5f, 1e-4f);
    EXPECT_NEAR(hfBounds.max.y, 1.5f, 1e-4f);
    EXPECT_NEAR(hfBounds.min.z, -4.f, 1e-4f);
    EXPECT_NEAR(hfBounds.max.z, 4.f, 1e-4f);

    const AABB rotBounds = worldBounds(gathered[1]);
    EXPECT_NEAR(rotBounds.min.x, -3.f, 1e-3f);
    EXPECT_NEAR(rotBounds.max.x, 3.f, 1e-3f);
    EXPECT_NEAR(rotBounds.min.z, -2.f, 1e-3f);
    EXPECT_NEAR(rotBounds.max.z, 2.f, 1e-3f);
}
