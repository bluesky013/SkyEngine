#pragma once

//
// Created by blues on 2024/5/14.
//

#include <filesystem>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationUtil.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldStreaming.h>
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

struct SingleSourceAssetData {
    Uuid        mesh;
    int32_t     count = 0;
    std::string tag;
};

inline constexpr std::string_view kSingleSourceComponentName = "SingleSourceComponent";

class SingleSourceComponent final : public ComponentAdaptor<SingleSourceAssetData> {
public:
    COMPONENT_RUNTIME_INFO(SingleSourceComponent)

    void OnDataChanged(std::string_view fieldName) override
    {
        ++changeCount;
        lastChangedField = std::string(fieldName);
    }

    void SaveJson(JsonOutputArchive &archive) const override
    {
        ++saveJsonCount;
        ComponentAdaptor<SingleSourceAssetData>::SaveJson(archive);
    }

    void LoadJson(JsonInputArchive &archive) override
    {
        ++loadJsonCount;
        ComponentAdaptor<SingleSourceAssetData>::LoadJson(archive);
    }

    mutable uint32_t saveJsonCount = 0;
    uint32_t         loadJsonCount = 0;
    uint32_t         changeCount   = 0;
    std::string      lastChangedField;
};

class OptInTickComponent final : public ComponentBase {
public:
    COMPONENT_RUNTIME_INFO(OptInTickComponent)

    ComponentTickFlags GetTickFlags() const override
    {
        return ComponentTickFlags::All;
    }

    void Tick(float) override
    {
        ++tickCount;
    }

    void PostTick(float) override
    {
        ++postTickCount;
    }

    uint32_t tickCount     = 0;
    uint32_t postTickCount = 0;
};

class PassiveTickComponent final : public ComponentBase {
public:
    COMPONENT_RUNTIME_INFO(PassiveTickComponent)

    void Tick(float) override
    {
        ++tickCount;
    }

    void PostTick(float) override
    {
        ++postTickCount;
    }

    uint32_t tickCount     = 0;
    uint32_t postTickCount = 0;
};

class FailingAttachTickComponent final : public ComponentBase {
public:
    COMPONENT_RUNTIME_INFO(FailingAttachTickComponent)

    ComponentTickFlags GetTickFlags() const override
    {
        return ComponentTickFlags::All;
    }

    bool TryAttachToWorld(std::string &error) override
    {
        error = "forced attach failure";
        return false;
    }

    void Tick(float) override
    {
        ++tickCount;
    }

    uint32_t tickCount = 0;
};

static bool ValidateSingleSourceData(const void *value, std::string &error)
{
    const auto *data = static_cast<const SingleSourceAssetData *>(value);
    if (!data || data->count < 0) {
        error = "count must be non-negative";
        return false;
    }
    return true;
}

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
            context->Register<SingleSourceAssetData>("SingleSourceAssetData")
                .Member<&SingleSourceAssetData::mesh>("mesh")
                .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("Mesh")))
                .Member<&SingleSourceAssetData::count>("count")
                .Member<&SingleSourceAssetData::tag>("tag");
            context->Register<SingleSourceComponent>(kSingleSourceComponentName);
            context->Register<OptInTickComponent>("OptInTickComponent");
            context->Register<PassiveTickComponent>("PassiveTickComponent");
            context->Register<FailingAttachTickComponent>("FailingAttachTickComponent");
            ComponentFactory::Get()->RegisterComponent<TestComponent>("Test");
            ComponentFactory::Get()->RegisterComponent<LifecycleComponent>("Test");
            ComponentFactory::Get()->RegisterPersistentDataType<SingleSourceAssetData>(kSingleSourceComponentName, ValidateSingleSourceData);
            ComponentFactory::Get()->RegisterComponent<SingleSourceComponent>(ComponentFactory::ComponentRegistration{{}, nullptr, "Test"});
        }
    };
    const auto *componentMetadata = testing::AddGlobalTestEnvironment(new ComponentMetadataEnvironment());
} // namespace
class ComponentTest : public ::testing::Test {};
