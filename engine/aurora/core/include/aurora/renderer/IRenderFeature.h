#pragma once

#include <aurora/rdg/FrameBindings.h>
#include <aurora/renderer/PreparedFrameTypes.h>
#include <aurora/renderer/SceneMedium.h>
#include <aurora/rhi/Device.h>
#include <aurora/rhi/SwapChain.h>
#include <span>
#include <utility>

namespace sky::aurora {

    class FrameResourceTracking;
    struct FrameRenderTarget {
        FrameOutputInfo  output;
        GraphImageHandle color;
        uint64_t         revision  = 0;
        SurfaceTransform transform = SurfaceTransform::IDENTITY;
        // A prior producer requested export; Compile still validates content at every read and export.
        bool    exportRequested = false;
        Matrix4 logicalToClip   = RenderIdentityMatrix();
    };

    class FramePersistentImage {
    public:
        FramePersistentImage() = default;
        // Imported graphs retain tracking through CPU/GPU retirement.
        bool HasBorrowers() const
        {
            return tracking && tracking.use_count() > 1;
        }

    private:
        friend class FrameComposer;
        FramePersistentImage(ImagePtr value, std::shared_ptr<const FrameResourceTracking> owner, FrameContextIdentity identity)
            : image(std::move(value)), tracking(std::move(owner)), context(identity)
        {
        }
        ImagePtr                                     image;
        std::shared_ptr<const FrameResourceTracking> tracking;
        FrameContextIdentity                         context;
    };
    struct FrameImportedImage {
        GraphImageHandle image;
        bool             initialized = false;
    };
    struct FrameImageStatisticsRequest {
        GraphImageHandle                 image;
        Name                             feature;
        ViewId                           view;
        Extent2D                         extent;
        std::vector<FrameStatisticValue> values;
    };

    inline std::optional<FrameError> ValidateFullscreenPass(const FrameRasterPass &pass)
    {
        if (pass.draws.size() != 1)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Fullscreen requires one draw"};
        for (const auto &draw : pass.draws)
            if (!draw.vertices.empty() || draw.indexed || draw.indirect || draw.command.vertexCount != 3 || draw.command.instanceCount != 1 ||
                draw.command.firstVertex || draw.command.firstInstance)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Fullscreen requires a generated triangle"};
        return {};
    }

    class FrameGraphDeclarations {
    public:
        virtual ~FrameGraphDeclarations()                                                            = default;
        virtual std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &) = 0;
        virtual std::variant<FrameError, GraphImageHandle>  CreateImage(const Image::Descriptor &)   = 0;
        virtual FrameOperationResult                        Copy(BufferCopyPass)                     = 0;
        virtual FrameOperationResult                        Copy(BufferImageCopyPass)                = 0;
        virtual FrameOperationResult                        Raster(FrameRasterPass)                  = 0;
        FrameOperationResult                                Fullscreen(FrameRasterPass pass)
        {
            if (auto error = ValidateFullscreenPass(pass))
                return std::move(*error);
            return Raster(std::move(pass));
        }
        virtual FrameOperationResult Compute(FrameComputePass) = 0;
        virtual FrameOperationResult Custom(FrameCustomPass)   = 0;
        virtual FrameOperationResult ClearImage(ClearImagePass) = 0;
        virtual FrameOperationResult Export(GraphBufferExport) = 0;
        virtual FrameOperationResult Export(GraphImageHandle)  = 0;
        // Imports a caller-owned persistent buffer; the graph retains it until submission completes.
        virtual std::variant<FrameError, GraphBufferHandle> ImportBuffer(BufferPtr, CopyBufferState initial, CopyBufferState final, bool initialized)
        {
            (void)initial;
            (void) final;
            (void)initialized;
            return FrameError{FrameErrorCode::UNSUPPORTED, "External buffer import is unavailable"};
        }
    };

    inline FrameOperationResult SubmitFullscreen(FrameGraphDeclarations &graph, FrameRasterPass pass)
    {
        return graph.Fullscreen(std::move(pass));
    }

    // Resource resolution borrows the current prepared snapshot; it never exposes submission.
    class FrameGraphServices {
    public:
        virtual ~FrameGraphServices()                                                                            = default;
        virtual const FrameBuildInputs                     &GetInputs() const                                    = 0;
        virtual DeviceCapability                            GetDeviceCapability() const noexcept
        {
            return {};
        }
        virtual std::optional<Image::Descriptor>            GetImageDescriptor(GraphImageHandle) const noexcept
        {
            return {};
        }
        virtual bool                                        IsTransientImage(GraphImageHandle) const noexcept
        {
            return false;
        }
        virtual std::optional<FrameRenderTarget>            GetOutput(ViewportId) const                          = 0;
        virtual std::optional<GraphImageHandle>             ResolveViewOutput(ViewOutputRef) const               = 0;
        virtual std::optional<GraphImageHandle>             ResolveImage(const RenderResourceKey &) const        = 0;
        virtual std::variant<FrameError, ShaderPtr>         CreateShader(const RenderTechniqueData &)            = 0;
        virtual std::variant<FrameError, SamplerPtr>        CreateSampler(const Sampler::Descriptor &)           = 0;
        // Suballocates a read-only GPU buffer slice from shared frame upload pages; never bind as writable storage.
        virtual std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte>, BufferUsageFlags, uint64_t alignment = 0) = 0;
        virtual std::variant<FrameError, RasterUniformBinding>
        WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte>, ShaderResourceType type = ShaderResourceType::UNIFORM_BUFFER) = 0;
        // Completes one raster parameter set; graph ranges still require Compile validation.
        virtual std::variant<FrameError, FrameBindingGroupUse>
        MaterializeParameters(ShaderPtr, uint32_t set, const ShaderParameterTransactionState &, RasterBindingDraft resources);
        // Builds and interns one raster binding group whose uniform bytes are already uploaded.
        virtual std::variant<FrameError, FrameBindingGroupUse>
        InternBindingGroup(ShaderPtr, uint32_t set, RasterBindingDraft resources);
        // Resolves only the current BuildView snapshot, retaining its exact resource versions.
        virtual std::variant<FrameError, std::vector<ResolvedRasterDraw>>
        ResolveDraws(Name tag, Rect2D scissor, PreparedDrawList list = PreparedDrawList::VISIBLE, const ShaderVariant *pipelineValues = nullptr) = 0;

    protected:
        static std::optional<FrameError> ValidateParameterResources(ShaderPtr,
                                                                    uint32_t,
                                                                    const ShaderParameterTransactionState &,
                                                                    const RasterBindingDraft &,
                                                                    FrameBindingGroupUse *outGroup = nullptr);
    };

    // Coordinator-only facets; all borrows expire when the feature callback returns.
    class FrameGraphBuildContext : public FrameGraphDeclarations, public FrameGraphServices {
    public:
        ~FrameGraphBuildContext() override = default;
        // RGBA8_UNORM diagnostic image, red-channel histogram and all-channel sums; no synchronous wait.
        virtual FrameOperationResult CollectImageStatistics(FrameImageStatisticsRequest)
        {
            return FrameError{FrameErrorCode::UNSUPPORTED, "Asynchronous image statistics are unavailable"};
        }
        virtual std::variant<FrameError, FramePersistentImage> CreatePersistentImage(const Image::Descriptor &)
        {
            return FrameError{FrameErrorCode::UNSUPPORTED, "Persistent feature images are unavailable"};
        }
        // Import anew in each graph; initialized reports whole-image readiness, while partial contents remain range-checked.
        // Contents follow accepted submission; imported ownership survives until the graph retires.
        virtual std::variant<FrameError, FrameImportedImage>
        ImportPersistentImage(const FramePersistentImage &, ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY)
        {
            (void)finalLayout;
            return FrameError{FrameErrorCode::UNSUPPORTED, "Persistent feature image import is unavailable"};
        }
    };

    // Base wrapper that forwards all FrameGraphBuildContext calls so restricted views only override intercepted ops.
    class ForwardingFrameGraphBuildContext : public FrameGraphBuildContext {
    public:
        explicit ForwardingFrameGraphBuildContext(FrameGraphBuildContext &target) : target(target)
        {
        }
        const FrameBuildInputs &GetInputs() const override
        {
            return target.GetInputs();
        }
        DeviceCapability GetDeviceCapability() const noexcept override
        {
            return target.GetDeviceCapability();
        }
        std::optional<Image::Descriptor> GetImageDescriptor(GraphImageHandle image) const noexcept override
        {
            return target.GetImageDescriptor(image);
        }
        bool IsTransientImage(GraphImageHandle image) const noexcept override
        {
            return target.IsTransientImage(image);
        }
        std::optional<FrameRenderTarget> GetOutput(ViewportId id) const override
        {
            return target.GetOutput(id);
        }
        std::optional<GraphImageHandle> ResolveViewOutput(ViewOutputRef view) const override
        {
            return target.ResolveViewOutput(view);
        }
        std::optional<GraphImageHandle> ResolveImage(const RenderResourceKey &key) const override
        {
            return target.ResolveImage(key);
        }
        std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &data) override
        {
            return target.CreateShader(data);
        }
        std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &desc) override
        {
            return target.CreateSampler(desc);
        }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte> bytes, BufferUsageFlags usage, uint64_t alignment = 0) override
        {
            return target.Upload(bytes, usage, alignment);
        }
        std::variant<FrameError, RasterUniformBinding>
        WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte> bytes, ShaderResourceType type = ShaderResourceType::UNIFORM_BUFFER) override
        {
            return target.WriteUniform(set, binding, bytes, type);
        }
        std::variant<FrameError, FrameBindingGroupUse>
        MaterializeParameters(ShaderPtr shader, uint32_t set, const ShaderParameterTransactionState &state, RasterBindingDraft resources) override
        {
            return target.MaterializeParameters(std::move(shader), set, state, std::move(resources));
        }
        std::variant<FrameError, FrameBindingGroupUse>
        InternBindingGroup(ShaderPtr shader, uint32_t set, RasterBindingDraft resources) override
        {
            return target.InternBindingGroup(std::move(shader), set, std::move(resources));
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>>
        ResolveDraws(Name name, Rect2D scissor, PreparedDrawList list = PreparedDrawList::VISIBLE, const ShaderVariant *values = nullptr) override
        {
            return target.ResolveDraws(name, scissor, list, values);
        }
        std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &desc) override
        {
            return target.CreateBuffer(desc);
        }
        std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &desc) override
        {
            return target.CreateImage(desc);
        }
        std::variant<FrameError, FramePersistentImage> CreatePersistentImage(const Image::Descriptor &desc) override
        {
            return target.CreatePersistentImage(desc);
        }
        std::variant<FrameError, FrameImportedImage>
        ImportPersistentImage(const FramePersistentImage &image, ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY) override
        {
            return target.ImportPersistentImage(image, finalLayout);
        }
        FrameOperationResult CollectImageStatistics(FrameImageStatisticsRequest request) override
        {
            return target.CollectImageStatistics(std::move(request));
        }
        std::variant<FrameError, GraphBufferHandle>
        ImportBuffer(BufferPtr buffer, CopyBufferState initial, CopyBufferState final, bool initialized) override
        {
            return target.ImportBuffer(std::move(buffer), initial, final, initialized);
        }
        FrameOperationResult Copy(BufferCopyPass pass) override
        {
            return target.Copy(std::move(pass));
        }
        FrameOperationResult Copy(BufferImageCopyPass pass) override
        {
            return target.Copy(std::move(pass));
        }
        FrameOperationResult Raster(FrameRasterPass pass) override
        {
            return target.Raster(std::move(pass));
        }
        FrameOperationResult Compute(FrameComputePass pass) override
        {
            return target.Compute(std::move(pass));
        }
        FrameOperationResult Custom(FrameCustomPass pass) override
        {
            return target.Custom(std::move(pass));
        }
        FrameOperationResult ClearImage(ClearImagePass pass) override
        {
            return target.ClearImage(std::move(pass));
        }
        FrameOperationResult Export(GraphBufferExport value) override
        {
            return target.Export(value);
        }
        FrameOperationResult Export(GraphImageHandle value) override
        {
            return target.Export(value);
        }

    protected:
        FrameGraphBuildContext &target;
    };

    // Coordinator preparation precedes graph declarations and output acquisition.
    class FrameFeaturePrepareContext {
    public:
        virtual ~FrameFeaturePrepareContext()                                                 = default;
        virtual RendererInfo                        GetRendererInfo() const                   = 0;
        virtual const FrameBuildInputs             &GetInputs() const                         = 0;
        virtual std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &) = 0;
        // Caller-owned persistent device resource; release it after every importing frame retires.
        virtual std::variant<FrameError, BufferPtr> CreatePersistentBuffer(const Buffer::Descriptor &)
        {
            return FrameError{FrameErrorCode::UNSUPPORTED, "Persistent feature buffers are unavailable"};
        }
        bool HasTemporalResponseDemand() const noexcept
        {
            const auto &prepared = GetInputs().prepared;
            if (!prepared)
                return false;
            for (const auto &payload : prepared->extensions)
                if (payload.conservativeRasterVisibility)
                    return true;
            return false;
        }
    };

    // Borrowed handles from the current frame graph, never persistent history.
    struct SceneMediumLightingResources {
        GraphImageHandle transmittance;
        GraphImageHandle cloudOpticalDepth;
        GraphImageHandle atmosphereIncident;
        GraphImageHandle cloudScattering;
    };

    struct SceneMediumRenderQuality {
        uint32_t resolutionDivisor           = 1;
        float    continuityRelativeTolerance = 0.02f;
        float    depthRelativeTolerance      = 0.04f;
        float    opticalDepthTolerance       = 0.01f;
    };

    // Borrowed for the callback only; scene color/depth are owned by the scene feature.
    enum class SceneTemporalResponse : uint8_t { UNKNOWN, STABLE, REACTIVE, END };
    struct SceneRenderStageContext {
        const PreparedViewData       &view;
        GraphImageHandle              color;
        GraphImageHandle              depth{};
        Extent2D                      extent{};
        std::optional<SceneHeightFog> medium;
        SceneMediumLightingResources  mediumLighting;
        SceneMediumRenderQuality      mediumQuality;
        GraphImageHandle              temporalResponse;
    };

    class ISceneRenderExtension {
    public:
        virtual ~ISceneRenderExtension() = default;
        virtual Name     GetName() const = 0;
        virtual uint32_t GetOrder() const
        {
            return 0;
        }
        virtual bool RequiresDepth() const
        {
            return true;
        }
        virtual bool RequiresSampledDepth() const
        {
            return false;
        }
        virtual bool SupportsReverseDepth() const
        {
            return false;
        }
        virtual SceneTemporalResponse GetTemporalResponse() const
        {
            return SceneTemporalResponse::UNKNOWN;
        }
        virtual std::variant<RendererError, std::optional<SceneHeightFog>> DescribeMedium(const FrameExtensionPayload &) const
        {
            return std::optional<SceneHeightFog>{};
        }
        virtual FrameOperationResult Prepare(FrameFeaturePrepareContext &)
        {
            return FrameOperationComplete{};
        }
        virtual std::optional<RendererError> Validate(const FrameExtensionPayload &) const = 0;
        // Loaded scene attachments only; must not clear or retain borrowed state.
        virtual FrameOperationResult Build(FrameGraphBuildContext &, const SceneRenderStageContext &, const FrameExtensionPayload &) = 0;
        // Reads final current scene HDR after all color contributors, before temporal resolve/exposure/display.
        virtual FrameOperationResult MeasureSceneColor(FrameGraphBuildContext &, const SceneRenderStageContext &, const FrameExtensionPayload &)
        {
            return FrameOperationComplete{};
        }
        virtual void OnRetired()
        {
        }
    };

    // Registration/removal is coordinator-owned; unload waits for all plan CPU/GPU borrowers.
    class IFrameGraphFeature {
    public:
        virtual ~IFrameGraphFeature()                        = default;
        virtual Name                         GetName() const = 0;
        virtual std::optional<RendererError> Validate(const FrameExtensionPayload &) const
        {
            return {};
        }
        virtual FrameOperationResult Prepare(FrameFeaturePrepareContext &)
        {
            return FrameOperationComplete{};
        }
        // Coordinator-only; context borrows expire on return. No queue submission or live ECS mutation.
        virtual FrameOperationResult BuildView(FrameGraphBuildContext &, const PreparedViewData &)
        {
            return FrameOperationComplete{};
        }
        virtual FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) = 0;
        // Coordinator notification of accepted submission, not GPU completion. Rejected frames receive no notification.
        virtual void OnFrameSubmitted(uint64_t sequence)
        {
            (void)sequence;
        }
        virtual void OnFrameDiscarded(uint64_t sequence)
        {
            (void)sequence;
        }
        virtual void OnViewDestroyed(ViewId view)
        {
            (void)view;
        }
        virtual void OnSceneDestroyed(SceneId scene)
        {
            (void)scene;
        }
        virtual void OnEnabledChanged(bool enabled)
        {
            (void)enabled;
        }
        virtual bool SupportsSceneExtensions() const
        {
            return false;
        }
        // Runs on the coordinator after the final CPU/GPU/presentation borrower; release native caches here.
        virtual void OnRetired()
        {
        }
    };

} // namespace sky::aurora
