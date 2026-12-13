//
// Created on 2026/12/13.
//

#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/core/viewport/ViewportController.h>
#include <gtest/gtest.h>

using namespace sky::editor;

TEST(FrameProfilerModelTest, SmoothsFpsCpuGpuAndComputesRates)
{
    FrameProfilerModel model;
    EXPECT_FALSE(model.HasSamples());
    EXPECT_FLOAT_EQ(model.SmoothedFps(), 0.0f);

    FrameProfilerSample s1;
    s1.sequence               = 1;
    s1.frameIntervalMs        = 16.0;
    s1.applyMs                = 1.0;
    s1.prepareMs              = 2.0;
    s1.buildGraphMs           = 1.5;
    s1.compileMs              = 0.5;
    s1.encodeWaitMs           = 2.0;
    s1.submitMs               = 0.5;
    s1.totalCpuMs             = 7.5;
    s1.gpuProfileAvailable    = true;
    s1.gpuTotalMs             = 10.0;
    s1.gpuPasses              = {{"scene.opaque", 6.0}, {"scene.post", 4.0}};
    s1.transientLogicalBytes  = 40 * 1024 * 1024;
    s1.transientPhysicalBytes = 24 * 1024 * 1024;
    s1.psoHits                = 90;
    s1.psoMisses              = 10;

    model.PushSample(s1);
    EXPECT_TRUE(model.HasSamples());
    EXPECT_EQ(model.SampleCount(), 1u);
    EXPECT_NEAR(model.SmoothedFps(), 62.5f, 0.05f);
    EXPECT_NEAR(model.SmoothedCpuMs(), 7.5, 1e-6);
    EXPECT_NEAR(model.SmoothedGpuMs(), 10.0, 1e-6);
    EXPECT_NEAR(FrameProfilerModel::AliasingSavingsPercent(s1.transientLogicalBytes, s1.transientPhysicalBytes), 40.0, 1e-6);
    EXPECT_NEAR(FrameProfilerModel::CacheHitRatePercent(s1.psoHits, s1.psoMisses), 90.0, 1e-6);
    EXPECT_DOUBLE_EQ(FrameProfilerModel::AliasingSavingsPercent(0, 0), 0.0);
    EXPECT_DOUBLE_EQ(FrameProfilerModel::CacheHitRatePercent(0, 0), 0.0);

    FrameProfilerSample s2 = s1;
    s2.sequence            = 2;
    s2.frameIntervalMs     = 20.0;
    s2.totalCpuMs          = 11.5;
    s2.gpuProfileAvailable = false;
    model.PushSample(s2);
    EXPECT_EQ(model.SampleCount(), 2u);
    EXPECT_GT(model.SmoothedCpuMs(), 7.5);
    EXPECT_LT(model.SmoothedCpuMs(), 11.5);
    EXPECT_DOUBLE_EQ(model.SmoothedGpuMs(), 0.0);
}

TEST(FrameProfilerModelTest, RuntimeTogglesInvokeCallbacksAndRejectInvalidModes)
{
    FrameProfilerModel model;
    bool               gpuEnabled = false;
    FrameAliasingMode  mode       = FrameAliasingMode::OBJECT;

    model.SetGpuProfilingToggle([&]() { return gpuEnabled; },
                                [&](bool v) {
                                    gpuEnabled = v;
                                    return true;
                                });
    model.SetAliasingModeToggle([&]() { return mode; },
                                [&](FrameAliasingMode m) {
                                    mode = m;
                                    return true;
                                });

    EXPECT_FALSE(model.IsGpuProfilingEnabled());
    EXPECT_TRUE(model.ToggleGpuProfiling());
    EXPECT_TRUE(model.IsGpuProfilingEnabled());
    EXPECT_TRUE(model.ToggleGpuProfiling());
    EXPECT_FALSE(model.IsGpuProfilingEnabled());

    EXPECT_EQ(model.GetAliasingMode(), FrameAliasingMode::OBJECT);
    EXPECT_TRUE(model.ToggleAliasingMode());
    EXPECT_EQ(model.GetAliasingMode(), FrameAliasingMode::HEAP);
    EXPECT_FALSE(model.SetAliasingMode(FrameAliasingMode::END));
    EXPECT_EQ(model.GetAliasingMode(), FrameAliasingMode::HEAP);
    EXPECT_TRUE(model.ToggleAliasingMode());
    EXPECT_EQ(model.GetAliasingMode(), FrameAliasingMode::OBJECT);
}

TEST(ViewportControllerOverlayTest, TogglesProfilerOverlayBit)
{
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);

    EXPECT_TRUE(controller.HasOverlay(ViewportOverlayFlagBit::GIZMO));
    EXPECT_TRUE(controller.HasOverlay(ViewportOverlayFlagBit::GRID));
    EXPECT_FALSE(controller.HasOverlay(ViewportOverlayFlagBit::PROFILER));

    controller.ToggleOverlay(ViewportOverlayFlagBit::PROFILER);
    EXPECT_TRUE(controller.HasOverlay(ViewportOverlayFlagBit::PROFILER));
    EXPECT_TRUE(controller.HasOverlay(ViewportOverlayFlagBit::GIZMO));

    controller.SetOverlay(ViewportOverlayFlagBit::PROFILER, false);
    EXPECT_FALSE(controller.HasOverlay(ViewportOverlayFlagBit::PROFILER));
}
