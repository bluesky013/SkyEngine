//
// Created on 2026/09/21.
//

#include "TestTypes.h"
#include <editor/core/document/SceneDocument.h>
#if defined(SKY_TEST_CONTENT_EDITOR)
    #include <content/assets/ContentReflection.h>
    #include <content/editor/WorldEditorUi.h>
    #include <editor/widgets/IWorldEditorUi.h>
    #include <framework/interface/Interface.h>
#endif
#include <editor/core/preferences/EditorSettings.h>
#include <editor/core/property/ReflectionDemoTypes.h>
#include <editor/core/viewport/EditorCamera.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    sky::SerializationContext::Get();
    sky::editor::test::RegisterTestTypes();
    sky::editor::RegisterEditorSettings(sky::SerializationContext::Get());
    sky::editor::ViewportControlSettings::Reflect();
    sky::editor::SceneStructureSettings::Reflect();
    sky::editor::refldemo::RegisterTypes(sky::SerializationContext::Get());
#if defined(SKY_TEST_CONTENT_EDITOR)
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    auto worldUi = sky::editor::CreateWorldEditorUi();
    sky::Interface<sky::editor::IWorldEditorUi>::Get()->Register(*worldUi);
#endif
    const int result = RUN_ALL_TESTS();
#if defined(SKY_TEST_CONTENT_EDITOR)
    sky::Interface<sky::editor::IWorldEditorUi>::Get()->UnRegister();
#endif
    return result;
}
