#pragma once

#include <algorithm>
#include <array>
#include <aurora/rdg/FrameExecutionTypes.h>
#include <aurora/rhi/Core.h>
#include <aurora/rhi/VulkanConfig.h>
#include <core/math/Matrix4.h>
#include <core/name/Name.h>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace sky::aurora {

    enum class RenderLightUnit : uint32_t { LEGACY_RELATIVE, PHOTOMETRIC, END };
    enum class RenderExposureMode : uint32_t { RELATIVE_STOPS, EV100, END };
    enum class RenderToneMapMode : uint32_t { REINHARD, ACES_FITTED, FILMIC_CALIBRATED, END };
    // Physical scene-linear RGB stores luminance divided by this value (cd/m^2).
    inline constexpr float PHYSICAL_LUMINANCE_SCALE = 10000.f;

    class IStreamingReadScheduler;

    struct TextureStreamingConfig {
        uint64_t residentCapOverrideBytes  = 0;
        uint64_t fallbackResidentCapBytes  = 512ull * 1024 * 1024;
        uint64_t minResidentCapBytes       = 128ull * 1024 * 1024;
        uint64_t maxResidentCapBytes       = 0;
        uint64_t readBytesPerFrame         = 8ull * 1024 * 1024;
        float    residentFractionDiscrete  = 0.5F;
        float    residentFractionUma       = 0.25F;
        uint32_t maxConcurrentReads        = 16;
        uint32_t createsPerFrame           = 8;
        uint32_t minResidentFrames         = 30;
        uint32_t downgradeFrames           = 30;
        uint32_t unloadFrames              = 60;
        uint32_t memoryQueryIntervalFrames = 600;
        float    targetTexelsPerPixel      = 1.0F;
        float    mipBias                   = 0.0F;

        bool operator==(const TextureStreamingConfig &) const = default;
    };

    // Host-assigned IDs: reuse only after destroy acknowledgement with a new generation; retire on generation exhaustion.
    template <typename Tag>
    struct RenderHandle {
        uint32_t index      = std::numeric_limits<uint32_t>::max();
        uint32_t generation = 0;

        // Representation check only; does not establish registry membership.
        constexpr bool IsValid() const noexcept
        {
            return index != std::numeric_limits<uint32_t>::max() && generation != 0;
        }
        bool operator==(const RenderHandle &) const = default;
    };

    using SceneId         = RenderHandle<struct SceneHandleTag>;
    using RenderEntityId  = RenderHandle<struct RenderEntityHandleTag>;
    using ViewId          = RenderHandle<struct ViewHandleTag>;
    using ViewportId      = RenderHandle<struct ViewportHandleTag>;
    using RenderFeatureId = RenderHandle<struct RenderFeatureHandleTag>;

    // Refers to this frame's offscreen result, never to historical contents or a native image.
    struct ViewOutputRef {
        ViewportId viewport;
        uint64_t   revision                                = 0;
        bool       operator==(const ViewOutputRef &) const = default;
    };

    struct RenderEntityRef {
        SceneId        scene;
        RenderEntityId entity;
        bool           operator==(const RenderEntityRef &) const = default;
    };

    enum class RendererErrorCode : uint8_t {
        NOT_READY,
        INVALID_ARGUMENT,
        INVALID_PACKET,
        STALE_HANDLE,
        OUT_OF_MEMORY,
        DEVICE_LOST,
        UNSUPPORTED,
        INTERNAL_ERROR
    };

    struct RendererError {
        RendererErrorCode code = RendererErrorCode::NOT_READY;
        std::string       message;
    };

    enum class RendererState : uint8_t { STARTING, RUNNING, STOPPING, STOPPED, FAILED };
    enum class PacketSubmitStatus : uint8_t { ACCEPTED, BUSY, REJECTED };

    struct PacketSubmitResult {
        PacketSubmitStatus status = PacketSubmitStatus::REJECTED;
        RendererError      error; // meaningful only for REJECTED
    };

    struct RendererInitInfo {
        static constexpr uint32_t MAX_DESCRIPTOR_COUNT    = 65536;
        API                       backend                 = API::DEFAULT;
        uint32_t                  inflightFrames          = 2;
        uint32_t                  maxPendingPackets       = 2;
        uint32_t                  prepareWorkers          = 1;
        uint32_t                  encodeWorkers           = 1;
        uint64_t                  maxPendingResourceBytes = 256ull * 1024 * 1024;
        uint64_t                  maxUploadBytesPerFrame  = 16ull * 1024 * 1024;
        uint32_t                  resourceDescriptors     = 1024;
        uint32_t                  samplerDescriptors      = 128;
        uint32_t                  descriptorSets          = 256;
        VulkanConfig              vulkan;
        bool                      enableValidation      = false;
        bool                      gpuProfiling          = false;
        uint64_t                  transientPoolBytes    = 256ull * 1024 * 1024;
        TransientAliasingMode     transientAliasingMode = TransientAliasingMode::HEAP;
        using MemoryInfoUpdatedFn = void (*)(const DeviceMemoryInfo &);

        // Optional host-owned scheduler for texture streaming reads; null runs them inline (tests).
        IStreamingReadScheduler *streamingScheduler  = nullptr;
        // Base streaming policy configuration (CVar overrides still apply on top).
        TextureStreamingConfig   streamingConfig;
        // Optional stateless host callback invoked when RHI device memory info is queried or refreshed.
        MemoryInfoUpdatedFn      onMemoryInfoUpdated = nullptr;
    };

    inline std::pair<uint32_t, uint32_t> ResolveDefaultRendererWorkers(uint32_t hardwareThreads = 0) noexcept
    {
        const uint32_t cores = hardwareThreads ? hardwareThreads : std::max<uint32_t>(1u, std::thread::hardware_concurrency());
        if (cores <= 2u)
            return {1u, 1u};
        if (cores <= 4u)
            return {2u, 2u};
        const uint32_t workers = std::clamp<uint32_t>(cores / 4u, 2u, 4u);
        return {workers, workers};
    }

    struct RendererInfo {
        API                   backend               = API::DEFAULT; // resolved backend after successful Create
        uint64_t              deviceEpoch           = 0;            // nonzero, stable for this renderer's lifetime
        uint32_t              inflightFrames        = 2;
        uint32_t              prepareWorkers        = 1;
        uint32_t              encodeWorkers         = 1;
        TransientAliasingMode transientAliasingMode = TransientAliasingMode::OBJECT;
        DeviceMemoryInfo      memory;                               // queried at renderer creation; may be invalid
    };

    struct SceneDesc {
        Name name;
    };

    inline Matrix4 RenderIdentityMatrix()
    {
        return Matrix4{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    }

    enum class RenderDepthMode : uint32_t { FORWARD, REVERSE, END };

    struct ViewDesc {
        SceneId    scene;
        ViewportId output;
        Matrix4    view       = RenderIdentityMatrix();
        Matrix4    projection = RenderIdentityMatrix();
        Vector3    cameraPosition;
        uint64_t   visibilityMask = ~uint64_t{0};
        uint64_t   drawTags       = ~uint64_t{0};
        uint64_t   temporalReset  = 0;
        // Projection must map near/far to 0/1 (forward) or 1/0 (reverse).
        RenderDepthMode depthMode    = RenderDepthMode::FORWARD;
        // Exempts textures seen only by this view (e.g. editor asset previews) from scene streaming throttling.
        bool            budgetExempt = false;
    };

    enum class ViewportKind : uint8_t { OFFSCREEN, NATIVE_WINDOW };

    struct ViewportDesc {
        ViewportKind kind = ViewportKind::OFFSCREEN;
        Extent2D     extent{1, 1};
        PixelFormat  format = PixelFormat::RGBA8_UNORM;
        // Borrowed native window; host retains it until ViewportDestroyed acknowledgement.
        uintptr_t nativeWindow = 0;
    };

    // CPU commands applied; does not imply GPU/presentation retirement.
    struct PacketApplied {
        uint64_t sequence = 0;
    };
    struct FrameStatisticValue {
        Name     name;
        uint64_t value = 0;
    };
    struct FrameImageStatistics {
        Name                             feature;
        ViewId                           view;
        Extent2D                         extent;
        std::array<uint64_t, 256>        bins{};
        std::array<uint64_t, 4>          channelSums{};
        std::vector<FrameStatisticValue> values;
    };
    struct FrameCompleted {
        uint64_t              sequence         = 0;
        uint64_t              submissionSerial = 0; // Zero for a frame with no GPU work.
        FrameGpuProfileResult gpuProfile;
        // Diagnostic RGBA8 histogram/sums become visible only after successful GPU completion.
        std::vector<FrameImageStatistics> imageStatistics;
        FrameGraphTelemetry               telemetry;
    };
    // Retires all scene entities; referencing Views stop scene rendering but retain their lifetime/output.
    struct SceneDestroyed {
        SceneId scene;
    };
    struct ScenePrepareFailed {
        SceneId       scene;
        uint64_t      sequence = 0;
        RendererError error;
    };
    struct EntityDestroyed {
        RenderEntityRef entity;
    };
    struct ViewDestroyed {
        ViewId view;
    };
    struct ViewportDestroyed {
        ViewportId viewport;
    };
    struct ViewportFailed {
        ViewportId    viewport;
        RendererError error;
        bool          requiresReplacement = false;
    };
    struct RendererStopped {};
    struct RenderFeatureRetired {
        RenderFeatureId feature;
    };
    struct RendererFailure {
        uint64_t      packetSequence = 0;
        RendererError error;
    };

} // namespace sky::aurora
