#include "RendererRuntime.h"
#include "graph/FrameFeatureRegistry.h"

#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

using namespace sky;
using namespace sky::aurora;

static_assert(!std::is_aggregate_v<FramePersistentImage>);
static_assert(!std::is_constructible_v<FramePersistentImage, ImagePtr, std::shared_ptr<const FrameResourceTracking>, FrameContextIdentity>);

namespace {
    struct CpuCompletionQueueProbe {
        size_t PollEvents(std::span<CpuCoordinatorEvent> destination)
        {
            ++polls;
            if (destination.empty() || events.empty())
                return 0;
            destination[0] = std::move(events.front());
            events.pop_front();
            return 1;
        }
        std::deque<CpuCoordinatorEvent> events;
        size_t                          polls = 0;
    };

    struct RendererCompletionSinkProbe {
        void Push(RendererEvent event)
        {
            events.push_back(std::move(event));
        }
        std::deque<RendererEvent> events;
        bool                      failed = false;
    };
} // namespace

TEST(RendererRuntimeEvents, SuccessfulCpuCompletionsCannotHideStoppedFailure)
{
    CpuCompletionQueueProbe cpu;
    for (const auto sequence : {1U, 2U}) {
        CpuPacketCompleted completed;
        completed.application.sequence = sequence;
        completed.preparationAttempted = true;
        ASSERT_TRUE(completed.preparation.Succeeded());
        cpu.events.push_back(std::move(completed));
    }
    cpu.events.push_back(CpuCoordinatorStopped{RendererError{RendererErrorCode::DEVICE_LOST, "injected terminal failure"}});
    RendererCompletionSinkProbe sink;
    sky::aurora::detail::DrainRuntimeCompletions(cpu, sink);
    ASSERT_EQ(sink.events.size(), 2U);
    ASSERT_TRUE(std::holds_alternative<RendererFailure>(sink.events[0]));
    const auto &failure = std::get<RendererFailure>(sink.events[0]);
    EXPECT_EQ(failure.packetSequence, 0U);
    EXPECT_EQ(failure.error.code, RendererErrorCode::DEVICE_LOST);
    EXPECT_EQ(failure.error.message, "injected terminal failure");
    EXPECT_TRUE(std::holds_alternative<RendererStopped>(sink.events[1]));
    EXPECT_TRUE(sink.failed);
    EXPECT_EQ(cpu.polls, 3U);
    EXPECT_TRUE(cpu.events.empty());
}

TEST(RendererRuntimeEvents, PacketFailureKeepsItsPriorityAndLaterStoppedRemainsDeliverable)
{
    CpuCompletionQueueProbe cpu;
    CpuPacketCompleted      completed;
    completed.application.sequence = 7;
    completed.application.error    = RendererError{RendererErrorCode::INVALID_PACKET, "packet failure"};
    completed.executionError       = RendererError{RendererErrorCode::DEVICE_LOST, "later failure"};
    cpu.events.push_back(std::move(completed));
    cpu.events.push_back(CpuCoordinatorStopped{});
    RendererCompletionSinkProbe sink;
    sky::aurora::detail::DrainRuntimeCompletions(cpu, sink);
    ASSERT_EQ(sink.events.size(), 1U);
    ASSERT_TRUE(std::holds_alternative<RendererFailure>(sink.events[0]));
    EXPECT_EQ(std::get<RendererFailure>(sink.events[0]).packetSequence, 7U);
    EXPECT_EQ(std::get<RendererFailure>(sink.events[0]).error.code, RendererErrorCode::INVALID_PACKET);
    EXPECT_FALSE(sink.failed);
    sink.events.clear();
    sky::aurora::detail::DrainRuntimeCompletions(cpu, sink);
    ASSERT_EQ(sink.events.size(), 1U);
    EXPECT_TRUE(std::holds_alternative<RendererStopped>(sink.events[0]));
    EXPECT_TRUE(cpu.events.empty());
}

TEST(RendererRuntimeEvents, EmptyCpuQueueDoesNotInventAPublicEvent)
{
    CpuCompletionQueueProbe     cpu;
    RendererCompletionSinkProbe sink;
    sky::aurora::detail::DrainRuntimeCompletions(cpu, sink);
    EXPECT_TRUE(sink.events.empty());
    EXPECT_FALSE(sink.failed);
    EXPECT_EQ(cpu.polls, 1U);
}

TEST(RendererRuntimeEvents, RealStoppedCoordinatorDrainsSuccessResultsBeforePublishingStopped)
{
    CpuRenderCoordinator cpu;
    ASSERT_FALSE(cpu.Init({2, 3}));
    for (const auto sequence : {1U, 2U}) {
        auto packet      = std::make_unique<FramePacket>();
        packet->sequence = sequence;
        ASSERT_EQ(cpu.TrySubmit(packet).status, PacketSubmitStatus::ACCEPTED);
    }
    cpu.RequestShutdown();
    cpu.Join();
    ASSERT_EQ(cpu.GetState(), CpuCoordinatorState::STOPPED);
    RendererCompletionSinkProbe sink;
    sky::aurora::detail::DrainRuntimeCompletions(cpu, sink);
    ASSERT_EQ(sink.events.size(), 1U);
    EXPECT_TRUE(std::holds_alternative<RendererStopped>(sink.events[0]));
    EXPECT_FALSE(sink.failed);
    std::array<CpuCoordinatorEvent, 1> remaining;
    EXPECT_EQ(cpu.PollEvents(remaining), 0U);
}

TEST(RendererConfiguration, UnknownBackendsAreRejectedBeforeBackendAcquisition)
{
    auto *originalDevice = Instance::Get()->GetDevice();
    auto  provider       = CreateRendererProvider();
    for (const auto value : {-1, 255, INT32_MAX}) {
        RendererInitInfo info;
        info.backend  = static_cast<API>(value);
        auto provided = provider->Create(info);
        ASSERT_TRUE(std::holds_alternative<RendererError>(provided));
        EXPECT_EQ(std::get<RendererError>(provided).code, RendererErrorCode::INVALID_ARGUMENT);
        EXPECT_EQ(Instance::Get()->GetDevice(), originalDevice);
    }
}

TEST(FrameFeatureRegistryHardening, ReclaimsRetiredEntriesPastCapacityAndGuardsCrossTableGenerations)
{
    class DummyFeature final : public IFrameGraphFeature {
    public:
        explicit DummyFeature(Name n, bool scene = false) : name(n), scene(scene)
        {
        }
        Name GetName() const override
        {
            return name;
        }
        bool SupportsSceneExtensions() const override
        {
            return scene;
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }

    private:
        Name name;
        bool scene = false;
    };
    class DummyExtension final : public ISceneRenderExtension {
    public:
        explicit DummyExtension(Name n) : name(n)
        {
        }
        Name GetName() const override
        {
            return name;
        }
        uint32_t GetOrder() const override
        {
            return 1;
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &) const override
        {
            return {};
        }
        FrameOperationResult Build(FrameGraphBuildContext &, const SceneRenderStageContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }

    private:
        Name name;
    };

    FrameFeatureRegistry registry;
    // Register, retire, and collect more than 1024 distinct indices without exhausting capacity.
    for (uint32_t i = 1; i <= 1040; ++i) {
        auto        feat = std::make_shared<DummyFeature>(Name(("feat." + std::to_string(i)).c_str()));
        FramePacket reg;
        reg.featureCommands.push_back(RegisterRenderFeature{{i, 1}, feat->GetName(), feat});
        ASSERT_FALSE(registry.Validate(reg)) << i;
        registry.Apply(reg);
        FramePacket ret;
        ret.featureCommands.push_back(RetireRenderFeature{{i, 1}});
        ASSERT_FALSE(registry.Validate(ret)) << i;
        registry.Apply(ret);
        const auto retired = registry.CollectRetired();
        ASSERT_EQ(retired.size(), 1u);
    }

    // Retiring a feature at (index=5000, gen=10) must reject a scene extension reusing (5000, <=10) and accept (5000, 11).
    auto        scene = std::make_shared<DummyFeature>(Name("scene.host"), true);
    auto        temp  = std::make_shared<DummyFeature>(Name("temp.feat"));
    FramePacket setup;
    setup.featureCommands.push_back(RegisterRenderFeature{{4999, 1}, scene->GetName(), scene});
    setup.featureCommands.push_back(RegisterRenderFeature{{5000, 10}, temp->GetName(), temp});
    ASSERT_FALSE(registry.Validate(setup));
    registry.Apply(setup);

    FramePacket retireTemp;
    retireTemp.featureCommands.push_back(RetireRenderFeature{{5000, 10}});
    ASSERT_FALSE(registry.Validate(retireTemp));
    registry.Apply(retireTemp);
    ASSERT_EQ(registry.CollectRetired().size(), 1u);

    auto        ext = std::make_shared<DummyExtension>(Name("ext.cross"));
    FramePacket staleExt;
    staleExt.featureCommands.push_back(RegisterSceneExtension{{5000, 10}, {4999, 1}, ext});
    EXPECT_TRUE(registry.Validate(staleExt).has_value());

    FramePacket freshExt;
    freshExt.featureCommands.push_back(RegisterSceneExtension{{5000, 11}, {4999, 1}, ext});
    EXPECT_FALSE(registry.Validate(freshExt).has_value());
}
