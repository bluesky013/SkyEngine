#pragma once

#include <aurora/rdg/FrozenFrameGraph.h>

namespace sky::aurora {
    class FrameGraphServices;
    // Borrowed shared schema and graph handles are valid only during this frame's composition.
    class PassResourceBindings {
    public:
        explicit PassResourceBindings(const ShaderReflection &schema);
        PassResourceBindings(ShaderReflection &&) = delete;
        FrameOperationResult UniformData(ShaderResourceSlot<ShaderResourceType::UNIFORM_BUFFER> slot,
                                         const ShaderCpuSchema                                 &cpu,
                                         std::span<const std::byte>                             bytes,
                                         ShaderResourceType                                     type = ShaderResourceType::UNIFORM_BUFFER);
        template <class T>
        FrameOperationResult UniformData(ShaderUniformSlot<T> slot, const T &value, ShaderResourceType type = ShaderResourceType::UNIFORM_BUFFER)
        {
            static_assert(std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>);
            static const uint64_t kFingerprint = ShaderCpuSchemaFingerprint(T::Schema());
            return UniformDataStatic(slot, T::Schema(), kFingerprint, std::as_bytes(std::span{&value, 1}), type);
        }
        FrameOperationResult Data(Name name, const ShaderDataValue &value);
        FrameOperationResult Image(Name name, GraphImageHandle image, RasterImageView view = {});
        // Unified pixel-local attachment fetch: binds as INPUT_ATTACHMENT or SAMPLED_IMAGE matching active shader reflection.
        FrameOperationResult Fetch(Name name, GraphImageHandle image, RasterAttachmentView view = {});
        FrameOperationResult Sampler(Name name, SamplerPtr sampler);
        FrameOperationResult Uniform(ShaderResourceSlot<ShaderResourceType::UNIFORM_BUFFER> slot,
                                     RasterBufferRange                                      range,
                                     ShaderResourceType                                     type          = ShaderResourceType::UNIFORM_BUFFER,
                                     uint32_t                                               dynamicOffset = 0);
        FrameOperationResult Image(ShaderResourceSlot<ShaderResourceType::SAMPLED_IMAGE> slot, GraphImageHandle image, RasterImageView view = {});
        FrameOperationResult Fetch(ShaderResourceSlot<ShaderResourceType::INPUT_ATTACHMENT> slot,
                                   GraphImageHandle                                         image,
                                   RasterAttachmentView                                     view = {});
        FrameOperationResult Fetch(ShaderResourceSlot<ShaderResourceType::SAMPLED_IMAGE> slot,
                                   GraphImageHandle                                      image,
                                   RasterAttachmentView                                  view = {});
        FrameOperationResult Sampler(ShaderResourceSlot<ShaderResourceType::SAMPLER> slot, SamplerPtr sampler);
        FrameOperationResult Storage(ShaderResourceSlot<ShaderResourceType::STORAGE_BUFFER> slot, RasterBufferRange range);
        // Validate all groups before replacing the draw's bindings; unused declarations need no value.
        static FrameOperationResult Apply(FrameGraphServices &context, RasterDraw &draw, std::span<const PassResourceBindings *const> groups);
        using ImageHandleRemap = GraphImageHandle (*)(GraphImageHandle, const void *) noexcept;
        static FrameOperationResult Apply(FrameGraphServices                          &context,
                                          RasterDraw                                  &draw,
                                          std::span<const PassResourceBindings *const> groups,
                                          ImageHandleRemap                             remap,
                                          const void                                  *remapUser);
        // Materializes only descriptor sets selected by setMask; unselected slots in out remain unchanged.
        static FrameOperationResult ApplySets(FrameGraphServices                          &context,
                                              const ShaderPtr                             &shader,
                                              uint32_t                                     setMask,
                                              std::span<const PassResourceBindings *const> groups,
                                              FrameBindingGroups                          &out);

    private:
        struct UniformValue {
            RasterUniformBinding binding;
            ShaderResourceType   type;
        };
        struct CpuUniformValue {
            uint32_t                set = 0, binding = 0;
            ShaderResourceType      type              = ShaderResourceType::UNIFORM_BUFFER;
            const ShaderCpuSchema  *borrowedSchema    = nullptr;
            uint64_t                schemaFingerprint = 0;
            ShaderCpuSchema         ownedSchema;
            std::vector<std::byte>  bytes;
            const ShaderCpuSchema &Schema() const noexcept
            {
                return borrowedSchema ? *borrowedSchema : ownedSchema;
            }
        };
        struct NamedImageValue {
            Name             name;
            GraphImageHandle image;
            RasterImageView  view;
        };
        struct NamedFetchValue {
            Name                 name;
            GraphImageHandle     image;
            RasterAttachmentView view;
        };
        struct NamedSamplerValue {
            Name       name;
            SamplerPtr sampler;
        };
        FrameOperationResult UniformDataStatic(ShaderResourceSlot<ShaderResourceType::UNIFORM_BUFFER> slot,
                                               const ShaderCpuSchema                                 &cpu,
                                               uint64_t                                               fingerprint,
                                               std::span<const std::byte>                             bytes,
                                               ShaderResourceType                                     type);
        static FrameOperationResult ApplyTransaction(FrameGraphServices &,
                                                     const ShaderPtr &,
                                                     uint32_t,
                                                     std::span<const PassResourceBindings *const>,
                                                     FrameBindingGroups &,
                                                     ImageHandleRemap = nullptr,
                                                     const void      * = nullptr);
        FrameOperationResult              Fail(FrameError error) const;
        std::optional<FrameError>         Check(uint32_t set, uint32_t binding, ShaderResourceType type) const;
        const ShaderReflection           &schema;
        std::vector<UniformValue>         uniforms;
        std::vector<RasterUniformBinding> storage;
        std::vector<RasterImageBinding>   images;
        std::vector<RasterImageBinding>   fetches;
        std::vector<RasterSamplerBinding> samplers;
        std::vector<CpuUniformValue>      cpuUniforms;
        std::vector<std::pair<Name, ShaderDataValue>> data;
        std::vector<NamedImageValue>                  namedImages;
        std::vector<NamedFetchValue>                  namedFetches;
        std::vector<NamedSamplerValue>                namedSamplers;
        mutable std::optional<FrameError>             failure;
    };
} // namespace sky::aurora
