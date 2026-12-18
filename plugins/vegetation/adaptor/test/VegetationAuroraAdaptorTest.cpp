//
// Created on 2026/12/15.
//

#include <vegetation/adaptor/VegetationAuroraAdaptor.h>

#include <gtest/gtest.h>

using namespace sky;
using namespace sky::vegetation;

TEST(VegetationAuroraAdaptorTest, BatchesInstancesPerSpeciesAndEmitsInstancedCommands)
{
    AuroraVegetationRenderAdaptor adaptor;
    VegetationSpeciesRenderBinding oak;
    oak.mesh            = {{Uuid::Create(), 1, 1, 1}, 1};
    oak.material        = {{Uuid::Create(), 1, 1, 1}, 1};
    oak.maxDrawDistance = 400.f;
    VegetationSpeciesRenderBinding bush;
    bush.mesh            = {{Uuid::Create(), 1, 1, 1}, 1};
    bush.material        = {{Uuid::Create(), 1, 1, 1}, 1};
    bush.maxDrawDistance = 120.f;
    adaptor.RegisterSpeciesBinding(0, oak);
    adaptor.RegisterSpeciesBinding(1, bush);

    VegetationRenderCell cell;
    cell.cellX = 2;
    cell.cellY = -1;
    for (int i = 0; i < 5; ++i) {
        VegetationInstance inst;
        inst.position     = {static_cast<float>(i) * 3.f, 0.f, 1.f};
        inst.speciesIndex = (i < 3) ? 0u : 1u;
        inst.scale        = 1.2f;
        inst.rotation     = 30.f * static_cast<float>(i);
        cell.instances.push_back(inst);
    }
    adaptor.OnCellLoaded(cell);

    aurora::FramePacket   packet;
    const aurora::SceneId scene{1, 1};
    const uint32_t        ops = adaptor.Flush(packet, scene);
    EXPECT_EQ(ops, 2u);
    EXPECT_EQ(adaptor.GetActiveBatchCount(), 2u);
    EXPECT_EQ(adaptor.GetActiveInstanceCount(), 5u);

    uint32_t creates = 0, totalTransforms = 0;
    for (const auto &cmd : packet.commands) {
        if (const auto *create = std::get_if<aurora::CreateRenderEntity>(&cmd)) {
            EXPECT_TRUE(aurora::IsValidCreateRenderEntity(*create));
            ASSERT_TRUE(create->instances != nullptr);
            totalTransforms += static_cast<uint32_t>(create->instances->transforms.size());
            ++creates;
        }
    }
    EXPECT_EQ(creates, 2u);
    EXPECT_EQ(totalTransforms, 5u);

    // Reload cell with only species 0 -> species 0 updates in-place, species 1 is destroyed.
    cell.instances.resize(2);
    adaptor.OnCellLoaded(cell);
    packet.commands.clear();
    const uint32_t reloadOps = adaptor.Flush(packet, scene);
    EXPECT_EQ(reloadOps, 2u);
    EXPECT_EQ(adaptor.GetActiveBatchCount(), 1u);
    EXPECT_EQ(adaptor.GetActiveInstanceCount(), 2u);

    uint32_t updates = 0, destroys = 0;
    for (const auto &cmd : packet.commands) {
        if (std::holds_alternative<aurora::SetRenderInstances>(cmd))
            ++updates;
        else if (std::holds_alternative<aurora::DestroyRenderEntity>(cmd))
            ++destroys;
    }
    EXPECT_EQ(updates, 1u);
    EXPECT_EQ(destroys, 1u);

    // Unload cell -> remaining species entity destroyed.
    adaptor.OnCellUnloaded(2, -1);
    packet.commands.clear();
    EXPECT_EQ(adaptor.Flush(packet, scene), 1u);
    EXPECT_EQ(adaptor.GetActiveBatchCount(), 0u);
    EXPECT_EQ(adaptor.GetActiveInstanceCount(), 0u);
}
