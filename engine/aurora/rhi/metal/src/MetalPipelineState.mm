//
// Created on 2026/04/02.
//

#include <MetalPipelineState.h>

#include "MetalUtils.h"
#include <MetalDevice.h>
#include <MetalShader.h>
#include <core/logger/Logger.h>
#include <core/platform/Platform.h>

static const char *TAG = "AuroraMetal";

namespace sky::aurora {

    namespace {
        MTLStencilDescriptor *ToMetalStencilDescriptor(const StencilState &state)
        {
            auto *desc                     = [[MTLStencilDescriptor alloc] init];
            desc.stencilCompareFunction    = ToMetalCompare(state.compareOp);
            desc.stencilFailureOperation   = ToMetalStencilOp(state.failOp);
            desc.depthFailureOperation     = ToMetalStencilOp(state.depthFailOp);
            desc.depthStencilPassOperation = ToMetalStencilOp(state.passOp);
            desc.readMask                  = state.compareMask;
            desc.writeMask                 = state.writeMask;
            return desc;
        }
    } // namespace

    MetalGraphicsPipeline::MetalGraphicsPipeline(MetalDevice &dev) : device(dev)
    {
    }

    MetalGraphicsPipeline::~MetalGraphicsPipeline()
    {
        if (depthStencilState != nullptr) {
            (void)(__bridge_transfer id<MTLDepthStencilState>)depthStencilState;
            depthStencilState = nullptr;
        }
        if (pipeline != nullptr) {
            (void)(__bridge_transfer id<MTLRenderPipelineState>)pipeline;
            pipeline = nullptr;
        }
    }

    bool MetalGraphicsPipeline::Init(const Descriptor &desc)
    {
        auto *metalDevice = (__bridge id<MTLDevice>)device.GetNativeDevice();
        auto *shader      = desc.shader != nullptr ? static_cast<MetalShader *>(desc.shader) : nullptr;
        if (metalDevice == nil || shader == nullptr || shader->GetVertexFunction() == nullptr) {
            LOG_E(TAG, "graphics pipeline requires a valid Metal device and vertex shader");
            return false;
        }

        auto *pipelineDesc          = [[MTLRenderPipelineDescriptor alloc] init];
        pipelineDesc.vertexFunction = (__bridge id<MTLFunction>)shader->GetVertexFunction()->GetNativeHandle();
        pipelineDesc.fragmentFunction =
            shader->GetFragmentFunction() != nullptr ? (__bridge id<MTLFunction>)shader->GetFragmentFunction()->GetNativeHandle() : nil;
        pipelineDesc.inputPrimitiveTopology =
            ToMetalPrimitiveTopology(desc.state != nullptr ? desc.state->inputAssembly.topology : PrimitiveTopology::TRIANGLE_LIST);

        for (uint32_t i = 0; i < desc.format.numColors; ++i) {
            auto format                                  = ToMetalPixelFormat(desc.format.colors[i]);
            pipelineDesc.colorAttachments[i].pixelFormat = format;
            if (format == MTLPixelFormatInvalid)
                continue;

            if (desc.state != nullptr && i < desc.state->blendStates.size()) {
                const auto &blend                                            = desc.state->blendStates[i];
                pipelineDesc.colorAttachments[i].blendingEnabled             = blend.blendEn;
                pipelineDesc.colorAttachments[i].sourceRGBBlendFactor        = ToMetalBlendFactor(blend.srcColor);
                pipelineDesc.colorAttachments[i].destinationRGBBlendFactor   = ToMetalBlendFactor(blend.dstColor);
                pipelineDesc.colorAttachments[i].rgbBlendOperation           = ToMetalBlendOp(blend.colorBlendOp);
                pipelineDesc.colorAttachments[i].sourceAlphaBlendFactor      = ToMetalBlendFactor(blend.srcAlpha);
                pipelineDesc.colorAttachments[i].destinationAlphaBlendFactor = ToMetalBlendFactor(blend.dstAlpha);
                pipelineDesc.colorAttachments[i].alphaBlendOperation         = ToMetalBlendOp(blend.alphaBlendOp);
                pipelineDesc.colorAttachments[i].writeMask                   = ToMetalWriteMask(blend.writeMask);
            }
        }

        const auto depthStencilFormat = ToMetalPixelFormat(desc.format.depthStencil);
#if TARGET_OS_IPHONE
        // MTLPixelFormatDepth24Unorm_Stencil8 is unavailable on iOS.
        const bool hasStencil = depthStencilFormat == MTLPixelFormatDepth32Float_Stencil8;
#else
        const bool hasStencil =
            depthStencilFormat == MTLPixelFormatDepth24Unorm_Stencil8 || depthStencilFormat == MTLPixelFormatDepth32Float_Stencil8;
#endif
        if (hasStencil) {
            pipelineDesc.depthAttachmentPixelFormat   = depthStencilFormat;
            pipelineDesc.stencilAttachmentPixelFormat = depthStencilFormat;
        } else if (depthStencilFormat != MTLPixelFormatInvalid) {
            pipelineDesc.depthAttachmentPixelFormat = depthStencilFormat;
        }
        pipelineDesc.rasterSampleCount = ToMetalSampleCount(desc.format.sampleCount);
        if (desc.state != nullptr && desc.state->multiSample.alphaToCoverage) {
            pipelineDesc.alphaToCoverageEnabled = YES;
        }

        // vertex input: slang MSL emits [[attribute(location)]] on the stage_in
        // struct; vertex buffers are bound at METAL_VERTEX_BUFFER_SLOT_BASE + binding
        // (see MetalUtils.h) so they never alias shader buffer bindings
        if (desc.state != nullptr && !desc.state->vertexAttributes.empty()) {
            SKY_ASSERT(shader->GetBufferSlotCount() <= METAL_VERTEX_BUFFER_SLOT_BASE &&
                       "shader buffer bindings collide with the vertex buffer slot range");
            if (shader->GetBufferSlotCount() > METAL_VERTEX_BUFFER_SLOT_BASE) {
                LOG_E(TAG, "shader uses %u buffer slots, exceeds the %u slots reserved below vertex buffers", shader->GetBufferSlotCount(),
                      METAL_VERTEX_BUFFER_SLOT_BASE);
                return false;
            }

            auto *vertexDesc = [[MTLVertexDescriptor alloc] init];
            for (const auto &binding : desc.state->vertexBindings) {
                SKY_ASSERT(binding.binding < MAX_VERTEX_BINDINGS);
                auto *layout  = vertexDesc.layouts[METAL_VERTEX_BUFFER_SLOT_BASE + binding.binding];
                layout.stride = binding.stride;
                layout.stepFunction =
                    binding.inputRate == VertexInputRate::PER_INSTANCE ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
                layout.stepRate = 1;
            }
            for (const auto &attr : desc.state->vertexAttributes) {
                auto *attribute       = vertexDesc.attributes[attr.location];
                attribute.format      = ToMetalVertexFormat(attr.format);
                attribute.offset      = attr.offset;
                attribute.bufferIndex = METAL_VERTEX_BUFFER_SLOT_BASE + attr.binding;
            }
            pipelineDesc.vertexDescriptor = vertexDesc;
        }

        NSError *error          = nil;
        auto    *nativePipeline = [metalDevice newRenderPipelineStateWithDescriptor:pipelineDesc error:&error];
        if (nativePipeline == nil) {
            const char *message = error != nil ? [[error localizedDescription] UTF8String] : "unknown";
            LOG_E(TAG, "newRenderPipelineStateWithDescriptor failed: %s", message);
            return false;
        }

        // depth/stencil + rasterizer state are encoder-time state on Metal;
        // bake them into objects/values applied by BindPipeline
        if (desc.state != nullptr) {
            const auto &ds              = desc.state->depthStencil;
            auto       *dsDesc          = [[MTLDepthStencilDescriptor alloc] init];
            dsDesc.depthCompareFunction = ds.depthTest ? ToMetalCompare(ds.compareOp) : MTLCompareFunctionAlways;
            dsDesc.depthWriteEnabled    = ds.depthWrite;
            if (ds.stencilTest) {
                dsDesc.frontFaceStencil = ToMetalStencilDescriptor(ds.front);
                dsDesc.backFaceStencil  = ToMetalStencilDescriptor(ds.back);
                // MTLDepthStencilDescriptor copies the stencil descriptors
            }
            auto *dsState = [metalDevice newDepthStencilStateWithDescriptor:dsDesc];
            if (dsState == nil) {
                LOG_E(TAG, "newDepthStencilStateWithDescriptor failed");
                return false;
            }
            depthStencilState = (__bridge_retained void *)dsState;
            stencilRefFront   = ds.front.reference;
            stencilRefBack    = ds.back.reference;

            const auto &rs          = desc.state->rasterState;
            cullMode                = rs.cullMode;
            frontFace               = rs.frontFace;
            polygonMode             = rs.polygonMode;
            depthClampEnable        = rs.depthClampEnable;
            depthBiasEnable         = rs.depthBiasEnable;
            depthBiasConstantFactor = rs.depthBiasConstantFactor;
            depthBiasClamp          = rs.depthBiasClamp;
            depthBiasSlopeFactor    = rs.depthBiasSlopeFactor;
            topology                = desc.state->inputAssembly.topology;
        }

        shader   = static_cast<MetalShader *>(desc.shader);
        pipeline = (__bridge_retained void *)nativePipeline;
        return true;
    }

    MetalComputePipeline::MetalComputePipeline(MetalDevice &dev) : device(dev)
    {
    }

    MetalComputePipeline::~MetalComputePipeline()
    {
        if (pipeline != nullptr) {
            (void)(__bridge_transfer id<MTLComputePipelineState>)pipeline;
            pipeline = nullptr;
        }
    }

    bool MetalComputePipeline::Init(const Descriptor &desc)
    {
        if (!desc.cs || desc.cs->GetDevice() != &device)
            return false;
        auto *metalDevice = (__bridge id<MTLDevice>)device.GetNativeDevice();
        auto *shader      = desc.cs != nullptr ? static_cast<MetalShader *>(desc.cs) : nullptr;
        if (metalDevice == nil || shader == nullptr || shader->GetComputeFunction() == nullptr) {
            LOG_E(TAG, "compute pipeline requires a valid compute shader");
            return false;
        }

        NSError                      *error      = nil;
        MTLComputePipelineReflection *reflection = nil;
        auto                         *nativePipeline =
            [metalDevice newComputePipelineStateWithFunction:(__bridge id<MTLFunction>)shader->GetComputeFunction()->GetNativeHandle()
                                                     options:MTLPipelineOptionArgumentInfo | MTLPipelineOptionBufferTypeInfo
                                                  reflection:&reflection
                                                       error:&error];
        if (nativePipeline == nil) {
            const char *message = error != nil ? [[error localizedDescription] UTF8String] : "unknown";
            LOG_E(TAG, "newComputePipelineStateWithFunction failed: %s", message);
            return false;
        }

        hasBufferReflection = reflection != nil;
        for (MTLArgument *argument in reflection.arguments) {
            if (argument.type != MTLArgumentTypeBuffer || !argument.active)
                continue;
            if (!argument.bufferAlignment)
                hasBufferReflection = false;
            if (argument.index >= bufferAlignments.size())
                bufferAlignments.resize(argument.index + 1);
            bufferAlignments[argument.index] = argument.bufferAlignment;
        }

        // MSL binaries do not carry numthreads; the shader compiler captures it
        // from slang entry-point reflection
        const auto &refl = shader->GetReflection();
        if (refl.threadGroupSize[0] > 0) {
            threadGroupSize[0] = refl.threadGroupSize[0];
            threadGroupSize[1] = refl.threadGroupSize[1];
            threadGroupSize[2] = refl.threadGroupSize[2];
        } else {
            LOG_W(TAG, "compute shader reflection has no thread group size, fallback to (1,1,1)");
        }

        this->shader = shader;
        pipeline     = (__bridge_retained void *)nativePipeline;
        return true;
    }

} // namespace sky::aurora
