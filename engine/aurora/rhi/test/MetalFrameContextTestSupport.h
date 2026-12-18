#pragma once

#include "AuroraTestHelper.h"
#include "ShaderArtifactTestHelper.h"

#include <algorithm>
#include <array>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rdg/DirectFrameContext.h>
#include <aurora/rdg/FrameBindings.h>
#include <aurora/rdg/FrozenFrameGraph.h>
#include <aurora/rhi/Encoder.h>
#include <aurora/rhi/Shader.h>
#include <aurora/rhi/SubmitInfo.h>
#include <bit>
#include <chrono>
#include <core/archive/BinaryData.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(SKY_PLATFORM_MACOS) || defined(SKY_PLATFORM_IOS)
    #include "rdg/MetalFrameCompiler.h"
    #include <MetalDevice.h>
#endif

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

#if defined(SKY_PLATFORM_MACOS) || defined(SKY_PLATFORM_IOS)
namespace sky::aurora::test {
    inline constexpr uint32_t kSize    = 8;
    inline constexpr uint64_t kGraphId = 1;

    inline std::shared_ptr<const FrozenFrameGraph>
    BuildClearReadbackGraph(const ImagePtr &image, const Image::Descriptor &imageDesc, const BufferPtr &readback)
    {
        FrameGraphData data;

        FrameGraphBuffer buffer;
        buffer.buffer  = readback;
        buffer.size    = kSize * kSize * 4;
        buffer.initial = CopyBufferState::COMMON;
        buffer.final   = CopyBufferState::HOST_READ;
        data.buffers.push_back(buffer);

        FrameGraphImage target;
        target.image      = FrameImageReference(image);
        target.descriptor = imageDesc;
        target.initial    = ImageLayout::UNDEFINED;
        target.final      = ImageLayout::TRANSFER_SRC;
        data.images.push_back(target);

        FrameRasterPass clear;
        clear.color = GraphImageHandle{kGraphId, 0};
        clear.load  = LoadOp::CLEAR;
        clear.clear = ClearValue(0.25f, 0.5f, 0.75f, 1.0f);
        data.passes.push_back(clear);

        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraphId, 0};
        copy.image                  = GraphImageHandle{kGraphId, 0};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);

        data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, kSize * kSize * 4});
        return std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    }

    inline ShaderPtr MakeMetalFixtureShader(Device *device, const char *source, ShaderReflection reflection, bool graphics)
    {
        std::vector<ShaderBindingPolicy> policies;
        for (auto &resource : reflection.resources) {
            resource.declarationOwner = "rhi-test/metal-frame-context";
            if (resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC || resource.type == ShaderResourceType::STORAGE_BUFFER_DYNAMIC) {
                policies.push_back({resource.set, resource.binding, resource.type});
                resource.type = resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC ? ShaderResourceType::UNIFORM_BUFFER
                                                                                            : ShaderResourceType::STORAGE_BUFFER;
            }
        }
        reflection.declarations   = reflection.resources;
        reflection.declaredBlocks = reflection.blocks;
        auto makeFunction         = [&](ShaderStageFlagBit stage, const char *entry) {
            auto target = reflection;
            std::erase_if(target.resources, [&](const auto &resource) { return !resource.stages.TestBit(stage); });
            for (auto &resource : target.resources)
                resource.stages = stage;
            std::erase_if(target.blocks, [&](const auto &block) {
                return std::none_of(target.resources.begin(), target.resources.end(),
                                            [&](const auto &resource) { return resource.set == block.set && resource.binding == block.binding; });
            });
            std::erase_if(target.nativeBindings, [&](const auto &binding) { return binding.stage != stage; });
            const auto *bytes    = reinterpret_cast<const uint8_t *>(source);
            auto        artifact = MakeTestShaderArtifact(ShaderTarget::MSL, stage, {bytes, std::strlen(source)}, entry, std::move(target));
            if (!artifact)
                return ShaderFunctionPtr{};
            ShaderFunction::Descriptor descriptor{};
            descriptor.stage    = stage;
            descriptor.artifact = std::move(artifact);
            return ShaderFunctionPtr(device->CreateShaderFunction(descriptor));
        };
        auto first    = makeFunction(graphics ? ShaderStageFlagBit::VS : ShaderStageFlagBit::CS, graphics ? "VSMain" : "CSMain");
        auto fragment = graphics ? makeFunction(ShaderStageFlagBit::FS, "FSMain") : ShaderFunctionPtr{};
        if (!first || (graphics && !fragment))
            return {};
        ShaderReflection program;
        std::string      error;
        if (!MergeShaderReflections(first->GetArtifact()->reflection, program, error) ||
            (fragment && !MergeShaderReflections(fragment->GetArtifact()->reflection, program, error)))
            return {};
        for (const auto &policy : policies) {
            const auto found = std::find_if(program.resources.begin(), program.resources.end(),
                                            [&](const auto &resource) { return resource.set == policy.set && resource.binding == policy.binding; });
            if (found == program.resources.end())
                return {};
            found->type = policy.type;
        }
        Shader::Descriptor descriptor{};
        if (graphics) {
            descriptor.vs = first.Get();
            descriptor.ps = fragment.Get();
        } else
            descriptor.cs = first.Get();
        descriptor.reflection      = &program;
        descriptor.bindingPolicies = std::move(policies);
        return ShaderPtr(device->CreateShader(descriptor));
    }

    inline ShaderBlockLayout FixtureUniformBlock(uint32_t set, uint32_t binding, const char *name, bool vector)
    {
        ShaderBlockLayout block;
        block.name       = name;
        block.structName = vector ? "float4" : "Params";
        block.set        = set;
        block.binding    = binding;
        block.size       = vector ? 16 : 4;
        block.alignment  = vector ? 16 : 4;
        ShaderBlockMember member;
        member.name       = vector ? "color" : "value";
        member.size       = block.size;
        member.alignment  = block.alignment;
        member.scalarType = vector ? ShaderScalarType::FLOAT : ShaderScalarType::UINT;
        member.kind       = vector ? ShaderTypeKind::VECTOR : ShaderTypeKind::SCALAR;
        member.cols       = vector ? 4 : 1;
        block.members.push_back(member);
        return block;
    }

    inline ShaderPtr MakeFullscreenShader(Device *device, const char *fragmentSource = nullptr, const ShaderReflection *reflectionOverride = nullptr)
    {
        const char *source = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; };
vertex VOut VSMain(uint vid [[vertex_id]]) {
    const float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    VOut out;
    out.position = float4(positions[vid], 0.0, 1.0);
    return out;
}
fragment float4 FSMain(VOut in [[stage_in]]) {
    return float4(0.0, 1.0, 0.0, 1.0);
}
)MSL";
        if (fragmentSource != nullptr)
            source = fragmentSource;

        return MakeMetalFixtureShader(device, source, reflectionOverride ? *reflectionOverride : ShaderReflection{}, true);
    }

    inline bool WaitForCompletion(DeviceFrameContext &context)
    {
        for (uint32_t i = 0; i < 2000; ++i) {
            std::array<FrameCompletion, 1> completion{};
            if (context.PollCompleted(completion) != 0)
                return completion[0].status == FrameCompletionStatus::COMPLETE;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
} // namespace sky::aurora::test


#endif
