//
// Created on 2026/11/10.
//

#include <array>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <thread>
#include <weather/WeatherSession.h>

using namespace sky;
using namespace sky::weather;

namespace {
    WeatherConfig Config()
    {
        WeatherConfig value;
        value.stepSeconds = 0.125;
        value.maxSteps    = 8;
        return value;
    }
    WeatherCommand Rain(double seconds)
    {
        WeatherCommand command;
        command.target.rainRate = 1.f;
        command.target.wind     = {10.f, 0.f, 0.f};
        command.value           = seconds;
        return command;
    }
} // namespace

TEST(Weather, InitAndInvalidInputsAreTransactional)
{
    WeatherSession session;
    EXPECT_FALSE(session.AcquireSnapshot());
    EXPECT_TRUE(session.Advance(1.0));
    auto config             = Config();
    config.initial.humidity = 2.f;
    EXPECT_TRUE(session.Init(config, Uuid::Create(), 1));
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    const auto old = session.AcquireSnapshot();
    EXPECT_TRUE(session.Advance(-1.0));
    EXPECT_TRUE(session.Advance(std::numeric_limits<double>::quiet_NaN()));
    EXPECT_EQ(old, session.AcquireSnapshot());
    WeatherCommand bad  = Rain(1.0);
    bad.target.rainRate = -1.f;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(session.Enqueue(bad)));
    EXPECT_EQ(session.GetDiagnostics().pendingCommands, 0u);
}

TEST(Weather, CommandLimitsMatchCheckpointRangesAndRejectWithoutQueuing)
{
    WeatherSession session;
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    const WeatherCommand commands[] = {{WeatherCommandType::TRANSITION, {}, WeatherLimits::MAX_TRANSITION_SECONDS},
                                       {WeatherCommandType::SEEK, {}, WeatherLimits::MAX_SIMULATION_SECONDS},
                                       {WeatherCommandType::SET_TIME_SCALE, {}, WeatherLimits::MAX_TIME_SCALE}};
    for (const auto &command : commands) {
        ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(command)));
        const auto pending = session.GetDiagnostics().pendingCommands;
        auto       invalid = command;
        invalid.value      = std::nextafter(command.value, std::numeric_limits<double>::infinity());
        EXPECT_TRUE(std::holds_alternative<WeatherError>(session.Enqueue(invalid)));
        EXPECT_EQ(session.GetDiagnostics().pendingCommands, pending);
    }
    WeatherCheckpoint checkpoint;
    checkpoint.simulationSeconds  = WeatherLimits::MAX_SIMULATION_SECONDS;
    checkpoint.transitionDuration = WeatherLimits::MAX_TRANSITION_SECONDS;
    checkpoint.timeScale          = WeatherLimits::MAX_TIME_SCALE;
    ASSERT_FALSE(ValidateWeatherCheckpoint(checkpoint));
    checkpoint.timeScale = std::nextafter(checkpoint.timeScale, std::numeric_limits<double>::infinity());
    EXPECT_TRUE(ValidateWeatherCheckpoint(checkpoint));
}

TEST(Weather, BoundarySeekCompletesOnceWhenItsTimeIncrementIsRejected)
{
    WeatherSession session;
    auto           config  = Config();
    config.commandCapacity = 1;
    ASSERT_FALSE(session.Init(config, Uuid::Create(), 1));
    const auto before  = session.AcquireSnapshot();
    const auto command = session.Enqueue({WeatherCommandType::SEEK, {}, WeatherLimits::MAX_SIMULATION_SECONDS});
    ASSERT_TRUE(std::holds_alternative<uint64_t>(command));

    const auto advanceError = session.Advance(0.125);
    ASSERT_TRUE(advanceError);
    EXPECT_EQ(advanceError->code, WeatherErrorCode::CAPACITY);
    const auto boundary = session.AcquireSnapshot();
    EXPECT_DOUBLE_EQ(boundary->simulationSeconds, WeatherLimits::MAX_SIMULATION_SECONDS);
    EXPECT_EQ(boundary->stamp.revision, before->stamp.revision + 1);
    EXPECT_EQ(boundary->stamp.clockRevision, before->stamp.clockRevision + 1);
    EXPECT_EQ(boundary->stamp.tick, before->stamp.tick);
    EXPECT_EQ(session.GetDiagnostics().pendingCommands, 0u);
    const auto completions = session.DrainCompletions();
    ASSERT_EQ(completions.size(), 1u);
    EXPECT_EQ(completions.front().id, std::get<uint64_t>(command));
    EXPECT_EQ(completions.front().outcome, WeatherCommandOutcome::APPLIED);

    EXPECT_TRUE(session.Advance(0.125));
    EXPECT_EQ(session.AcquireSnapshot(), boundary);
    EXPECT_TRUE(session.DrainCompletions().empty());
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::SEEK, {}, 0.0})));
    ASSERT_FALSE(session.Advance(0.125));
    EXPECT_DOUBLE_EQ(session.AcquireSnapshot()->simulationSeconds, 0.125);
    EXPECT_EQ(session.AcquireSnapshot()->stamp.revision, boundary->stamp.revision + 1);
    EXPECT_EQ(session.DrainCompletions().size(), 1u);
}

TEST(Weather, FailedTimeIncrementPreservesDebtAndInvalidElapsedDoesNotCompleteControls)
{
    WeatherSession session;
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    WeatherCheckpoint checkpoint;
    ASSERT_FALSE(session.Save(checkpoint));
    checkpoint.simulationSeconds = WeatherLimits::MAX_SIMULATION_SECONDS - 1.0;
    checkpoint.timeDebt          = 0.5;
    ASSERT_FALSE(session.Restore(checkpoint));
    const auto before = session.AcquireSnapshot();
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::SET_TIME_SCALE, {}, 2.0})));

    EXPECT_TRUE(session.Advance(-1.0));
    EXPECT_EQ(session.AcquireSnapshot(), before);
    EXPECT_EQ(session.GetDiagnostics().pendingCommands, 1u);
    EXPECT_TRUE(session.DrainCompletions().empty());
    EXPECT_TRUE(session.Advance(0.5));
    EXPECT_DOUBLE_EQ(session.AcquireSnapshot()->simulationSeconds, checkpoint.simulationSeconds);
    EXPECT_DOUBLE_EQ(session.GetDiagnostics().timeDebt, checkpoint.timeDebt);
    EXPECT_EQ(session.AcquireSnapshot()->stamp.tick, checkpoint.tick);
    EXPECT_EQ(session.AcquireSnapshot()->stamp.revision, before->stamp.revision + 1);
    EXPECT_EQ(session.DrainCompletions().size(), 1u);
    ASSERT_FALSE(session.Save(checkpoint));
    EXPECT_DOUBLE_EQ(checkpoint.timeScale, 2.0);

    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::PAUSE})));
    EXPECT_FALSE(session.Advance(1.0));
    EXPECT_TRUE(session.AcquireSnapshot()->paused);
    EXPECT_DOUBLE_EQ(session.GetDiagnostics().timeDebt, 0.5);
}

TEST(Weather, InterruptTransitionStartsAtCurrentValueAndKeepsOldSnapshot)
{
    WeatherSession session;
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(Rain(1.0))));
    ASSERT_FALSE(session.Advance(0.5));
    const auto halfway = session.AcquireSnapshot();
    EXPECT_FLOAT_EQ(halfway->state.rainRate, 0.5f);
    EXPECT_FLOAT_EQ(halfway->state.wind.x, 5.f);
    WeatherCommand snow;
    snow.target.snowRate = 1.f;
    snow.target.wind     = {-5.f, 0.f, 0.f};
    snow.value           = 1.0;
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(snow)));
    ASSERT_FALSE(session.Advance(0.0));
    EXPECT_FLOAT_EQ(session.AcquireSnapshot()->state.rainRate, 0.5f);
    ASSERT_FALSE(session.Advance(0.5));
    EXPECT_FLOAT_EQ(session.AcquireSnapshot()->state.rainRate, 0.25f);
    EXPECT_FLOAT_EQ(session.AcquireSnapshot()->state.snowRate, 0.5f);
    EXPECT_FLOAT_EQ(session.AcquireSnapshot()->state.wind.x, 0.f);
    ASSERT_FALSE(session.Advance(0.5));
    EXPECT_FLOAT_EQ(session.AcquireSnapshot()->state.snowRate, 1.f);
    EXPECT_FLOAT_EQ(halfway->state.rainRate, 0.5f);
}

TEST(Weather, FixedStepDebtAndPausedControlRemainExplicit)
{
    auto config     = Config();
    config.maxSteps = 2;
    WeatherSession session;
    ASSERT_FALSE(session.Init(config, Uuid::Create(), 1));
    ASSERT_FALSE(session.Advance(1.0));
    EXPECT_EQ(session.AcquireSnapshot()->stamp.tick, 2u);
    EXPECT_DOUBLE_EQ(session.GetDiagnostics().timeDebt, 0.75);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::PAUSE})));
    ASSERT_FALSE(session.Advance(10.0));
    EXPECT_DOUBLE_EQ(session.GetDiagnostics().timeDebt, 0.75);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::SEEK, {}, 90000.0})));
    ASSERT_FALSE(session.Advance(0.0));
    EXPECT_DOUBLE_EQ(session.AcquireSnapshot()->simulationSeconds, 90000.0);
    EXPECT_EQ(session.AcquireSnapshot()->day, 1u);
    EXPECT_DOUBLE_EQ(session.AcquireSnapshot()->secondsWithinDay, 3600.0);
    EXPECT_EQ(session.AcquireSnapshot()->stamp.clockRevision, 1u);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::RESUME})));
    ASSERT_FALSE(session.Advance(0.125));
    EXPECT_DOUBLE_EQ(session.AcquireSnapshot()->simulationSeconds, 90000.125);
}

TEST(Weather, DecimalStepBoundaryDoesNotDelayACompletedTransition)
{
    WeatherSession session;
    WeatherConfig  config;
    config.initial.wind = {10000.f, 0.f, 0.f};
    ASSERT_FALSE(session.Init(config, Uuid::Create(), 1));
    auto rain        = Rain(0.3);
    rain.target.wind = {0.001f, 0.f, 0.f};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(rain)));
    ASSERT_FALSE(session.Advance(0.3));
    const auto snapshot = session.AcquireSnapshot();
    EXPECT_EQ(snapshot->stamp.tick, 3u);
    EXPECT_FLOAT_EQ(snapshot->state.rainRate, 1.f);
    EXPECT_FLOAT_EQ(snapshot->state.wind.x, rain.target.wind.x);
    EXPECT_NEAR(session.GetDiagnostics().timeDebt, 0.0, 1.e-15);
}

TEST(Weather, CompletionBackpressureAndCancellationDoNotLoseCommands)
{
    auto config            = Config();
    config.commandCapacity = 2;
    WeatherSession session;
    ASSERT_FALSE(session.Init(config, Uuid::Create(), 1));
    EXPECT_EQ(std::get<uint64_t>(session.Enqueue(Rain(1.0))), 1u);
    ASSERT_FALSE(session.Advance(0.0));
    EXPECT_EQ(std::get<uint64_t>(session.Enqueue({WeatherCommandType::PAUSE})), 2u);
    EXPECT_TRUE(std::holds_alternative<WeatherError>(session.Enqueue(Rain(1.0))));
    session.Stop();
    const auto done = session.DrainCompletions();
    ASSERT_EQ(done.size(), 2u);
    EXPECT_EQ(done[0].outcome, WeatherCommandOutcome::APPLIED);
    EXPECT_EQ(done[1].outcome, WeatherCommandOutcome::CANCELLED);
    EXPECT_TRUE(std::holds_alternative<WeatherError>(session.Enqueue(Rain(0.0))));
    EXPECT_TRUE(session.AcquireSnapshot()->stopped);
    session.Stop();
    EXPECT_TRUE(session.DrainCompletions().empty());
}

TEST(Weather, EnumBoundsRejectEndAndWideInvalidValues)
{
    WeatherSession session;
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue({WeatherCommandType::SET_TIME_SCALE, {}, 2.0})));
    for (const auto type : {WeatherCommandType::END, static_cast<WeatherCommandType>(UINT32_MAX)})
        EXPECT_TRUE(std::holds_alternative<WeatherError>(session.Enqueue({type})));
    EXPECT_EQ(session.GetDiagnostics().pendingCommands, 1u);
}

TEST(Weather, CheckpointRestoresTransitionWithoutReplacingIdentity)
{
    WeatherSession source, target;
    ASSERT_FALSE(source.Init(Config(), Uuid::Create(), 1));
    const auto otherId = Uuid::Create();
    ASSERT_FALSE(target.Init(Config(), otherId, 7));
    ASSERT_TRUE(std::holds_alternative<uint64_t>(source.Enqueue(Rain(2.0))));
    WeatherCheckpoint checkpoint;
    EXPECT_TRUE(source.Save(checkpoint));
    ASSERT_FALSE(source.Advance(0.5));
    EXPECT_TRUE(source.Save(checkpoint));
    source.DrainCompletions();
    ASSERT_FALSE(source.Save(checkpoint));
    ASSERT_FALSE(target.Restore(checkpoint));
    ASSERT_FALSE(source.Advance(0.5));
    ASSERT_FALSE(target.Advance(0.5));
    EXPECT_FLOAT_EQ(source.AcquireSnapshot()->state.rainRate, target.AcquireSnapshot()->state.rainRate);
    EXPECT_EQ(target.AcquireSnapshot()->stamp.world, otherId);
    EXPECT_EQ(target.AcquireSnapshot()->stamp.generation, 7u);
    const auto previous = target.AcquireSnapshot();
    checkpoint.timeDebt = -1.0;
    EXPECT_TRUE(target.Restore(checkpoint));
    EXPECT_EQ(previous, target.AcquireSnapshot());
}

TEST(Weather, BatchFailurePreservesEveryOutput)
{
    WeatherSnapshot snapshot;
    snapshot.state.rainRate = 1.f;
    std::array<Vector3, 2>      positions{{{}, {std::numeric_limits<float>::infinity(), 0, 0}}};
    std::array<WeatherState, 2> results;
    EXPECT_TRUE(snapshot.SampleBatch(positions, results));
    EXPECT_FLOAT_EQ(results[0].rainRate, 0.f);
    positions[1] = {1, 2, 3};
    ASSERT_FALSE(snapshot.SampleBatch(positions, results));
    EXPECT_FLOAT_EQ(results[1].rainRate, 1.f);
}

TEST(Weather, ConcurrentSnapshotAcquisitionSeesCompletePublications)
{
    WeatherSession session;
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    std::atomic<bool> stop    = false;
    std::atomic<bool> invalid = false;
    std::thread       reader([&] {
        uint64_t revision = 0;
        while (!stop.load()) {
            const auto snapshot = session.AcquireSnapshot();
            if (!snapshot || snapshot->stamp.revision < revision || ValidateWeatherState(snapshot->state))
                invalid.store(true);
            if (snapshot)
                revision = snapshot->stamp.revision;
        }
    });
    for (uint32_t i = 0; i < 100; ++i)
        EXPECT_FALSE(session.Advance(0.125));
    stop.store(true);
    reader.join();
    EXPECT_FALSE(invalid.load());
}

TEST(Weather, LayeredOverridesBlendByPriorityFadeClearAndPersistInCheckpoint)
{
    WeatherSession session;
    auto           config = Config();
    config.initial.rainRate      = 0.f;
    config.initial.cloudCoverage = 0.2f;
    config.initial.wind          = {2.f, 0.f, 0.f};
    ASSERT_FALSE(session.Init(config, Uuid::Create(), 1));

    WeatherCommand low;
    low.type                 = WeatherCommandType::SET_LAYER;
    low.layerId              = "overcast";
    low.priority             = 10;
    low.weight               = 1.f;
    low.value                = 0.0;
    low.target.cloudCoverage = 0.8f;
    low.target.rainRate      = 0.2f;
    low.target.wind          = {10.f, 0.f, 0.f};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(low)));

    WeatherCommand high;
    high.type                 = WeatherCommandType::SET_LAYER;
    high.layerId              = "squall";
    high.priority             = 20;
    high.weight               = 0.5f;
    high.value                = 1.0;
    high.target.cloudCoverage = 1.f;
    high.target.rainRate      = 1.f;
    high.target.wind          = {20.f, 0.f, 0.f};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(high)));

    ASSERT_FALSE(session.Advance(0.0));
    // At t=0 high layer has fadeDuration=1.0 starting from 0 -> only low layer applies.
    EXPECT_NEAR(session.AcquireSnapshot()->state.cloudCoverage, 0.8f, 1e-4f);
    EXPECT_NEAR(session.AcquireSnapshot()->state.rainRate, 0.2f, 1e-4f);
    EXPECT_EQ(session.GetDiagnostics().activeLayers, 2u);

    // Advance 1.0s (4 steps of 0.25s = 1.0s): high layer reaches targetWeight=0.5 over low layer.
    ASSERT_FALSE(session.Advance(1.0));
    EXPECT_NEAR(session.AcquireSnapshot()->state.cloudCoverage, 0.9f, 1e-4f);
    EXPECT_NEAR(session.AcquireSnapshot()->state.rainRate, 0.6f, 1e-4f);
    EXPECT_NEAR(session.AcquireSnapshot()->state.wind.x, 15.f, 1e-4f);

    // Base transition must remain independent of active layers.
    WeatherCommand baseTransition;
    baseTransition.type                 = WeatherCommandType::TRANSITION;
    baseTransition.value                = 0.0;
    baseTransition.target.cloudCoverage = 0.1f;
    baseTransition.target.rainRate      = 0.f;
    baseTransition.target.wind          = {4.f, 0.f, 0.f};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(baseTransition)));
    ASSERT_FALSE(session.Advance(0.0));

    // Checkpoint round-trip preserves active layers.
    (void)session.DrainCompletions();
    WeatherCheckpoint saved;
    ASSERT_FALSE(session.Save(saved));
    ASSERT_EQ(saved.layers.size(), 2u);

    WeatherSession restored;
    ASSERT_FALSE(restored.Init(config, Uuid::Create(), 2));
    ASSERT_FALSE(restored.Restore(saved));
    EXPECT_NEAR(restored.AcquireSnapshot()->state.rainRate, 0.6f, 1e-4f);

    // Clear both layers: base transition state (0.1 cloud, 4 wind) becomes visible cleanly.
    WeatherCommand clearLow{WeatherCommandType::CLEAR_LAYER, {}, 0.0, "overcast"};
    WeatherCommand clearHigh{WeatherCommandType::CLEAR_LAYER, {}, 0.5, "squall"};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(restored.Enqueue(clearLow)));
    ASSERT_TRUE(std::holds_alternative<uint64_t>(restored.Enqueue(clearHigh)));
    ASSERT_FALSE(restored.Advance(0.0));
    EXPECT_EQ(restored.GetDiagnostics().activeLayers, 1u); // overcast pruned immediately
    ASSERT_FALSE(restored.Advance(0.5));
    EXPECT_EQ(restored.GetDiagnostics().activeLayers, 0u); // squall pruned after fade completes
    EXPECT_NEAR(restored.AcquireSnapshot()->state.cloudCoverage, 0.1f, 1e-4f);
    EXPECT_NEAR(restored.AcquireSnapshot()->state.rainRate, 0.f, 1e-4f);
    EXPECT_NEAR(restored.AcquireSnapshot()->state.wind.x, 4.f, 1e-4f);
}

TEST(Weather, SpatialVolumesBlendBoxSpherePriorityAndBatch)
{
    WeatherSession session;
    auto           config        = Config();
    config.initial.rainRate      = 0.f;
    config.initial.cloudCoverage = 0.1f;
    config.initial.extinction    = 0.f;
    ASSERT_FALSE(session.Init(config, Uuid::Create(), 1));

    // Low-priority box centered at (20, 0, 0), halfExtents = (5, 5, 5), blendDistance = 5.
    WeatherVolume box;
    box.id                  = Uuid::Create();
    box.shape               = WeatherVolumeShape::BOX;
    box.worldToLocal        = Matrix4::Identity();
    box.worldToLocal[3]     = {-20.f, 0.f, 0.f, 1.f};
    box.halfExtents         = {5.f, 5.f, 5.f};
    box.blendDistance       = 5.f;
    box.priority            = 5;
    box.weight              = 1.f;
    box.state.rainRate      = 0.4f;
    box.state.cloudCoverage = 0.7f;
    box.state.extinction    = 0.01f;

    // Higher-priority sphere centered at (22, 0, 0), radius = 2, blendDistance = 0.
    WeatherVolume sphere;
    sphere.id                  = Uuid::Create();
    sphere.shape               = WeatherVolumeShape::SPHERE;
    sphere.worldToLocal        = Matrix4::Identity();
    sphere.worldToLocal[3]     = {-22.f, 0.f, 0.f, 1.f};
    sphere.radius              = 2.f;
    sphere.blendDistance       = 0.f;
    sphere.priority            = 15;
    sphere.weight              = 1.f;
    sphere.state.rainRate      = 0.9f;
    sphere.state.cloudCoverage = 1.f;
    sphere.state.extinction    = 0.05f;

    // Submit out-of-priority order to verify deterministic sorting.
    ASSERT_FALSE(session.SetVolumes({sphere, box}));
    EXPECT_EQ(session.GetDiagnostics().activeVolumes, 2u);
    const auto snapshot = session.AcquireSnapshot();
    ASSERT_NE(snapshot, nullptr);

    // 4 probe points: far outside (0), halfway through box blend (12.5 -> d=2.5, smoothstep(0.5)=0.5),
    // inside box only (17), inside overlapping higher-priority sphere (22).
    const std::array<Vector3, 4> positions{{{0.f, 0.f, 0.f}, {12.5f, 0.f, 0.f}, {17.f, 0.f, 0.f}, {22.f, 0.f, 0.f}}};
    std::array<WeatherState, 4>  samples;
    ASSERT_FALSE(snapshot->SampleBatch(positions, samples));
    EXPECT_NEAR(samples[0].rainRate, 0.f, 1e-5f);
    EXPECT_NEAR(samples[1].rainRate, 0.2f, 1e-4f);
    EXPECT_NEAR(samples[2].rainRate, 0.4f, 1e-5f);
    EXPECT_NEAR(samples[3].rainRate, 0.9f, 1e-5f);
    EXPECT_NEAR(samples[3].extinction, 0.05f, 1e-5f);

    // Invalid volume shape (END) rejected without overwriting existing volumes.
    WeatherVolume bad = box;
    bad.shape         = WeatherVolumeShape::END;
    EXPECT_TRUE(session.SetVolumes({bad}));
    EXPECT_EQ(session.GetDiagnostics().activeVolumes, 2u);

    // Empty and duplicate volume IDs are rejected without mutating active volumes.
    WeatherVolume emptyId = box;
    emptyId.id            = {};
    EXPECT_TRUE(session.SetVolumes({emptyId}));
    WeatherVolume duplicateId = sphere;
    duplicateId.id            = box.id;
    EXPECT_TRUE(session.SetVolumes({box, duplicateId}));
    EXPECT_EQ(session.GetDiagnostics().activeVolumes, 2u);
}

TEST(Weather, LayerCapacityOverflowCancelsCommandWithoutDeadlockingSession)
{
    WeatherSession session;
    ASSERT_FALSE(session.Init(Config(), Uuid::Create(), 1));
    for (uint32_t i = 0; i < WeatherLimits::MAX_LAYERS; ++i) {
        WeatherCommand add;
        add.type    = WeatherCommandType::SET_LAYER;
        add.layerId = "layer_" + std::to_string(i);
        ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(add)));
    }
    WeatherCommand overflow;
    overflow.type    = WeatherCommandType::SET_LAYER;
    overflow.layerId = "layer_overflow";
    const auto overflowId = session.Enqueue(overflow);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(overflowId));

    const auto err = session.Advance(0.0);
    ASSERT_TRUE(err);
    EXPECT_EQ(err->code, WeatherErrorCode::CAPACITY);
    EXPECT_EQ(session.GetDiagnostics().pendingCommands, 0u);
    EXPECT_EQ(session.GetDiagnostics().activeLayers, WeatherLimits::MAX_LAYERS);

    const auto completions = session.DrainCompletions();
    ASSERT_EQ(completions.size(), WeatherLimits::MAX_LAYERS + 1u);
    EXPECT_EQ(completions.back().id, std::get<uint64_t>(overflowId));
    EXPECT_EQ(completions.back().outcome, WeatherCommandOutcome::CANCELLED);

    // Session stays usable: clearing one layer allows adding another and checkpointing cleanly.
    WeatherCommand clear{WeatherCommandType::CLEAR_LAYER, {}, 0.0, "layer_0"};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(clear)));
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session.Enqueue(overflow)));
    EXPECT_FALSE(session.Advance(0.0));
    EXPECT_EQ(session.GetDiagnostics().activeLayers, WeatherLimits::MAX_LAYERS);
    (void)session.DrainCompletions();
    WeatherCheckpoint checkpoint;
    EXPECT_FALSE(session.Save(checkpoint));
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
