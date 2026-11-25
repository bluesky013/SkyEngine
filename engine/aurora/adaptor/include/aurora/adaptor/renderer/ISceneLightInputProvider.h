//
// Created on 2026/11/11.
//
#pragma once
#include <aurora/renderer/RenderCommands.h>
#include <memory>
namespace sky::aurora {
    // Owns extraction state independently of provider registration; release before building another packet.
    class ISceneLightInputExtraction {
    public:
        virtual ~ISceneLightInputExtraction() = default;
    };
    // Host-thread extraction; overrides are frame values, never changes to authored components.
    class ISceneLightInputProvider {
    public:
        virtual ~ISceneLightInputProvider() = default;
        virtual std::variant<RendererError, std::unique_ptr<ISceneLightInputExtraction>> BeginExtraction(double)
        {
            return std::unique_ptr<ISceneLightInputExtraction>{};
        }
        virtual std::variant<RendererError, std::optional<RenderPointLight>>
        Evaluate(const Uuid &world, const Uuid &actor, const RenderPointLight &authored) = 0;
    };
} // namespace sky::aurora
