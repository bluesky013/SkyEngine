//
// Created on 2026/12/13.
//

#include <network/editor/NetworkDiagnosticsModel.h>

#include <framework/serialization/SerializationContext.h>

#include <gtest/gtest.h>

int main(int argc, char *argv[])
{
    sky::net::editor::RegisterNetworkEditorMeta(sky::SerializationContext::Get());
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
