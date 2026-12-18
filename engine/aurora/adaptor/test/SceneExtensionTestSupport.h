#pragma once

#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <core/file/FileSystem.h>
#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <vector>

namespace sky::aurora::test {

    // Drains the process-wide retirement queue before and after a test so failures cannot leak state.
    class SceneExtensionRetirementScope {
    public:
        SceneExtensionRetirementScope()
        {
            SceneExtensionRetirementQueue::Get()->Drain(pending);
            pending.clear();
        }
        ~SceneExtensionRetirementScope()
        {
            pending.clear();
            SceneExtensionRetirementQueue::Get()->Drain(pending);
        }
        SceneExtensionRetirementScope(const SceneExtensionRetirementScope &)            = delete;
        SceneExtensionRetirementScope &operator=(const SceneExtensionRetirementScope &) = delete;

    private:
        std::vector<SceneExtensionRetirement> pending;
    };

    template <typename Source>
    void ExpectSceneExtensionRetirementContract(Source &source, uint32_t featureIndex, uint64_t hostEpoch, uint64_t deviceEpoch)
    {
        SceneExtensionRetirementScope scope;

        SceneExtensionSourceContext context{};
        context.scene                = {BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
        context.hostEpoch            = hostEpoch;
        context.renderer.deviceEpoch = deviceEpoch;
        context.shaders.sources      = std::make_shared<ShaderFileSystem>();
        const std::array<uint32_t, 1> retiring{featureIndex};
        context.retiringExtensions = retiring;

        FramePacket deferred;
        ASSERT_FALSE(source.Append(deferred, context));
        EXPECT_TRUE(deferred.featureCommands.empty());

        context.retiringExtensions = {};
        FramePacket registered;
        ASSERT_FALSE(source.Append(registered, context));
        EXPECT_EQ(registered.featureCommands.size(), 1u);

        source.RequestRetire();
        source.RequestRetire();
        std::vector<SceneExtensionRetirement> retired;
        SceneExtensionRetirementQueue::Get()->Drain(retired);
        ASSERT_EQ(retired.size(), 1u);
        EXPECT_EQ(retired.front().hostEpoch, hostEpoch);
        EXPECT_EQ(retired.front().deviceEpoch, deviceEpoch);
    }

    template <typename Source>
    void ExpectProductsModeWithoutSourceBundle(Source &source)
    {
        SceneExtensionSourceContext context{};
        context.scene                = {BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
        context.hostEpoch            = 1;
        context.renderer.deviceEpoch = 1;
        context.shaders.mode         = ShaderResourceMode::PRODUCTS;

        FramePacket missing;
        EXPECT_TRUE(source.Append(missing, context));

        context.shaders.products = new NativeFileSystem(".");
        FramePacket ready;
        ASSERT_FALSE(source.Append(ready, context));
        EXPECT_EQ(ready.featureCommands.size(), 1u);
    }

} // namespace sky::aurora::test
