#include "ReflectionTestEnvironment.h"

#include <core/type/TypeInfo.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <editor/widgets/ReflectedFormSlot.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::editor;

namespace {
    struct SlotObject {
        int value = 1;
    };

    const auto *slotMetadata = sky::editor::test::AddReflectionEnvironment([] {
        SerializationContext::Get()->Register<SlotObject>("ReflectedFormSlotTestObject").Member<&SlotObject::value>("value");
    });
} // namespace

TEST(ReflectedFormSlotTest, DetachesOwnedFormBeforeHostOrSlotTeardown)
{
    SlotObject       object;
    const auto      *type    = GetTypeNode(TypeInfo<SlotObject>::RegisteredId());
    ASSERT_NE(type, nullptr);
    CommandService   commands;
    ReflectedFormSlot slot;

    auto view = slot.CreateView(nullptr, "Slot", commands, PropertyObject{&object, type}, [] {});
    ASSERT_NE(view, nullptr);
    ASSERT_NE(slot.ActiveForm(), nullptr);

    view.reset();
    EXPECT_EQ(slot.ActiveForm(), nullptr);

    auto second = slot.CreateView(nullptr, "Slot", commands, PropertyObject{&object, type}, [] {});
    ASSERT_NE(second, nullptr);
    ASSERT_NE(slot.ActiveForm(), nullptr);
    slot.Detach();
    EXPECT_EQ(slot.ActiveForm(), nullptr);
    EXPECT_TRUE(second->GetChildren().empty());

    std::unique_ptr<sky::ui::UIElement> surviving;
    {
        ReflectedFormSlot scoped;
        surviving = scoped.CreateView(nullptr, "Slot", commands, PropertyObject{&object, type}, [] {});
        ASSERT_NE(surviving, nullptr);
        ASSERT_NE(scoped.ActiveForm(), nullptr);
    }
    EXPECT_TRUE(surviving->GetChildren().empty());
    EXPECT_FALSE(surviving->WantsPointerCapture());
    surviving.reset();
}
