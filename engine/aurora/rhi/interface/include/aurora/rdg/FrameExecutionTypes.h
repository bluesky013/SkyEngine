#pragma once

#include <aurora/rhi/Core.h>
#include <aurora/rhi/SubmissionResult.h>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace sky::aurora {

    // IDs are issued/validated by the owning context, not host frame counters.
    struct FrameContextIdentity {
        API      backend                                        = API::DEFAULT;
        uint64_t deviceEpoch                                    = 0;
        uint64_t contextId                                      = 0;
        bool     operator==(const FrameContextIdentity &) const = default;
    };

    struct DeviceFrameLease {
        FrameContextIdentity context;
        uint32_t             slot                                       = std::numeric_limits<uint32_t>::max();
        uint64_t             generation                                 = 0;
        bool                 operator==(const DeviceFrameLease &) const = default;
    };

    struct CompiledFrameIdentity {
        DeviceFrameLease lease;
        uint64_t         graphId                                         = 0;
        uint64_t         planId                                          = 0;
        bool             operator==(const CompiledFrameIdentity &) const = default;
    };

    struct EncodingTicket {
        CompiledFrameIdentity frame;
        uint64_t              sessionId                                = 0;
        bool                  operator==(const EncodingTicket &) const = default;
    };

    struct SubmissionToken {
        DeviceFrameLease lease;
        uint64_t         serial                                    = 0;
        bool             operator==(const SubmissionToken &) const = default;
    };

    enum class FrameErrorCode : uint8_t {
        UNSUPPORTED,
        INVALID_ARGUMENT,
        WRONG_CONTEXT,
        STALE_LEASE,
        INVALID_STATE,
        OUT_OF_MEMORY,
        COMPILE_FAILED,
        ENCODE_FAILED,
        SUBMIT_REJECTED,
        SUBMIT_UNCERTAIN,
        DEVICE_LOST
    };

    struct FrameError {
        FrameErrorCode code = FrameErrorCode::INVALID_STATE;
        std::string    message;
        GpuError       cause;
    };

    enum class TransientAliasingMode : uint8_t {
        OBJECT = 0,
        HEAP,
        END
    };

    inline bool IsValidTransientAliasingMode(TransientAliasingMode mode) noexcept
    {
        return static_cast<uint8_t>(mode) < static_cast<uint8_t>(TransientAliasingMode::END);
    }

    struct FrameGpuInterval {
        uint32_t    pass = 0;
        std::string label;
        double      milliseconds = 0;
    };
    struct FrameGpuProfile {
        double                        totalMilliseconds  = 0;
        uint64_t                      transientPoolBytes = 0;
        uint64_t                      queryBytes         = 0;
        std::vector<FrameGpuInterval> intervals;
    };
    using FrameGpuProfileResult = std::variant<std::monostate, FrameError, FrameGpuProfile>;

    struct FrameGraphTelemetry {
        uint32_t              totalPasses             = 0;
        uint32_t              livePasses              = 0;
        uint32_t              culledPasses            = 0;
        uint32_t              rasterPasses            = 0;
        uint32_t              computePasses           = 0;
        uint32_t              copyPasses              = 0;
        uint32_t              clearPasses             = 0;
        uint32_t              customPasses            = 0;
        uint32_t              drawCalls               = 0;
        uint32_t              computeDispatches       = 0;
        uint32_t              barriers                = 0;
        uint32_t              prepareWorkers          = 1;
        uint32_t              encodeWorkers           = 1;
        uint32_t              prepareChunks           = 0;
        bool                  prepareSerialFallback   = false;
        uint32_t              encodeTasks             = 0;
        uint32_t              encodeBatches           = 0;
        bool                  encodeSerialFallback    = false;
        double                applyMs                 = 0;
        double                prepareMs               = 0;
        double                buildGraphMs            = 0;
        double                compileMs               = 0;
        double                encodeWaitMs            = 0;
        double                submitMs                = 0;
        double                totalCpuMs              = 0;
        TransientAliasingMode aliasingMode            = TransientAliasingMode::OBJECT;
        uint64_t              transientLogicalBytes   = 0;
        uint64_t              transientPhysicalBytes  = 0;
        uint32_t              transientHeapBlocks     = 0;
        uint32_t              transientObjectAliases  = 0;
        uint32_t              transientHeapAliases    = 0;
        uint64_t              transientEvictions      = 0;
        uint32_t              uploadPages             = 0;
        uint32_t              uploadCopyPasses        = 0;
        uint64_t              uploadBytes             = 0;
        uint64_t              psoHits                 = 0;
        uint64_t              psoMisses               = 0;
        uint64_t              renderPassHits          = 0;
        uint64_t              renderPassMisses        = 0;
        uint64_t              framebufferHits         = 0;
        uint64_t              framebufferMisses       = 0;
        uint32_t              framebufferEntries      = 0;
        uint32_t              resourceDescriptorsUsed = 0;
        uint32_t              samplerDescriptorsUsed  = 0;
        uint32_t              descriptorSetsUsed      = 0;
        uint32_t              mergedRenderPasses      = 0;
        uint32_t              mergedSubpasses         = 0;
        uint32_t              memorylessImages        = 0;
        uint64_t              memorylessSavedBytes    = 0;
        uint32_t              elidedStoreOps          = 0;
    };

    struct FrameBusy {};
    struct FramePending {};
    struct FrameOperationComplete {};
    using FrameOperationResult = std::variant<FrameError, FrameOperationComplete>;
    using BeginSlotResult      = std::variant<FrameError, FrameBusy, DeviceFrameLease>;

    // Native passes, bindings, CPU encode tasks and GPU submission order remain backend-owned.
    class BackendCompiledFrame {
    public:
        virtual ~BackendCompiledFrame()                            = default;
        virtual CompiledFrameIdentity GetIdentity() const noexcept = 0;
    };

    class FrozenFrameGraph;
    struct FrameGraphReceipt {
        std::shared_ptr<const FrozenFrameGraph> graph;
        std::vector<uint32_t>                   passes;
    };
    class RecordedFrame {
    public:
        virtual ~RecordedFrame()                                   = default;
        virtual CompiledFrameIdentity GetIdentity() const noexcept = 0;
        // Issued only after every live pass and final transition has been recorded successfully.
        virtual const FrameGraphReceipt *GetGraphReceipt() const noexcept
        {
            return nullptr;
        }
    };

    struct FrameNoWork {};
    using FrameCompileResult  = std::variant<FrameError, FrameNoWork, std::unique_ptr<BackendCompiledFrame>>;
    using FrameDispatchResult = std::variant<FrameError, EncodingTicket>;
    struct EncodingFailed {
        FrameError error;
    }; // all kernels/borrowers drained
    struct EncodingCancelled {}; // all kernels/borrowers drained
    using FrameCollectResult = std::variant<FrameError, FramePending, EncodingFailed, EncodingCancelled, std::unique_ptr<RecordedFrame>>;

    struct SubmissionAccepted {
        SubmissionToken token;
    };
    struct SubmissionRejected {
        FrameError error;
    }; // definitely no GPU enqueue
    struct SubmissionIndeterminate {
        SubmissionToken token;
        FrameError      error;
    };
    using FrameSubmitResult = std::variant<SubmissionRejected, SubmissionAccepted, SubmissionIndeterminate>;

    enum class FrameCompletionStatus : uint8_t { COMPLETE, DEVICE_LOST, FAILED };
    struct FrameCompletion {
        SubmissionToken       token;
        FrameCompletionStatus status = FrameCompletionStatus::FAILED;
        FrameError            error; // meaningful unless COMPLETE
        FrameGpuProfileResult gpuProfile;
        FrameGraphTelemetry   telemetry;
    };

} // namespace sky::aurora
