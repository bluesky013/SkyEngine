#pragma once

#include <cstdint>
#include <functional>

namespace sky::aurora {

    // Runs streaming bulk reads off the render thread. The host supplies an
    // implementation (asset executor lane); Aurora core never owns threads.
    class IStreamingReadScheduler {
    public:
        virtual ~IStreamingReadScheduler() = default;

        // Returns false when the job cannot be accepted; the caller keeps it pending.
        virtual bool Submit(uint32_t priority, std::function<void()> task) = 0;
        virtual void WaitAll()                                             = 0;
    };

} // namespace sky::aurora
