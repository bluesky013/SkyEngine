#include "TestTypes.h"
#include <content/assets/ContentReflection.h>
#include <editor/core/preferences/EditorSettings.h>
#include <editor/core/property/ReflectionDemoTypes.h>
#include <editor/core/viewport/EditorCamera.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    auto *context = sky::SerializationContext::Get();
    sky::content::RegisterContentAssets(context);
    sky::editor::test::RegisterTestTypes();
    sky::editor::RegisterEditorSettings(context);
    sky::editor::ViewportControlSettings::Reflect();
    sky::editor::refldemo::RegisterTypes(context);
    return RUN_ALL_TESTS();
}
