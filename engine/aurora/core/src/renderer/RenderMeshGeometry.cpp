//
// Created on 2026/11/28.
//

#include <aurora/renderer/RenderMeshGeometry.h>

#include <algorithm>
#include <aurora/renderer/RenderResourceTypes.h>
#include <cmath>
#include <core/shapes/TriangleMesh.h>
#include <cstring>

namespace sky::aurora {
    std::variant<RendererError, std::shared_ptr<const TriangleMesh>> DecodeRenderMeshGeometry(const RenderResourcePayload &payload,
                                                                                              uint32_t                     maxTriangles)
    {
        const auto invalid = [](const char *message) { return RendererError{RendererErrorCode::INVALID_ARGUMENT, message}; };
        if (!payload.mesh || payload.mesh->lods.empty() || !maxTriangles)
            return invalid("Triangle decoding requires a mesh, LOD zero and a nonzero budget");
        const auto                  &mesh     = *payload.mesh;
        const RasterVertexAttribute *position = nullptr;
        for (const auto &attribute : mesh.attributes) {
            if (attribute.semantic == "POSITION" && attribute.semanticIndex == 0) {
                if (position)
                    return invalid("Triangle mesh has duplicate position inputs");
                position = &attribute;
            }
        }
        if (!position || position->format != Format::F_RGB32 || position->binding >= mesh.streams.size())
            return RendererError{RendererErrorCode::UNSUPPORTED, "Triangle queries require F_RGB32 positions"};
        const auto &stream = mesh.streams[position->binding];
        if (stream.rate != VertexInputRate::PER_VERTEX)
            return RendererError{RendererErrorCode::UNSUPPORTED, "Triangle queries require per-vertex positions"};
        if (stream.stride < sizeof(Vector3) || position->offset > stream.stride - sizeof(Vector3) || stream.offset > payload.bytes.size() ||
            stream.size > payload.bytes.size() - stream.offset || stream.size % stream.stride)
            return invalid("Triangle position stream exceeds its owned bytes");
        const auto &lod = mesh.lods.front();
        if (lod.type != IndexType::U16 && lod.type != IndexType::U32)
            return RendererError{RendererErrorCode::UNSUPPORTED, "Triangle queries require U16 or U32 indices"};
        const uint64_t indexSize = lod.type == IndexType::U16 ? 2 : 4;
        if (lod.offset > payload.bytes.size() || lod.size > payload.bytes.size() - lod.offset || lod.size % indexSize)
            return invalid("Triangle index stream exceeds its owned bytes");
        const auto sections = lod.sections.empty() ? std::span<const CmdDrawIndexed>{&lod.command, 1} : std::span<const CmdDrawIndexed>{lod.sections};
        uint64_t   total    = 0;
        for (const auto &command : sections) {
            if (command.indexCount % 3 || command.firstIndex > lod.size / indexSize || command.indexCount > lod.size / indexSize - command.firstIndex)
                return invalid("Triangle section exceeds its index stream");
            if (command.instanceCount != 1 || command.firstInstance != 0)
                return RendererError{RendererErrorCode::UNSUPPORTED, "Triangle queries require explicit single instances"};
            total += command.indexCount / 3;
            if (total > maxTriangles || total > UINT32_MAX / 3)
                return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Triangle decoding exceeds its geometry budget"};
        }
        auto result = std::make_shared<TriangleMesh>();
        result->position.resize(static_cast<size_t>(total) * 3 * sizeof(Vector3));
        result->indexRaw.resize(static_cast<size_t>(total) * 3 * sizeof(uint32_t));
        uint32_t first = 0;
        for (const auto &command : sections) {
            AABB bounds;
            for (uint32_t index = 0; index < command.indexCount; index += 3) {
                for (uint32_t corner = 0; corner < 3; ++corner) {
                    uint32_t raw = 0;
                    std::memcpy(&raw, payload.bytes.data() + lod.offset + (uint64_t(command.firstIndex) + index + corner) * indexSize, indexSize);
                    const int64_t vertex = int64_t(raw) + command.vertexOffset;
                    if (vertex < 0 || uint64_t(vertex) >= stream.size / stream.stride)
                        return invalid("Triangle vertex index exceeds its position stream");
                    Vector3 point;
                    std::memcpy(&point, payload.bytes.data() + stream.offset + uint64_t(vertex) * stream.stride + position->offset, sizeof(point));
                    if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
                        return invalid("Triangle positions must be finite");
                    const uint32_t local       = index + corner;
                    const uint64_t destination = uint64_t(first) + local;
                    std::memcpy(result->position.data() + destination * sizeof(Vector3), &point, sizeof(point));
                    std::memcpy(result->indexRaw.data() + destination * sizeof(uint32_t), &local, sizeof(local));
                    if (!local)
                        bounds = {point, point};
                    else
                        for (uint32_t axis = 0; axis < 3; ++axis) {
                            bounds.min.v[axis] = std::min(bounds.min.v[axis], point.v[axis]);
                            bounds.max.v[axis] = std::max(bounds.max.v[axis], point.v[axis]);
                        }
                }
            }
            result->AddView(first, command.indexCount, first, command.indexCount, bounds);
            first += command.indexCount;
        }
        return std::shared_ptr<const TriangleMesh>(std::move(result));
    }
} // namespace sky::aurora
