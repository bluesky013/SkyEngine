//
// Created on 2026/10/07.
//

#include <editor/core/play/PlaySession.h>

#include <framework/world/World.h>

#include <gtest/gtest.h>

using namespace sky::editor;

TEST(PlaySessionTest, StateMachine)
{
    PlaySession session;

    int created = 0;
    session.SetWorldFactory([&created]() {
        ++created;
        sky::WorldPtr world = sky::World::CreateWorld();
        world->Init();
        return world;
    });

    EXPECT_EQ(session.GetState(), PlayState::Editing);
    EXPECT_EQ(session.GetWorld(), nullptr);

    EXPECT_TRUE(session.Play());
    EXPECT_EQ(session.GetState(), PlayState::Playing);
    EXPECT_EQ(created, 1);
    EXPECT_NE(session.GetWorld(), nullptr);

    EXPECT_TRUE(session.Pause());
    EXPECT_EQ(session.GetState(), PlayState::Paused);

    // Resume continues the same runtime world (no re-duplication).
    EXPECT_TRUE(session.Play());
    EXPECT_EQ(session.GetState(), PlayState::Playing);
    EXPECT_EQ(created, 1);

    EXPECT_TRUE(session.Stop());
    EXPECT_EQ(session.GetState(), PlayState::Editing);
    EXPECT_EQ(session.GetWorld(), nullptr);
}

TEST(PlaySessionTest, PlayWithoutWorldFails)
{
    PlaySession session; // no factory set
    EXPECT_FALSE(session.Play());
    EXPECT_EQ(session.GetState(), PlayState::Editing);
}

TEST(PlaySessionTest, TickOnlyAdvancesWhilePlaying)
{
    PlaySession session;
    session.SetWorldFactory([]() {
        sky::WorldPtr world = sky::World::CreateWorld();
        world->Init();
        return world;
    });

    session.Tick(1.0f); // Editing: no advance
    EXPECT_FLOAT_EQ(session.GetTime(), 0.0f);

    session.Play();
    session.Tick(0.5f);
    EXPECT_FLOAT_EQ(session.GetTime(), 0.5f);

    session.Pause();
    session.Tick(0.5f); // Paused: no advance
    EXPECT_FLOAT_EQ(session.GetTime(), 0.5f);
}

TEST(PlaySessionTest, StepAdvancesDeterministicallyAndLeavesPaused)
{
    int         ticks = 0;
    PlaySession session;
    class TickCounter final : public sky::IWorldSubSystem {
    public:
        explicit TickCounter(int &c) : count(c) {}
        void Tick(float) override { ++count; }
        int &count;
    };
    session.SetWorldFactory([&ticks]() {
        sky::WorldPtr world = sky::World::CreateWorld();
        world->Init();
        world->AddSubSystem(sky::Name("TickCounter"), new TickCounter(ticks));
        return world;
    });

    EXPECT_FALSE(session.Step(0.0f));
    EXPECT_FALSE(session.Step(-0.1f));
    EXPECT_FALSE(session.Step(PlaySession::kMaxStepSeconds + 1.0f));
    EXPECT_FALSE(session.Step(0.5f, 0.0001f));
    EXPECT_FALSE(session.Step(5.0f, PlaySession::kMinStepFixedDt));
    EXPECT_EQ(session.GetState(), PlayState::Editing);

    ASSERT_TRUE(session.Step(0.5f, 0.1f));
    EXPECT_EQ(session.GetState(), PlayState::Paused);
    EXPECT_NEAR(session.GetTime(), 0.5f, 1e-4f);
    EXPECT_EQ(ticks, 5);

    // Stepping again from Paused accumulates simulation time without re-duplicating the world.
    ASSERT_TRUE(session.Step(0.25f, 0.05f));
    EXPECT_EQ(session.GetState(), PlayState::Paused);
    EXPECT_NEAR(session.GetTime(), 0.75f, 1e-4f);
    EXPECT_EQ(ticks, 10);
}

TEST(PlaySessionTest, StopAndDestructionStopOnlyTheIndependentRuntimeWorld)
{
    struct SimulationCounts {
        int starts = 0;
        int stops  = 0;
        int ticks  = 0;
    } editCounts, playCounts;
    class CountingSystem final : public sky::IWorldSubSystem {
    public:
        explicit CountingSystem(SimulationCounts &counts) : counts(counts)
        {
        }
        void StartSimulation() override
        {
            ++counts.starts;
        }
        void StopSimulation() override
        {
            ++counts.stops;
        }
        void Tick(float) override
        {
            ++counts.ticks;
        }
        SimulationCounts &counts;
    };
    sky::WorldPtr edit = sky::World::CreateWorld();
    edit->Init();
    edit->AddSubSystem(sky::Name("Counting"), new CountingSystem(editCounts));
    sky::WorldPtr runtime;
    {
        PlaySession session;
        session.SetWorldFactory([&]() {
            runtime = sky::World::CreateWorld();
            runtime->Init();
            runtime->AddSubSystem(sky::Name("Counting"), new CountingSystem(playCounts));
            return runtime;
        });
        ASSERT_TRUE(session.Play());
        session.Tick(0.5F);
        ASSERT_TRUE(session.Pause());
        session.Tick(0.5F);
        EXPECT_EQ(playCounts.starts, 1);
        EXPECT_EQ(playCounts.ticks, 1);
        EXPECT_TRUE(session.Stop());
        EXPECT_EQ(playCounts.stops, 1);
        EXPECT_FALSE(session.Stop());
        ASSERT_TRUE(session.Play());
    }
    EXPECT_EQ(playCounts.starts, 2);
    EXPECT_EQ(playCounts.stops, 2);
    EXPECT_EQ(editCounts.starts, 0);
    EXPECT_EQ(editCounts.stops, 0);
    EXPECT_EQ(editCounts.ticks, 0);
}
