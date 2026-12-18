//
// Created on 2026/12/02.
//

#include <core/math/SpatialPath.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>

namespace sky::path {
    namespace {
        Point Add(const Point &a, const Point &b)
        {
            return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
        }
        Point Sub(const Point &a, const Point &b)
        {
            return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
        }
        Point Mul(const Point &a, double b)
        {
            return {a[0] * b, a[1] * b, a[2] * b};
        }
        double Dot(const Point &a, const Point &b)
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }
        double Norm(const Point &a)
        {
            return std::sqrt(Dot(a, a));
        }
        Point Cross(const Point &a, const Point &b)
        {
            return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        }
        Point Lerp(const Point &a, const Point &b, double u)
        {
            return Add(Mul(a, 1 - u), Mul(b, u));
        }
        Point SecondDerivative(const Segment &s, double u)
        {
            if (s.kind == SegmentKind::LINEAR)
                return {0, 0, 0};
            const auto d0 = Sub(s.control[1], s.control[0]);
            const auto d1 = Sub(s.control[2], s.control[1]);
            const auto d2 = Sub(s.control[3], s.control[2]);
            return Mul(Lerp(Sub(d1, d0), Sub(d2, d1), u), 6.);
        }
        Point OrthoNormalize(const Point &v, const Point &tangent)
        {
            const auto proj = Sub(v, Mul(tangent, Dot(v, tangent)));
            const auto len  = Norm(proj);
            if (len > 1e-12)
                return Mul(proj, 1. / len);
            const Point fallback = std::abs(tangent[1]) < .9 ? Point{0, 1, 0} : Point{1, 0, 0};
            const auto  alt      = Sub(fallback, Mul(tangent, Dot(fallback, tangent)));
            return Mul(alt, 1. / Norm(alt));
        }
        // Wang et al. (2008) double-reflection parallel transport for rotation-minimizing Bishop frames.
        Point DoubleReflectNormal(const Point &p0, const Point &t0, const Point &n0, const Point &p1, const Point &t1)
        {
            const auto v1 = Sub(p1, p0);
            const auto c1 = Dot(v1, v1);
            if (c1 <= 1e-18)
                return OrthoNormalize(n0, t1);
            const auto nL = Sub(n0, Mul(v1, (2. / c1) * Dot(v1, n0)));
            const auto tL = Sub(t0, Mul(v1, (2. / c1) * Dot(v1, t0)));
            const auto v2 = Sub(t1, tL);
            const auto c2 = Dot(v2, v2);
            const auto n1 = c2 > 1e-18 ? Sub(nL, Mul(v2, (2. / c2) * Dot(v2, nL))) : nL;
            return OrthoNormalize(n1, t1);
        }
        bool Fail(std::string &error, const char *why)
        {
            error = why;
            return false;
        }
        void Raw(const Segment &s, double u, Point &p, Point &d)
        {
            if (s.kind == SegmentKind::LINEAR) {
                p = Lerp(s.control[0], s.control[3], u);
                d = Sub(s.control[3], s.control[0]);
                return;
            }
            const auto a = Lerp(s.control[0], s.control[1], u), b = Lerp(s.control[1], s.control[2], u), c = Lerp(s.control[2], s.control[3], u);
            const auto x = Lerp(a, b, u), y = Lerp(b, c, u);
            p = Lerp(x, y, u);
            d = Mul(Sub(y, x), 3.);
        }
        bool ValidSegment(const Segment &s, std::string &error)
        {
            if (s.kind >= SegmentKind::END)
                return Fail(error, "path: invalid segment kind");
            for (const auto &p : s.control)
                for (const auto v : p)
                    if (!std::isfinite(v) || std::abs(v) > 1e6)
                        return Fail(error, "path: control point outside finite range");
            const auto start = s.kind == SegmentKind::LINEAR ? Sub(s.control[3], s.control[0]) : Sub(s.control[1], s.control[0]);
            const auto end   = s.kind == SegmentKind::LINEAR ? start : Sub(s.control[3], s.control[2]);
            if (Norm(start) < 1e-9 || Norm(end) < 1e-9)
                return Fail(error, "path: zero endpoint tangent");
            return true;
        }
    } // namespace
    bool Validate(const SpatialPath &p, std::string &error)
    {
        if (p.segments.empty() || p.segments.size() > 256)
            return Fail(error, "path: invalid segment count");
        for (size_t i = 0; i < p.segments.size(); ++i) {
            const auto &s = p.segments[i];
            if (!ValidSegment(s, error))
                return false;
            if (i && Norm(Sub(s.control[0], p.segments[i - 1].control[3])) > 1e-8)
                return Fail(error, "path: disconnected segments");
            if (i || p.closed) {
                const auto &previous = p.segments[(i + p.segments.size() - 1) % p.segments.size()];
                Point       x{}, a{}, y{}, b{};
                Raw(previous, 1., x, a);
                Raw(s, 0., y, b);
                if (Dot(a, b) <= -0.999999 * Norm(a) * Norm(b))
                    return Fail(error, "path: reversing join");
            }
        }
        if (p.closed && Norm(Sub(p.segments.front().control[0], p.segments.back().control[3])) > 1e-8)
            return Fail(error, "path: open closure");
        return true;
    }
    bool Evaluate(const Segment &s, double u, PathSample &output, std::string &error)
    {
        if (!ValidSegment(s, error))
            return false;
        if (!std::isfinite(u) || u < 0 || u > 1)
            return Fail(error, "path: parameter outside [0,1]");
        PathSample result;
        Raw(s, u, result.position, result.tangent);
        const auto length = Norm(result.tangent);
        if (length < 1e-9)
            return Fail(error, "path: undefined tangent");
        result.tangent   = Mul(result.tangent, 1. / length);
        result.parameter = u;
        output           = result;
        return true;
    }
    bool Curvature(const Segment &s, double u, double &output, std::string &error)
    {
        if (!ValidSegment(s, error))
            return false;
        if (!std::isfinite(u) || u < 0 || u > 1)
            return Fail(error, "path: parameter outside [0,1]");
        Point position{}, first{};
        Raw(s, u, position, first);
        const auto speed = Norm(first);
        if (speed < 1e-9)
            return Fail(error, "path: undefined tangent");
        if (s.kind == SegmentKind::LINEAR) {
            output = 0;
            return true;
        }
        const auto kappa = Norm(Cross(first, SecondDerivative(s, u))) / (speed * speed * speed);
        if (!std::isfinite(kappa))
            return Fail(error, "path: non-finite curvature");
        output = kappa;
        return true;
    }
    bool PathSampler::Build(const SpatialPath &p, const SamplingOptions &o, std::string &error)
    {
        if (!Validate(p, error))
            return false;
        for (const auto v : {o.absoluteLengthError, o.relativeLengthError, o.chordError, o.maxTangentAngle, o.maxStep})
            if (!std::isfinite(v) || v <= 0)
                return Fail(error, "path: invalid sampling tolerance");
        if (o.maxTangentAngle > std::numbers::pi / 3 || o.maxSamples < 2 || o.maxSamples > 1048576 || o.maxDepth < 1 || o.maxDepth > 24)
            return Fail(error, "path: invalid sampling capacity");
        PathSampler result;
        result.path = p;
        PathSample first;
        if (!Evaluate(p.segments.front(), 0, first, error))
            return false;
        result.knots.push_back(first);
        double lower = 0;
        for (const auto &s : p.segments)
            lower += Norm(Sub(s.control[3], s.control[0]));
        const auto tolerance = std::max(o.absoluteLengthError, lower * o.relativeLengthError);
        const auto cosine    = std::cos(o.maxTangentAngle);
        for (uint32_t index = 0; index < p.segments.size(); ++index) {
            auto controls = p.segments[index].control;
            if (p.segments[index].kind == SegmentKind::LINEAR) {
                controls[1] = Lerp(controls[0], controls[3], 1. / 3);
                controls[2] = Lerp(controls[0], controls[3], 2. / 3);
            }
            std::function<bool(const std::array<Point, 4> &, double, double, uint32_t)> split;
            split = [&](const std::array<Point, 4> &c, double u, double v, uint32_t depth) {
                const auto chord = Sub(c[3], c[0]);
                const auto low   = Norm(chord);
                double     high = 0, flatness = 0;
                bool       regular = low > 1e-12;
                for (size_t j = 0; j < 3; ++j) {
                    const auto d = Sub(c[j + 1], c[j]);
                    const auto n = Norm(d);
                    high += n;
                    if (n > 1e-15 && Dot(d, chord) < cosine * n * low)
                        regular = false;
                }
                if (low > 1e-12)
                    for (size_t j = 1; j < 3; ++j) {
                        const auto x          = Sub(c[j], c[0]);
                        const auto projection = Mul(chord, Dot(x, chord) / (low * low));
                        flatness              = std::max(flatness, Norm(Sub(x, projection)));
                    }
                const auto allowance = tolerance * (v - u) / static_cast<double>(p.segments.size());
                if (regular && high - low <= allowance * 2 && flatness <= o.chordError && high <= o.maxStep) {
                    if (result.knots.size() >= o.maxSamples)
                        return Fail(error, "path: sample capacity exceeded");
                    PathSample next;
                    if (!Evaluate(p.segments[index], v, next, error))
                        return false;
                    if (p.segments[index].kind == SegmentKind::BEZIER) {
                        for (const auto sampleU : {u, (u + v) * .5, v}) {
                            double kappa = 0;
                            if (!Curvature(p.segments[index], sampleU, kappa, error))
                                return false;
                            result.maxCurvature = std::max(result.maxCurvature, kappa);
                        }
                    }
                    next.segment  = index;
                    next.distance = result.knots.back().distance + (low + high) * .5;
                    result.knots.push_back(next);
                    return true;
                }
                if (depth >= o.maxDepth)
                    return Fail(error, "path: singular curve or subdivision capacity exceeded");
                const auto a = Lerp(c[0], c[1], .5), b = Lerp(c[1], c[2], .5), d = Lerp(c[2], c[3], .5);
                const auto e = Lerp(a, b, .5), f = Lerp(b, d, .5), m = Lerp(e, f, .5);
                const auto t = (u + v) * .5;
                return split({c[0], a, e, m}, u, t, depth + 1) && split({m, f, d, c[3]}, t, v, depth + 1);
            };
            if (!split(controls, 0, 1, 0))
                return false;
        }
        if (result.Length() <= 1e-9)
            return Fail(error, "path: zero length");
        result.knotNormals.resize(result.knots.size());
        const auto &t0   = result.knots.front().tangent;
        const Point up   = std::abs(t0[1]) < .99 ? Point{0, 1, 0} : Point{1, 0, 0};
        result.knotNormals[0] = OrthoNormalize(up, t0);
        for (size_t i = 1; i < result.knots.size(); ++i)
            result.knotNormals[i] = DoubleReflectNormal(result.knots[i - 1].position, result.knots[i - 1].tangent, result.knotNormals[i - 1],
                                                        result.knots[i].position, result.knots[i].tangent);
        // Distribute holonomy twist on smooth closed paths so the frame closes seamlessly.
        if (p.closed && result.knots.size() >= 2 && Dot(t0, result.knots.back().tangent) > .9999) {
            const auto b0    = Cross(t0, result.knotNormals.front());
            const auto twist = std::atan2(Dot(result.knotNormals.back(), b0), Dot(result.knotNormals.back(), result.knotNormals.front()));
            if (std::abs(twist) > 1e-12) {
                const auto totalLen = result.Length();
                for (size_t i = 1; i < result.knots.size(); ++i) {
                    const auto angle = -twist * (result.knots[i].distance / totalLen);
                    const auto &ni   = result.knotNormals[i];
                    const auto  bi   = Cross(result.knots[i].tangent, ni);
                    result.knotNormals[i] =
                        OrthoNormalize(Add(Mul(ni, std::cos(angle)), Mul(bi, std::sin(angle))), result.knots[i].tangent);
                }
            }
        }
        *this = std::move(result);
        return true;
    }
    bool PathSampler::Sample(double distance, PathSample &output, std::string &error) const
    {
        if (knots.empty() || !std::isfinite(distance) || distance < 0 || distance > Length())
            return Fail(error, "path: distance outside sampler");
        if (distance == 0) {
            output = knots.front();
            return true;
        }
        const auto  it = std::lower_bound(knots.begin() + 1, knots.end(), distance, [](const PathSample &s, double d) { return s.distance < d; });
        const auto &b    = *it, &a = *(it - 1);
        const auto  span = b.distance - a.distance;
        double      low  = a.segment == b.segment ? a.parameter : 0, high = b.parameter;
        const auto  chord   = Sub(b.position, a.position);
        const auto  squared = Dot(chord, chord);
        if (span <= 0 || squared <= 0) {
            output          = b;
            output.distance = distance;
            return true;
        }
        const auto target = std::clamp((distance - a.distance) / span, 0.0, 1.0);
        // Safeguarded Newton on chord projection preserves exact monotonicity for nonuniform Beziers.
        double u = low + (high - low) * target;
        for (uint32_t i = 0; i < 24; ++i) {
            Point p{}, d{};
            Raw(path.segments[b.segment], u, p, d);
            const auto err = Dot(Sub(p, a.position), chord) / squared - target;
            if (std::abs(err) <= 1e-12)
                break;
            if (err < 0)
                low = u;
            else
                high = u;
            const auto slope     = Dot(d, chord) / squared;
            const auto candidate = slope > 1e-12 ? u - err / slope : -1.;
            u                    = (candidate > low && candidate < high) ? candidate : (low + high) * .5;
            if (high - low <= 1e-14) {
                u = (low + high) * .5;
                break;
            }
        }
        PathSample sample;
        if (!Evaluate(path.segments[b.segment], u, sample, error))
            return false;
        sample.segment  = b.segment;
        sample.distance = distance;
        output          = sample;
        return true;
    }
    bool PathSampler::SampleFrame(double distance, PathFrame &output, std::string &error) const
    {
        PathSample sample;
        if (!Sample(distance, sample, error))
            return false;
        if (knotNormals.size() != knots.size() || knots.empty())
            return Fail(error, "path: frame table unavailable");
        Point normal{};
        if (distance == 0 || knots.size() == 1) {
            normal = OrthoNormalize(knotNormals.front(), sample.tangent);
        } else {
            const auto it   = std::lower_bound(knots.begin() + 1, knots.end(), distance, [](const PathSample &s, double d) { return s.distance < d; });
            const auto idx  = static_cast<size_t>(it - knots.begin());
            const auto &a   = knots[idx - 1], &b = knots[idx];
            const auto span = b.distance - a.distance;
            const auto nFwd = DoubleReflectNormal(a.position, a.tangent, knotNormals[idx - 1], sample.position, sample.tangent);
            if (span <= 1e-12) {
                normal = nFwd;
            } else {
                const auto alpha = std::clamp((distance - a.distance) / span, 0.0, 1.0);
                const auto nBwd  = DoubleReflectNormal(b.position, b.tangent, knotNormals[idx], sample.position, sample.tangent);
                normal           = OrthoNormalize(Lerp(nFwd, nBwd, alpha), sample.tangent);
            }
        }
        output = {sample.position, sample.tangent, normal, Cross(sample.tangent, normal), sample.distance, sample.parameter, sample.segment};
        return true;
    }
    double PathSampler::Length() const
    {
        return knots.empty() ? 0 : knots.back().distance;
    }
    double PathSampler::MaxCurvature() const
    {
        return maxCurvature;
    }
    const std::vector<PathSample> &PathSampler::Knots() const
    {
        return knots;
    }
} // namespace sky::path
