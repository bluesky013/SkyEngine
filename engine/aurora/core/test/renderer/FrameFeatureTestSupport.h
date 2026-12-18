#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <core/name/Name.h>

#include <memory>

namespace sky::aurora::test {

    struct FeatureCounters {
        uint32_t builds = 0, retired = 0, preparations = 0;
        bool     fail = false, failPreparation = false;
    };

    class CountingFeature final : public IFrameGraphFeature {
    public:
        explicit CountingFeature(std::shared_ptr<FeatureCounters> counters) : counters(std::move(counters))
        {
        }
        Name GetName() const override
        {
            return Name("count");
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &) override
        {
            ++counters->preparations;
            if (counters->failPreparation)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Injected preparation failure"};
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            ++counters->builds;
            if (counters->fail)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Injected feature failure"};
            return FrameOperationComplete{};
        }
        void OnRetired() override
        {
            ++counters->retired;
        }

    private:
        std::shared_ptr<FeatureCounters> counters;
    };

} // namespace sky::aurora::test
