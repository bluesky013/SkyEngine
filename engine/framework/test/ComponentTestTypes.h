#pragma once

//
// Created by blues on 2024/5/14.
//

#include <filesystem>
#include <framework/serialization/SerializationUtil.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>

using namespace sky;

struct TestComponentData {
    int   a;
    float b;
};

class TestComponent : public ComponentAdaptor<TestComponentData> {
public:
    TestComponent()           = default;
    ~TestComponent() override = default;

    COMPONENT_RUNTIME_INFO(TestComponent)

    static void Reflect(SerializationContext *context)
    {
        context->Register<TestComponentData>("TestComponentData").Member<&TestComponentData::a>("a").Member<&TestComponentData::b>("b");

        REGISTER_BEGIN(TestComponent, context)
        REGISTER_MEMBER(a, SetA, GetA) SET_REPLICATED() REGISTER_MEMBER(b, SetB, GetB);
    }

    void SetA(int a)
    {
        data.a = a;
    }
    int GetA() const
    {
        return data.a;
    }

    void SetB(float b)
    {
        data.b = b;
    }
    float GetB() const
    {
        return data.b;
    }
};

class LifecycleComponent : public ComponentBase {
public:
    COMPONENT_RUNTIME_INFO(LifecycleComponent)
    ~LifecycleComponent() override = default;

    static int AttachCount;
    static int DetachCount;

    static void Reflect(SerializationContext *context)
    {
        REGISTER_BEGIN(LifecycleComponent, context);
    }

    void OnAttachToWorld() override
    {
        ++AttachCount;
    }
    void OnDetachFromWorld() override
    {
        ++DetachCount;
    }
};

int LifecycleComponent::AttachCount = 0;
int LifecycleComponent::DetachCount = 0;

class ComponentRemovalGuard final : public ComponentBase {
public:
    COMPONENT_RUNTIME_INFO(ComponentRemovalGuard)
    Uuid protectedType;

    bool CanRemoveSibling(const Uuid &type, std::string &error) const override
    {
        if (type == protectedType) {
            error = "Component is required by a sibling";
            return false;
        }
        return true;
    }
};

static void ExpectTranslation(const Transform &transform, float x, float y, float z)
{
    EXPECT_NEAR(transform.translation.x, x, 1e-4f);
    EXPECT_NEAR(transform.translation.y, y, 1e-4f);
    EXPECT_NEAR(transform.translation.z, z, 1e-4f);
}

namespace {
    class ComponentMetadataEnvironment final : public testing::Environment {
    public:
        void SetUp() override
        {
            auto *context = SerializationContext::Get();
            TestComponent::Reflect(context);
            LifecycleComponent::Reflect(context);
            context->Register<ComponentRemovalGuard>("ComponentRemovalGuard");
            ComponentFactory::Get()->RegisterComponent<TestComponent>("Test");
            ComponentFactory::Get()->RegisterComponent<LifecycleComponent>("Test");
        }
    };
    const auto *componentMetadata = testing::AddGlobalTestEnvironment(new ComponentMetadataEnvironment());
} // namespace
class ComponentTest : public ::testing::Test {};
