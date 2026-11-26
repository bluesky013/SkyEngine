#include "animation/editor/CharacterPreviewView.h"
#include "animation/editor/GraphProperties.h"
#include <animation/editor/ClipAssetViews.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::content::editor::ReflectContentAssetViews(sky::SerializationContext::Get());
    sky::animation::editor::RegisterGraphProperties();
    sky::animation::editor::RegisterCharacterPreviewViewTypes();
    return RUN_ALL_TESTS();
}
