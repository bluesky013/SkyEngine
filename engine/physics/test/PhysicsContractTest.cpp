#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <physics/PhysicsBody.h>
#include <physics/PhysicsCharacter.h>
#include <physics/PhysicsConstraint.h>
#include <physics/PhysicsShapes.h>
#include <string>

using namespace sky;
using namespace sky::phy;

namespace {
    PhysicsObjectId ValidBodyId()
    {
        return {1, 1};
    }

    ShapeDesc BoxShape()
    {
        ShapeDesc shape;
        shape.type    = ShapeType::Box;
        shape.halfExt = {1.f, 1.f, 1.f};
        return shape;
    }

    ShapeDesc SphereShape()
    {
        ShapeDesc shape;
        shape.type   = ShapeType::Sphere;
        shape.radius = 0.5f;
        return shape;
    }
} // namespace

TEST(PhysicsContractTest, ValidatesShapeVariantsAndRejectsMalformedInputs)
{
    std::string error;
    EXPECT_TRUE(ValidateShape(BoxShape(), &error));
    EXPECT_TRUE(error.empty());
    EXPECT_TRUE(ValidateShape(SphereShape()));

    ShapeDesc box = BoxShape();
    box.halfExt.y = 0.f;
    EXPECT_FALSE(ValidateShape(box, &error));
    EXPECT_FALSE(error.empty());

    ShapeDesc sphere = SphereShape();
    sphere.radius = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(ValidateShape(sphere));

    ShapeDesc capsule;
    capsule.type   = ShapeType::Capsule;
    capsule.radius = 0.5f;
    capsule.height = 1.f;
    EXPECT_TRUE(ValidateShape(capsule));
    capsule.height = -1.f;
    EXPECT_FALSE(ValidateShape(capsule));

    ShapeDesc height;
    height.type    = ShapeType::HeightField;
    height.cols    = 2;
    height.rows    = 2;
    height.samples = {0.f, 0.f, 0.f, 0.f};
    EXPECT_TRUE(ValidateShape(height));
    height.cols = 1;
    EXPECT_FALSE(ValidateShape(height));
    height       = {};
    height.type  = ShapeType::HeightField;
    height.cols  = 2;
    height.rows  = 2;
    height.upAxis = 3;
    EXPECT_FALSE(ValidateShape(height));
    height.upAxis = 1;
    height.samples = {0.f, 0.f, 0.f, std::numeric_limits<float>::infinity()};
    EXPECT_FALSE(ValidateShape(height));

    ShapeDesc mesh;
    mesh.type = ShapeType::TriangleMesh;
    EXPECT_FALSE(ValidateShape(mesh));
    mesh.mesh = Uuid::Create();
    EXPECT_TRUE(ValidateShape(mesh));

    ShapeDesc hull;
    hull.type   = ShapeType::ConvexHull;
    hull.points = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    EXPECT_TRUE(ValidateShape(hull));
    hull.points.pop_back();
    EXPECT_FALSE(ValidateShape(hull));

    ShapeDesc compound;
    compound.type = ShapeType::Compound;
    EXPECT_FALSE(ValidateShape(compound));
    compound.children = {BoxShape(), SphereShape()};
    EXPECT_TRUE(ValidateShape(compound));
    compound.children[1].radius = 0.f;
    EXPECT_FALSE(ValidateShape(compound));

    ShapeDesc invalidType;
    invalidType.type = static_cast<ShapeType>(static_cast<uint8_t>(ShapeType::END));
    EXPECT_FALSE(ValidateShape(invalidType));
    invalidType.type = static_cast<ShapeType>(std::numeric_limits<uint8_t>::max());
    EXPECT_FALSE(ValidateShape(invalidType));
}

TEST(PhysicsContractTest, ValidatesBodyTransformAndScalarLimits)
{
    PhysicsBodyDesc body;
    body.shape = BoxShape();
    EXPECT_TRUE(ValidateBodyDesc(body));

    body.mass = 0.f;
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.mass = 1.f;
    body.kind = BodyKind::Kinematic;
    EXPECT_TRUE(ValidateBodyDesc(body));
    body.kind = BodyKind::END;
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.kind = static_cast<BodyKind>(static_cast<uint8_t>(BodyKind::END) + 1);
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.kind = static_cast<BodyKind>(std::numeric_limits<uint8_t>::max());
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.kind = BodyKind::Dynamic;
    body.transform.scale.x = 0.f;
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.transform.scale.x = 1.f;
    body.transform.rotation = {0.f, 0.f, 0.f, 0.f};
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.transform.rotation = {1.f, 0.f, 0.f, 0.f};
    body.inertia.x = -1.f;
    EXPECT_FALSE(ValidateBodyDesc(body));
    body.inertia.x = 0.f;
    body.linearDamping.y = -1.f;
    EXPECT_FALSE(ValidateBodyDesc(body));
}

TEST(PhysicsContractTest, ValidatesConstraintAndCharacterContracts)
{
    ConstraintDesc constraint;
    EXPECT_FALSE(ValidateConstraintDesc(constraint));
    constraint.bodyA = ValidBodyId();
    EXPECT_TRUE(ValidateConstraintDesc(constraint));

    constraint.type     = ConstraintType::Distance;
    constraint.distance = -1.f;
    EXPECT_FALSE(ValidateConstraintDesc(constraint));
    constraint.distance = 0.f;
    EXPECT_TRUE(ValidateConstraintDesc(constraint));

    constraint.type  = ConstraintType::Hinge;
    constraint.axisA = {0.f, 0.f, 0.f};
    EXPECT_FALSE(ValidateConstraintDesc(constraint));
    constraint.axisA    = {0.f, 1.f, 0.f};
    constraint.axisB    = {0.f, 1.f, 0.f};
    constraint.linearX  = {.limited = true, .lower = 2.f, .upper = 1.f};
    EXPECT_FALSE(ValidateConstraintDesc(constraint));

    CharacterDesc character;
    EXPECT_TRUE(ValidateCharacterDesc(character));
    character.radius = 0.f;
    EXPECT_FALSE(ValidateCharacterDesc(character));
    character.radius     = 0.4f;
    character.height     = -1.f;
    EXPECT_FALSE(ValidateCharacterDesc(character));
    character.height     = 1.4f;
    character.stepHeight = -1.f;
    EXPECT_FALSE(ValidateCharacterDesc(character));
    character.stepHeight = 0.4f;
    character.slopeLimit = 91.f;
    EXPECT_FALSE(ValidateCharacterDesc(character));
    character.slopeLimit = 45.f;
    character.up         = {0.f, 0.f, 0.f};
    EXPECT_FALSE(ValidateCharacterDesc(character));
}
