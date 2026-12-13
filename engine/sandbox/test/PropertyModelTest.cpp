//
// Created on 2026/09/21.
//

#include "ReflectionTestEnvironment.h"
#include "TestTypes.h"
#include <core/type/TypeInfo.h>
#include <editor/core/property/PropertyModel.h>
#include <editor/core/property/PropertyValidation.h>
#include <framework/serialization/Any.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>

namespace sky::editor {
    namespace {

        const TypeNode *GetTestType()
        {
            return GetTypeNode(TypeInfo<test::TestObject>::RegisteredId());
        }

        const PropertyDescriptor *Find(const PropertyModel &model, const std::string &name)
        {
            for (const auto &descriptor : model.GetDescriptors()) {
                if (descriptor.GetName() == name) {
                    return &descriptor;
                }
            }
            return nullptr;
        }

        EditorControl ResolveNumericControl(std::initializer_list<std::pair<CommonPropertyKey, Any>> properties)
        {
            auto member = GetTestType()->members.at("value");
            member.properties.clear();
            for (const auto &[key, value] : properties) {
                member.properties.emplace(static_cast<uint32_t>(key), value);
            }
            test::TestObject object;
            return PropertyEditorRegistry{}.Resolve(PropertyDescriptor(&object, &member, "value", {}));
        }

        void ExpectParsedFloat(const EditorControl &control, const char *text, float expected)
        {
            bool       ok = false;
            const Any  input(0.f);
            const auto parsed = ParseValueText(input.Info(), control, text, ok);
            ASSERT_TRUE(ok) << text;
            ASSERT_NE(parsed.GetAsConst<float>(), nullptr);
            EXPECT_FLOAT_EQ(*parsed.GetAsConst<float>(), expected);
        }

    } // namespace

    TEST(PropertyModelTest, ReadWriteAndUndo)
    {
        const TypeNode *type = GetTestType();
        ASSERT_NE(type, nullptr);

        test::TestObject object;
        object.value = 1.f;

        PropertyModel             model(&object, type);
        const PropertyDescriptor *value = Find(model, "value");
        ASSERT_NE(value, nullptr);

        const Any initial = value->GetValue();
        ASSERT_NE(initial.GetAsConst<float>(), nullptr);
        EXPECT_FLOAT_EQ(*initial.GetAsConst<float>(), 1.f);

        CommandService commands;
        ASSERT_TRUE(model.Edit(*value, Any(2.f), commands));
        EXPECT_FLOAT_EQ(object.value, 2.f);

        EXPECT_TRUE(commands.Undo());
        EXPECT_FLOAT_EQ(object.value, 1.f);

        EXPECT_TRUE(commands.Redo());
        EXPECT_FLOAT_EQ(object.value, 2.f);
    }

    TEST(PropertyModelTest, SequenceAddRemoveAndUndo)
    {
        const TypeNode *type = GetTestType();
        ASSERT_NE(type, nullptr);

        test::TestObject          object;
        PropertyModel             model(&object, type);
        const PropertyDescriptor *items = Find(model, "items");
        ASSERT_NE(items, nullptr);

        ASSERT_TRUE(items->IsSequence());
        EXPECT_EQ(items->GetSequenceCount(), 0u);

        CommandService commands;
        commands.Execute(items->MakeAddSequenceElementCommand());
        EXPECT_EQ(object.items.size(), 1u);

        commands.Execute(items->MakeAddSequenceElementCommand());
        EXPECT_EQ(object.items.size(), 2u);
        EXPECT_EQ(items->GetSequenceCount(), 2u);

        std::vector<PropertyDescriptor> elements;
        items->BuildSequenceChildren(elements);
        ASSERT_EQ(elements.size(), 2u);
        EXPECT_TRUE(elements.front().IsSequenceElement());
        EXPECT_FALSE(elements.front().IsSequence());
        ASSERT_NE(elements.front().GetType(), nullptr);
        EXPECT_EQ(elements.front().GetType()->registeredId, TypeInfo<float>::RegisteredId());
        EXPECT_NE(elements.front().GetValue().GetAsConst<float>(), nullptr);
        EXPECT_EQ(elements.front().MakeAddSequenceElementCommand(), nullptr);

        EXPECT_TRUE(commands.Undo());
        EXPECT_EQ(object.items.size(), 1u);
        EXPECT_TRUE(commands.Undo());
        EXPECT_EQ(object.items.size(), 0u);

        EXPECT_TRUE(commands.Redo());
        EXPECT_EQ(object.items.size(), 1u);
    }

    TEST(PropertyModelTest, InvalidDescriptorIsSafe)
    {
        PropertyDescriptor descriptor;
        EXPECT_FALSE(descriptor.IsValid());
        EXPECT_FALSE(descriptor.CanEdit());
        EXPECT_FALSE(static_cast<bool>(descriptor.GetValue()));
        EXPECT_EQ(descriptor.MakeEditCommand(Any(1.f)), nullptr);
    }

    TEST(PropertyValidationTest, ScientificSmallValuesRemainVisibleAndRoundTripThroughEditing)
    {
        test::TestObject object;
        PropertyModel    model(&object, GetTestType());
        const auto      *value = Find(model, "value");
        ASSERT_NE(value, nullptr);
        EditorControl control;
        control.kind       = PropertyEditorKind::Float;
        control.editorHint = "scientific";
        CommandService commands;
        for (const float original : {1e-9f, 1e-5f, -1e-9f, std::nextafter(1.f, 2.f)}) {
            object.value    = original;
            const auto text = FormatPropertyValue(*value, control);
            EXPECT_NE(text.find('e'), std::string::npos);
            EXPECT_NE(text, "0.000");
            EXPECT_TRUE(IsInputCharAllowed(control.kind, 'e'));
            bool       ok     = false;
            const auto parsed = ParseValueText(value->GetType(), control, text, ok);
            ASSERT_TRUE(ok);
            ASSERT_NE(parsed.GetAsConst<float>(), nullptr);
            EXPECT_EQ(*parsed.GetAsConst<float>(), original);
            ASSERT_TRUE(model.Edit(*value, parsed, commands));
            EXPECT_EQ(object.value, original);
        }
    }

    TEST(PropertyValidationTest, OrdinaryFormattingAndRangePrecisionStayUnchanged)
    {
        test::TestObject object;
        object.value = 12.34567f;
        PropertyModel model(&object, GetTestType());
        const auto   *value = Find(model, "value");
        ASSERT_NE(value, nullptr);
        EditorControl control;
        control.kind = PropertyEditorKind::Float;
        EXPECT_EQ(FormatPropertyValue(*value, control), "12.346");
        control.rangeStep = 0.01;
        EXPECT_EQ(FormatPropertyValue(*value, control), "12.35");
        control.editorHint = "unrecognized";
        EXPECT_EQ(FormatPropertyValue(*value, control), "12.35");
    }

    TEST(PropertyValidationTest, MinimumOnlyKeepsValuesAboveOneAndDoesNotCreateSlider)
    {
        const auto control = ResolveNumericControl({{CommonPropertyKey::RANGE_MIN, Any(2.f)}});
        EXPECT_TRUE(control.hasRangeMin);
        EXPECT_FALSE(control.hasRangeMax);
        EXPECT_FALSE(control.HasSliderRange());
        ExpectParsedFloat(control, "2.5", 2.5f);
        ExpectParsedFloat(control, "1000", 1000.f);
        ExpectParsedFloat(control, "-4", 2.f);
        const Any  original(2.5f);
        const auto constrained = ConstrainValue(original.Info(), control, original);
        ASSERT_NE(constrained.GetAsConst<float>(), nullptr);
        EXPECT_FLOAT_EQ(*constrained.GetAsConst<float>(), 2.5f);
    }

    TEST(PropertyValidationTest, MaximumOnlyKeepsNegativeValuesWithoutAnImplicitMinimum)
    {
        const auto control = ResolveNumericControl({{CommonPropertyKey::RANGE_MAX, Any(-2.f)}});
        EXPECT_FALSE(control.hasRangeMin);
        EXPECT_TRUE(control.hasRangeMax);
        EXPECT_FALSE(control.HasSliderRange());
        ExpectParsedFloat(control, "-2.5", -2.5f);
        ExpectParsedFloat(control, "-1000", -1000.f);
        ExpectParsedFloat(control, "4", -2.f);
    }

    TEST(PropertyValidationTest, StepOnlyQuantizesAroundZeroWithoutInventingBounds)
    {
        const auto control = ResolveNumericControl({{CommonPropertyKey::RANGE_STEP, Any(0.25f)}});
        EXPECT_FALSE(control.hasRangeMin);
        EXPECT_FALSE(control.hasRangeMax);
        EXPECT_FALSE(control.HasSliderRange());
        ExpectParsedFloat(control, "2.6", 2.5f);
        ExpectParsedFloat(control, "-2.6", -2.5f);
    }

    TEST(PropertyValidationTest, StepUsesDeclaredMinimumAndPreservesTwoSidedClamping)
    {
        const auto minimum = ResolveNumericControl({{CommonPropertyKey::RANGE_MIN, Any(2.1)}, {CommonPropertyKey::RANGE_STEP, Any(0.5)}});
        ExpectParsedFloat(minimum, "2.4", 2.6f);
        ExpectParsedFloat(minimum, "-1", 2.1f);
        const auto maximum = ResolveNumericControl({{CommonPropertyKey::RANGE_MAX, Any(-2.1)}, {CommonPropertyKey::RANGE_STEP, Any(0.5)}});
        ExpectParsedFloat(maximum, "-2.2", -2.1f);
        ExpectParsedFloat(maximum, "-2.8", -3.f);
        const auto bounded = ResolveNumericControl(
            {{CommonPropertyKey::RANGE_MIN, Any(-1.)}, {CommonPropertyKey::RANGE_MAX, Any(1.)}, {CommonPropertyKey::RANGE_STEP, Any(0.3)}});
        EXPECT_TRUE(bounded.HasSliderRange());
        ExpectParsedFloat(bounded, "0.9", 0.8f);
        ExpectParsedFloat(bounded, "2", 1.f);
        ExpectParsedFloat(bounded, "-2", -1.f);
    }

    TEST(PropertyValidationTest, InvalidNumericMetadataRejectsEdits)
    {
        const auto invalidMin   = ResolveNumericControl({{CommonPropertyKey::RANGE_MIN, Any(std::string("invalid"))}});
        const auto inverted     = ResolveNumericControl({{CommonPropertyKey::RANGE_MIN, Any(3.)}, {CommonPropertyKey::RANGE_MAX, Any(2.)}});
        const auto nonfiniteMin = ResolveNumericControl({{CommonPropertyKey::RANGE_MIN, Any(std::numeric_limits<double>::quiet_NaN())}});
        const auto nonfiniteMax = ResolveNumericControl({{CommonPropertyKey::RANGE_MAX, Any(std::numeric_limits<double>::infinity())}});
        const auto negativeStep = ResolveNumericControl({{CommonPropertyKey::RANGE_STEP, Any(-0.25)}});
        const auto invalidStep  = ResolveNumericControl({{CommonPropertyKey::RANGE_STEP, Any(std::string("invalid"))}});
        const Any  original(2.5f);
        for (const auto &control : {invalidMin, inverted, nonfiniteMin, nonfiniteMax, negativeStep, invalidStep}) {
            EXPECT_FALSE(control.HasSliderRange());
            bool ok = true;
            EXPECT_FALSE(ParseValueText(original.Info(), control, "2.5", ok));
            EXPECT_FALSE(ok);
            EXPECT_FALSE(ConstrainValue(original.Info(), control, original));
        }
        EXPECT_FLOAT_EQ(*original.GetAsConst<float>(), 2.5f);
        const auto fixed = ResolveNumericControl({{CommonPropertyKey::RANGE_MIN, Any(2.)}, {CommonPropertyKey::RANGE_MAX, Any(2.)}});
        EXPECT_FALSE(fixed.HasSliderRange());
        ExpectParsedFloat(fixed, "3", 2.f);
    }

    TEST(PropertyValidationTest, UnboundedNumbersRejectNonfiniteAndDestinationOverflow)
    {
        const auto control = ResolveNumericControl({});
        const Any  floatValue(0.f);
        for (const auto *text : {"nan", "inf", "-inf", "1e309", "1e39", "-1e39"}) {
            bool ok = true;
            EXPECT_FALSE(ParseValueText(floatValue.Info(), control, text, ok)) << text;
            EXPECT_FALSE(ok);
        }
        const Any nonfinite(std::numeric_limits<float>::infinity());
        EXPECT_FALSE(ConstrainValue(nonfinite.Info(), control, nonfinite));
        EditorControl integer;
        integer.kind                                   = PropertyEditorKind::Integer;
        const std::pair<Any, const char *> overflows[] = {{Any(int8_t{}), "128"},
                                                          {Any(uint8_t{}), "256"},
                                                          {Any(uint32_t{}), "-1"},
                                                          {Any(int32_t{}), "2147483648"},
                                                          {Any(int64_t{}), "9223372036854775808"},
                                                          {Any(uint64_t{}), "18446744073709551616"}};
        for (const auto &[value, text] : overflows) {
            bool ok = true;
            EXPECT_FALSE(ParseValueText(value.Info(), integer, text, ok)) << text;
            EXPECT_FALSE(ok);
        }
    }

    namespace {
        enum class SignedPropEnum : int8_t {
            MINUS_TWO = -2,
            ZERO      = 0,
            PLUS_FOUR = 4
        };

        struct SmallIntAndSignedEnumHolder {
            SignedPropEnum mode  = SignedPropEnum::MINUS_TWO;
            int8_t         tiny  = -12;
            uint16_t       small = 512;
        };

        const auto *propertyModelExtraEnv = test::AddReflectionEnvironment([] {
            auto *context = SerializationContext::Get();
            context->Register<SignedPropEnum>("SignedPropEnum")
                .Enum(SignedPropEnum::MINUS_TWO, "MinusTwo")
                .Enum(SignedPropEnum::ZERO, "Zero")
                .Enum(SignedPropEnum::PLUS_FOUR, "PlusFour");
            context->Register<SmallIntAndSignedEnumHolder>("SmallIntAndSignedEnumHolder")
                .Member<&SmallIntAndSignedEnumHolder::mode>("mode")
                .Member<&SmallIntAndSignedEnumHolder::tiny>("tiny")
                .Member<&SmallIntAndSignedEnumHolder::small>("small");
        });
    } // namespace

    TEST(PropertyValidationTest, SignedEnumAndSmallIntegersFormatAndParse)
    {
        SmallIntAndSignedEnumHolder holder;
        const TypeNode             *node = GetTypeNode(TypeInfo<SmallIntAndSignedEnumHolder>::RegisteredId());
        ASSERT_NE(node, nullptr);

        PropertyModel          model(&holder, node);
        PropertyEditorRegistry registry;

        const PropertyDescriptor *modeDesc  = Find(model, "mode");
        const PropertyDescriptor *tinyDesc  = Find(model, "tiny");
        const PropertyDescriptor *smallDesc = Find(model, "small");
        ASSERT_NE(modeDesc, nullptr);
        ASSERT_NE(tinyDesc, nullptr);
        ASSERT_NE(smallDesc, nullptr);

        const EditorControl modeCtrl  = registry.Resolve(*modeDesc);
        const EditorControl tinyCtrl  = registry.Resolve(*tinyDesc);
        const EditorControl smallCtrl = registry.Resolve(*smallDesc);

        EXPECT_EQ(FormatPropertyValue(*modeDesc, modeCtrl), "MinusTwo");
        EXPECT_EQ(FormatPropertyValue(*tinyDesc, tinyCtrl), "-12");
        EXPECT_EQ(FormatPropertyValue(*smallDesc, smallCtrl), "512");

        bool ok = false;
        const Any parsed = ParseValueText(modeDesc->GetType(), modeCtrl, "-2", ok);
        ASSERT_TRUE(ok);
        ASSERT_NE(parsed.GetAsConst<SignedPropEnum>(), nullptr);
        EXPECT_EQ(*parsed.GetAsConst<SignedPropEnum>(), SignedPropEnum::MINUS_TWO);

        const Any parsedByName = ParseValueText(modeDesc->GetType(), modeCtrl, "PlusFour", ok);
        ASSERT_TRUE(ok);
        ASSERT_NE(parsedByName.GetAsConst<SignedPropEnum>(), nullptr);
        EXPECT_EQ(*parsedByName.GetAsConst<SignedPropEnum>(), SignedPropEnum::PLUS_FOUR);

        // ConstrainValue must not misinterpret enum Any as a float.
        const Any enumAny(SignedPropEnum::MINUS_TWO);
        const Any constrained = ConstrainValue(modeDesc->GetType(), modeCtrl, enumAny);
        ASSERT_NE(constrained.GetAsConst<SignedPropEnum>(), nullptr);
        EXPECT_EQ(*constrained.GetAsConst<SignedPropEnum>(), SignedPropEnum::MINUS_TWO);
    }

} // namespace sky::editor
