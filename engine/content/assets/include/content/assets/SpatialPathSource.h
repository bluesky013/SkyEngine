//
// Created on 2026/12/02.
//

#pragma once

#include <core/math/SpatialPath.h>
#include <string_view>

namespace sky {
    class SerializationContext;
}
namespace sky::content {
    struct SpatialControlPoint {
        double x = 0, y = 0, z = 0;
    };
    struct SpatialSegmentDescription {
        std::string         label;
        path::SegmentKind   kind = path::SegmentKind::LINEAR;
        SpatialControlPoint start, handleOut, handleIn, end;
    };
    struct SpatialPathSource {
        uint32_t                               schema = 1;
        path::SpatialPath                      path;
        std::vector<std::string>               labels;
        bool                                   GetClosed() const;
        void                                   SetClosed(bool value);
        std::vector<SpatialSegmentDescription> GetSegments() const;
        void                                   SetSegments(const std::vector<SpatialSegmentDescription> &value);
    };
    bool ParseSpatialPathSource(std::string_view text, SpatialPathSource &output, std::string &error);
    bool WriteSpatialPathSource(const SpatialPathSource &source, std::string &output, std::string &error);
    void RegisterSpatialPathSource(SerializationContext *context);
} // namespace sky::content
