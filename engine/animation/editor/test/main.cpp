#include "animation/editor/CharacterPreviewView.h"
#include "animation/editor/GraphProperties.h"
#include <animation/editor/AnimationAssetViews.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    auto *ctx = sky::SerializationContext::Get();
    sky::animation::editor::ReflectAnimationAssetViews(ctx);
    sky::animation::editor::RegisterGraphProperties();
    sky::animation::editor::RegisterCharacterPreviewViewTypes();
    return RUN_ALL_TESTS();
}
