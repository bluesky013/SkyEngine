#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/rhi/VertexSemantic.h>

#include <core/archive/MemoryStreamArchive.h>

#include <cmath>
#include <cstring>
#include <unordered_set>

namespace sky::aurora {
    namespace {
        bool FiniteBounds(const AABB &bounds)
        {
            for (uint32_t axis = 0; axis < 3; ++axis) {
                if (!std::isfinite(bounds.min[axis]) || !std::isfinite(bounds.max[axis]) || bounds.min[axis] > bounds.max[axis]) {
                    return false;
                }
            }
            return true;
        }
        bool ReadName(BinaryInputArchive &archive, std::string &name)
        {
            uint32_t size = 0;
            archive.LoadValue(size);
            if (!archive.IsValid() || size == 0 || size > 4096) {
                return false;
            }
            name.resize(size);
            archive.LoadValue(name.data(), size);
            return archive.IsValid() && name.find('\0') == std::string::npos;
        }
    } // namespace
    SkinStatus MeshAssetData::Validate() const
    {
        if (version != CURRENT_VERSION) {
            return {SkinError::UnsupportedVersion, "Mesh v6 or older requires recook for local texel-density inputs"};
        }
        if (!vertexCount || vertexCount > 16U * 1024U * 1024U || !vertexStride || vertexStride > 256 ||
            vertexSize != uint64_t(vertexCount) * vertexStride || vertexOffset > UINT64_MAX - vertexSize || !indexCount || indexCount % 3 ||
            (indexType != uint32_t(IndexType::U16) && indexType != uint32_t(IndexType::U32)) ||
            indexSize != uint64_t(indexCount) * (indexType == uint32_t(IndexType::U16) ? 2 : 4) || indexOffset > UINT64_MAX - indexSize ||
            attributes.empty() || attributes.size() > 16 || subMeshes.empty() || subMeshes.size() > 8192 || materials.size() > 8192 ||
            !FiniteBounds(bounds.ToAABB()) || !std::isfinite(bounds.radius) || bounds.radius < 0) {
            return {SkinError::InvalidData, "Mesh header ranges or bounds are invalid"};
        }
        bool                         joints = false, weights = false, position = false;
        std::unordered_set<uint16_t> semantics;
        for (const auto &attribute : attributes) {
            if (attribute.offset >= vertexStride || !semantics.insert(uint16_t(attribute.semantic) * 256 + attribute.semanticIndex).second) {
                return {SkinError::InvalidData, "Mesh attributes are duplicated or exceed the vertex stride"};
            }
            const auto semantic = static_cast<VertexSemantic>(attribute.semantic);
            position |= semantic == VertexSemantic::POSITION;
            joints |= semantic == VertexSemantic::JOINTS;
            weights |= semantic == VertexSemantic::WEIGHTS;
            if ((semantic == VertexSemantic::JOINTS && (attribute.format != uint32_t(Format::U_RGBA8) || vertexStride - attribute.offset < 4)) ||
                (semantic == VertexSemantic::WEIGHTS && (attribute.format != uint32_t(Format::F_RGBA32) || vertexStride - attribute.offset < 16))) {
                return {SkinError::InvalidData, "Skin streams require integer U_RGBA8 slots and F_RGBA32 weights"};
            }
        }
        if (!position || joints != weights || joints != HasSkinInputs() || skinInput.slots.size() > 256 ||
            slotBounds.size() != skinInput.slots.size() || (joints && !skinInput.modelSpaceSignature)) {
            return {SkinError::InvalidData, "Mesh Skin input layout is inconsistent"};
        }
        std::unordered_set<std::string> slots;
        for (size_t i = 0; i < skinInput.slots.size(); ++i) {
            const auto &slot = skinInput.slots[i];
            if (slot.empty() || slot.size() > 4096 || slot.find('\0') != std::string::npos || !slots.insert(slot).second ||
                (slotBounds[i].occupied && !FiniteBounds(slotBounds[i].bounds))) {
                return {SkinError::InvalidData, "Mesh has invalid Skin slot identities or bounds"};
            }
        }
        uint64_t end = 0;
        for (const auto &sub : subMeshes) {
            if (sub.indexOffset != end || !sub.indexCount || sub.indexCount % 3 || sub.indexCount > indexCount - end ||
                (!materials.empty() && sub.materialIndex >= materials.size()) ||
                (sub.densityValid &&
                 (!std::isfinite(sub.uvArea) || sub.uvArea < 0.0F || !std::isfinite(sub.localSurfaceArea) || sub.localSurfaceArea <= 0.0F))) {
                return {SkinError::InvalidData, "Mesh submesh ranges or density inputs are invalid"};
            }
            end += sub.indexCount;
        }
        if (end != indexCount) {
            return {SkinError::InvalidData, "Mesh submeshes do not cover the index stream"};
        }
        return {};
    }
    void MeshAssetData::Save(BinaryOutputArchive &ar) const
    {
        ar.SaveValue(version);
        ar.SaveValue(vertexOffset);
        ar.SaveValue(vertexSize);
        ar.SaveValue(vertexStride);
        ar.SaveValue(vertexCount);
        ar.SaveValue(uint32_t(attributes.size()));
        for (const auto &value : attributes) {
            ar.SaveValue(value.semantic);
            ar.SaveValue(value.semanticIndex);
            ar.SaveValue(value.format);
            ar.SaveValue(value.offset);
        }
        ar.SaveValue(indexOffset);
        ar.SaveValue(indexSize);
        ar.SaveValue(indexCount);
        ar.SaveValue(indexType);
        ar.SaveValue(skinInput.modelSpaceSignature);
        ar.SaveValue(uint32_t(skinInput.slots.size()));
        for (size_t slot = 0; slot < skinInput.slots.size(); ++slot) {
            ar.SaveValue(skinInput.slots[slot]);
            const auto box = slot < slotBounds.size() ? slotBounds[slot] : MeshSkinSlotBounds{};
            ar.SaveValue(uint8_t(box.occupied));
            ar.SaveValue(box.bounds.min);
            ar.SaveValue(box.bounds.max);
        }
        ar.SaveValue(uint32_t(subMeshes.size()));
        for (const auto &value : subMeshes) {
            ar.SaveValue(value.indexOffset);
            ar.SaveValue(value.indexCount);
            ar.SaveValue(value.materialIndex);
            ar.SaveValue(value.uvArea);
            ar.SaveValue(value.localSurfaceArea);
            ar.SaveValue(uint8_t(value.densityValid));
        }
        ar.SaveValue(uint32_t(materials.size()));
        for (const auto &value : materials) {
            ar.SaveValue(value);
        }
        ar.SaveValue(bounds.center);
        ar.SaveValue(bounds.extent);
        ar.SaveValue(bounds.radius);
    }
    void MeshAssetData::Load(BinaryInputArchive &ar)
    {
        clear();
        validation = {SkinError::InvalidData, "truncated or invalid Mesh v7 header"};
        ar.LoadValue(version);
        if (!ar.IsValid() || version != CURRENT_VERSION) {
            validation = {SkinError::UnsupportedVersion, "Mesh product requires recook: expected v7 with local texel-density inputs"};
            LOG_E("AuroraMeshAsset", "%s", validation.message.c_str());
            return;
        }
        ar.LoadValue(vertexOffset);
        ar.LoadValue(vertexSize);
        ar.LoadValue(vertexStride);
        ar.LoadValue(vertexCount);
        uint32_t count = 0;
        ar.LoadValue(count);
        if (!ar.IsValid() || count > 16) {
            return;
        }
        attributes.resize(count);
        for (auto &value : attributes) {
            ar.LoadValue(value.semantic);
            ar.LoadValue(value.semanticIndex);
            ar.LoadValue(value.format);
            ar.LoadValue(value.offset);
        }
        ar.LoadValue(indexOffset);
        ar.LoadValue(indexSize);
        ar.LoadValue(indexCount);
        ar.LoadValue(indexType);
        ar.LoadValue(skinInput.modelSpaceSignature);
        ar.LoadValue(count);
        if (!ar.IsValid() || count > 256) {
            return;
        }
        skinInput.slots.resize(count);
        slotBounds.resize(count);
        for (size_t slot = 0; slot < count; ++slot) {
            if (!ReadName(ar, skinInput.slots[slot])) {
                return;
            }
            uint8_t occupied = 0;
            ar.LoadValue(occupied);
            if (occupied > 1) {
                return;
            }
            slotBounds[slot].occupied = occupied != 0;
            ar.LoadValue(slotBounds[slot].bounds.min);
            ar.LoadValue(slotBounds[slot].bounds.max);
        }
        ar.LoadValue(count);
        if (!ar.IsValid() || count > 8192) {
            return;
        }
        subMeshes.resize(count);
        for (auto &value : subMeshes) {
            ar.LoadValue(value.indexOffset);
            ar.LoadValue(value.indexCount);
            ar.LoadValue(value.materialIndex);
            ar.LoadValue(value.uvArea);
            ar.LoadValue(value.localSurfaceArea);
            uint8_t densityValid = 0;
            ar.LoadValue(densityValid);
            if (densityValid > 1) {
                return;
            }
            value.densityValid = densityValid != 0;
        }
        ar.LoadValue(count);
        if (!ar.IsValid() || count > 8192) {
            return;
        }
        materials.resize(count);
        for (auto &value : materials) {
            ar.LoadValue(value);
        }
        ar.LoadValue(bounds.center);
        ar.LoadValue(bounds.extent);
        ar.LoadValue(bounds.radius);
        if (ar.IsValid()) {
            validation = Validate();
        }
    }
    void MeshAssetData::clear()
    {
        *this = MeshAssetData{};
    }
} // namespace sky::aurora

namespace sky {
    namespace {
        uint32_t TransientAttributeSize(uint32_t format)
        {
            using aurora::Format;
            switch (format) {
            case uint32_t(Format::F_R32): return 4;
            case uint32_t(Format::F_RG32): return 8;
            case uint32_t(Format::F_RGB32): return 12;
            case uint32_t(Format::F_RGBA32): return 16;
            case uint32_t(Format::U_RGBA8): return 4;
            default: return 0;
            }
        }
    } // namespace
    ProductStatus
    AssetTraits<aurora::Mesh>::ValidateTransient(const DataType &data, std::span<const uint8_t> bulk, std::vector<AssetProductReference> &references)
    {
        using namespace aurora;
        std::vector<AssetProductReference> candidate;
        if (const auto status = ValidateTransientMetadata(data, bulk.size(), candidate); !status) {
            return status;
        }
        for (const auto &attribute : data.attributes) {
            if (attribute.format == uint32_t(Format::U_RGBA8)) {
                continue;
            }
            const auto size = TransientAttributeSize(attribute.format);
            for (uint32_t vertex = 0; vertex < data.vertexCount; ++vertex) {
                const auto *bytes = bulk.data() + data.vertexOffset + uint64_t(vertex) * data.vertexStride + attribute.offset;
                for (uint32_t offset = 0; offset < size; offset += sizeof(float)) {
                    float value = 0;
                    std::memcpy(&value, bytes + offset, sizeof(value));
                    if (!std::isfinite(value)) {
                        return {ProductError::InvalidData, "Transient Mesh vertex values must be finite"};
                    }
                }
            }
        }
        for (uint32_t i = 0; i < data.indexCount; ++i) {
            uint32_t index = 0;
            if (data.indexType == uint32_t(IndexType::U16)) {
                uint16_t value = 0;
                std::memcpy(&value, bulk.data() + data.indexOffset + uint64_t(i) * sizeof(value), sizeof(value));
                index = value;
            } else {
                std::memcpy(&index, bulk.data() + data.indexOffset + uint64_t(i) * sizeof(index), sizeof(index));
            }
            if (index >= data.vertexCount) {
                return {ProductError::InvalidData, "Transient Mesh index exceeds the vertex count"};
            }
        }
        references = std::move(candidate);
        return {};
    }
    ProductStatus
    AssetTraits<aurora::Mesh>::ValidateTransientMetadata(const DataType &data, uint64_t bulkSize, std::vector<AssetProductReference> &references)
    {
        using namespace aurora;
        if (const auto status = data.Validate(); !status) {
            return {ProductError::InvalidData, status.message};
        }
        if (data.HasSkinInputs()) {
            return {ProductError::Unsupported, "Transient Mesh currently supports static geometry only"};
        }
        if (data.vertexOffset > bulkSize || data.vertexSize > bulkSize - data.vertexOffset || data.indexOffset > bulkSize ||
            data.indexSize > bulkSize - data.indexOffset ||
            (data.vertexOffset < data.indexOffset + data.indexSize && data.indexOffset < data.vertexOffset + data.vertexSize)) {
            return {ProductError::InvalidData, "Transient Mesh vertex/index ranges exceed or overlap the owned bulk"};
        }
        bool position = false;
        for (const auto &attribute : data.attributes) {
            const auto size = TransientAttributeSize(attribute.format);
            if (!size) {
                return {ProductError::Unsupported, "Transient Mesh vertex format is unsupported"};
            }
            if (attribute.semantic >= kVertexSemanticCount || attribute.reserved || attribute.offset > data.vertexStride ||
                size > data.vertexStride - attribute.offset) {
                return {ProductError::InvalidData, "Transient Mesh attribute semantic or byte range is invalid"};
            }
            const auto semantic = static_cast<VertexSemantic>(attribute.semantic);
            if ((semantic == VertexSemantic::UV1 || semantic == VertexSemantic::UV2 || semantic == VertexSemantic::UV3 ||
                 semantic == VertexSemantic::UV4) &&
                attribute.semanticIndex) {
                return {ProductError::InvalidData, "Transient Mesh UV channels require semantic index zero"};
            }
            position |= semantic == VertexSemantic::POSITION && attribute.semanticIndex == 0 && attribute.format == uint32_t(Format::F_RGB32);
        }
        if (!position) {
            return {ProductError::InvalidData, "Transient Mesh requires float3 POSITION with semantic index zero"};
        }
        std::vector<AssetProductReference> candidate;
        for (const auto &material : data.materials) {
            if (!material) {
                return {ProductError::InvalidData, "Transient Mesh material slots require nonzero UUIDs"};
            }
            candidate.push_back({material, std::string(AssetTraits<Material>::ASSET_TYPE)});
        }
        references = std::move(candidate);
        return {};
    }
    ProductStatus AssetTraits<aurora::Mesh>::TransientBulkKey(const DataType &data, std::vector<uint8_t> &out)
    {
        if (!data.vertexData.empty() || !data.indexData.empty())
            return {ProductError::Unsupported, "Unpacked Mesh scratch cannot reuse bulk validation"};
        if (const auto status = data.Validate(); !status)
            return {ProductError::InvalidData, status.message};
        DataType geometry = data;
        geometry.materials.clear();
        OMemoryArchive      bytes;
        BinaryOutputArchive archive(bytes);
        geometry.Save(archive);
        if (!archive.IsValid() || !bytes.Size() || bytes.Size() > 1024 * 1024)
            return {ProductError::InvalidData, "Mesh bulk validation metadata cannot be encoded within budget"};
        const auto *begin = reinterpret_cast<const uint8_t *>(bytes.Data());
        out.assign(begin, begin + bytes.Size());
        return {};
    }
} // namespace sky
