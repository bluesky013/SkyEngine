//
// Created on 2026/12/13.
//

#include <content/assets/ContentReflection.h>
#include <editor/core/EditorCore.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <weather/assets/WeatherArchive.h>
#include <weather/editor/WeatherEditor.h>
#include <weather/world/WeatherVolumeComponent.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    auto *context = sky::SerializationContext::Get();
    sky::content::RegisterContentAssets(context);
    sky::weather::RegisterWeatherMetadata(context);
    sky::weather::WeatherVolumeComponent::Reflect(context);
    sky::weather::editor::RegisterWeatherEditorMetadata(context);
    return RUN_ALL_TESTS();
}
