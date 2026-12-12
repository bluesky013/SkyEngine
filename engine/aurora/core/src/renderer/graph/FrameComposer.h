//
// Created on 2026/10/17.
//

#pragma once

#include "graph/FrameGraphBuilder.h"
#include "graph/PreparedRaster.h"
#include <algorithm>
#include <aurora/renderer/IRenderFeature.h>
#include <list>
#include <tuple>

namespace sky::aurora {
    class Device;
    class DeviceFrameContext;
    std::optional<FrameError>           ValidateFrameShader(const RenderTechniqueData &);
    std::variant<FrameError, ShaderPtr> CreateFrameShader(Device &, const RenderTechniqueData &);
    struct PendingImageStatistics {
        FrameImageStatistics statistics;
        BufferPtr            buffer;
    };

    class FrameSamplerCache {
    public:
        std::variant<FrameError, SamplerPtr> Acquire(Device &device, uint64_t deviceEpoch, const Sampler::Descriptor &desc);
        void                                 Clear() noexcept;

    private:
        struct Key {
            Filter    magFilter        = Filter::LINEAR;
            Filter    minFilter        = Filter::LINEAR;
            MipFilter mipmapMode       = MipFilter::LINEAR;
            WrapMode  addressModeU     = WrapMode::REPEAT;
            WrapMode  addressModeV     = WrapMode::REPEAT;
            WrapMode  addressModeW     = WrapMode::REPEAT;
            uint32_t  minLodBits       = 0;
            uint32_t  maxLodBits       = 0;
            uint32_t  maxAnisotropyBits = 0;
            bool      anisotropyEnable = false;
            bool      operator<(const Key &other) const noexcept;
        };
        using LruList = std::list<std::pair<Key, SamplerPtr>>;
        const Device                       *owner = nullptr;
        uint64_t                            epoch = 0;
        LruList                             lru;
        std::map<Key, LruList::iterator>    entries;
    };

    class FrameComposer final : public FrameGraphBuildContext {
    public:
        FrameComposer(Device &, DeviceFrameContext &, FrameGraphBuilder &, const FrameBuildInputs &, FrameSamplerCache * = nullptr);
        void                                        AddImage(RenderResourceKey, GraphImageHandle);
        std::optional<GraphImageHandle>             ResolveImage(const RenderResourceKey &) const override;
        void                                        AddOutput(FrameRenderTarget, bool sampleable);
        const FrameBuildInputs                     &GetInputs() const override;
        std::optional<FrameRenderTarget>            GetOutput(ViewportId) const override;
        std::optional<GraphImageHandle>             ResolveViewOutput(ViewOutputRef) const override;
        std::variant<FrameError, ShaderPtr>         CreateShader(const RenderTechniqueData &) override;
        std::variant<FrameError, SamplerPtr>        CreateSampler(const Sampler::Descriptor &) override;
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte>, BufferUsageFlags) override;
        std::variant<FrameError, RasterUniformBinding>
            WriteUniform(uint32_t, uint32_t, std::span<const std::byte>, ShaderResourceType = ShaderResourceType::UNIFORM_BUFFER) override;
        std::variant<FrameError, FrameBindingGroupUse>
        MaterializeParameters(ShaderPtr, uint32_t, const ShaderParameterTransactionState &, RasterBindingDraft) override;
        // The coordinator retains the catalog in the frozen graph; this view borrow ends before BuildFrame.
        void SetPreparedView(const PreparedViewData *, const PreparedRasterIndex *);
        std::variant<FrameError, std::vector<ResolvedRasterDraw>>
        ResolveDraws(Name, Rect2D, PreparedDrawList, const ShaderVariant *pipelineValues = nullptr) override;
        std::variant<FrameError, GraphBufferHandle>    CreateBuffer(const Buffer::Descriptor &) override;
        std::variant<FrameError, GraphBufferHandle>    ImportBuffer(BufferPtr, CopyBufferState, CopyBufferState, bool) override;
        std::variant<FrameError, GraphImageHandle>     CreateImage(const Image::Descriptor &) override;
        std::variant<FrameError, FramePersistentImage> CreatePersistentImage(const Image::Descriptor &) override;
        std::variant<FrameError, FrameImportedImage>   ImportPersistentImage(const FramePersistentImage &) override;
        FrameOperationResult                           Copy(BufferCopyPass) override;
        FrameOperationResult                           Copy(BufferImageCopyPass) override;
        FrameOperationResult                           Raster(FrameRasterPass) override;
        FrameOperationResult                           Compute(FrameComputePass) override;
        FrameOperationResult                           Custom(FrameCustomPass) override;
        FrameOperationResult                           Export(GraphBufferExport) override;
        FrameOperationResult                           Export(GraphImageHandle) override;
        FrameOperationResult                           CollectImageStatistics(FrameImageStatisticsRequest) override;
        std::vector<PendingImageStatistics>            TakeImageStatistics();

    private:
        struct ParameterGroupKey {
            ShaderPtr                                                  shader;
            uint32_t                                                   set = 0;
            std::map<uint32_t, std::map<std::string, ShaderDataValue>> fields;
            std::shared_ptr<const FrameBindingGroup>                   resources;
        };
        struct ParameterGroupLess {
            bool operator()(const ParameterGroupKey &, const ParameterGroupKey &) const;
        };
        struct UniformUploadView {
            uint32_t                   set = 0, binding = 0;
            ShaderResourceType         type = ShaderResourceType::UNIFORM_BUFFER;
            std::span<const std::byte> bytes;
            UniformUploadView          View() const
            {
                return *this;
            }
        };
        struct UniformUploadKey {
            uint32_t               set = 0, binding = 0;
            ShaderResourceType     type = ShaderResourceType::UNIFORM_BUFFER;
            std::vector<std::byte> bytes;
            UniformUploadView      View() const
            {
                return {set, binding, type, bytes};
            }
        };
        struct UniformUploadLess {
            using is_transparent = void;
            template <class A, class B>
            bool operator()(const A &left, const B &right) const
            {
                const auto a = left.View(), b = right.View();
                const auto ak = std::tuple{a.set, a.binding, a.type}, bk = std::tuple{b.set, b.binding, b.type};
                return ak != bk ? ak < bk : std::lexicographical_compare(a.bytes.begin(), a.bytes.end(), b.bytes.begin(), b.bytes.end());
            }
        };
        struct Output {
            FrameRenderTarget target;
            bool              sampleable = false;
        };
        Device                                                               &device;
        DeviceFrameContext                                                   &context;
        FrameGraphBuilder                                                    &builder;
        const FrameBuildInputs                                               &inputs;
        FrameSamplerCache                                                    *externalSamplers = nullptr;
        FrameSamplerCache                                                     localSamplers;
        std::vector<Output>                                                   outputs;
        std::vector<std::pair<RenderResourceKey, GraphImageHandle>>           images;
        const PreparedViewData                                               *view      = nullptr;
        const PreparedRasterIndex                                            *rasterIndex = nullptr;
        std::map<ParameterGroupKey, FrameBindingGroupUse, ParameterGroupLess> parameterGroups;
        std::map<UniformUploadKey, RasterUniformBinding, UniformUploadLess>   uniformUploads;
        std::vector<PendingImageStatistics>                                   imageStatistics;
        uint64_t                                                              statisticsBytes = 0;
    };
} // namespace sky::aurora
