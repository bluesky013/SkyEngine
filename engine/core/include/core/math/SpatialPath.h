//
// Created on 2026/12/02.
//

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sky::path {
    using Point = std::array<double, 3>;
    enum class SegmentKind : uint8_t { LINEAR, BEZIER, END };
    struct Segment {
        SegmentKind          kind = SegmentKind::LINEAR;
        std::array<Point, 4> control{};
    };
    struct SpatialPath {
        std::vector<Segment> segments;
        bool                 closed = false;
    };
    struct SamplingOptions {
        double   absoluteLengthError = .001;
        double   relativeLengthError = .00001;
        double   chordError          = .005;
        double   maxTangentAngle     = .05235987755982989;
        double   maxStep             = 2.;
        uint32_t maxSamples          = 8192;
        uint32_t maxDepth            = 20;
    };
    struct PathSample {
        Point    position{}, tangent{};
        double   distance = 0, parameter = 0;
        uint32_t segment = 0;
    };
    struct PathFrame {
        Point    position{}, tangent{}, normal{}, binormal{};
        double   distance = 0, parameter = 0;
        uint32_t segment = 0;
    };
    bool Validate(const SpatialPath &path, std::string &error);
    bool Evaluate(const Segment &segment, double parameter, PathSample &output, std::string &error);
    bool Curvature(const Segment &segment, double parameter, double &output, std::string &error);

    class PathSampler {
    public:
        // Failed rebuilds preserve the previous sampler. Successful samples never extrapolate.
        bool                           Build(const SpatialPath &path, const SamplingOptions &options, std::string &error);
        bool                           Sample(double distance, PathSample &output, std::string &error) const;
        bool                           SampleFrame(double distance, PathFrame &output, std::string &error) const;
        double                         Length() const;
        double                         MaxCurvature() const;
        const std::vector<PathSample> &Knots() const;

    private:
        SpatialPath             path;
        std::vector<PathSample> knots;
        std::vector<Point>      knotNormals;
        double                  maxCurvature = 0;
    };
} // namespace sky::path
