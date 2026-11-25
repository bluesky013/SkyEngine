//
// Created on 2026/11/10.
//

#include <array>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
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

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
