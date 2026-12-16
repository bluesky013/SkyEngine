//
// Created on 2026/10/30.
//

#include <core/environment/Environment.h>
#include <editor/core/EditorCore.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>
#include <navigation/NaviMeshAsset.h>
#include <navigation/NaviMeshSource.h>
#include <navigation/NavigationComponentData.h>
#include <recast/NavigationSubSystemConfig.h>
#include <recast/editor/NavigationToolsPanel.h>

#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    sky::Environment::Get();
    auto *ctx = sky::SerializationContext::Get();
    sky::ai::NaviMeshData::Reflect(ctx);
    sky::ai::NaviMeshSourceData::Reflect(ctx);
    sky::ai::NavigationSubSystemConfig::Reflect(ctx);
    sky::ai::RegisterNavigationSharedMeta(ctx);
    sky::ai::RegisterNavigationEditorMetadata(ctx);
    sky::AssetManager::Get()->RegisterAssetHandler<sky::ai::NaviMesh>();
    sky::editor::EditorCore::Init();

    const int result = RUN_ALL_TESTS();
    sky::editor::EditorCore::Shutdown();
    sky::Environment::Destroy();
    return result;
}
