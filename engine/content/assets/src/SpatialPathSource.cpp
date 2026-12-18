//
// Created on 2026/12/02.
//

#include <content/assets/SpatialPathSource.h>
#include <framework/serialization/SerializationContext.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <set>

namespace sky::content {
    namespace {
        bool Fail(std::string &error, const char *why)
        {
            error = why;
            return false;
        }
        bool Valid(const SpatialPathSource &s, std::string &error)
        {
            if (s.schema != 1 || s.labels.size() != s.path.segments.size())
                return Fail(error, "spatial-path: invalid schema or labels");
            std::set<std::string> names;
            for (const auto &name : s.labels) {
                if (name.empty() || name.size() > 128 || name.find('\0') != std::string::npos || !names.insert(name).second)
                    return Fail(error, "spatial-path: duplicate or invalid segment label");
            }
            if (!path::Validate(s.path, error))
                return false;
            path::PathSampler     sampler;
            path::SamplingOptions options;
            options.absoluteLengthError = 0.05;
            options.relativeLengthError = 0.001;
            options.chordError          = 0.05;
            options.maxTangentAngle     = 0.5;
            options.maxSamples          = 16384;
            options.maxStep             = 1000000.;
            options.maxDepth            = 20;
            return sampler.Build(s.path, options, error);
        }
    } // namespace
    bool ParseSpatialPathSource(std::string_view text, SpatialPathSource &output, std::string &error)
    {
        if (text.empty() || text.size() > 1024 * 1024)
            return Fail(error, "spatial-path: source size outside limit");
        rapidjson::Document doc;
        doc.Parse<rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag | rapidjson::kParseFullPrecisionFlag>(text.data(),
                                                                                                                               text.size());
        if (doc.HasParseError() || !doc.IsObject())
            return Fail(error, "spatial-path: invalid JSON");
        if (!doc.HasMember("schema") || !doc["schema"].IsUint() || doc["schema"].GetUint() != 1 || !doc.HasMember("closed") ||
            !doc["closed"].IsBool() || !doc.HasMember("segments") || !doc["segments"].IsArray() || doc["segments"].Empty() ||
            doc["segments"].Size() > 256)
            return Fail(error, "spatial-path: invalid document fields");
        SpatialPathSource result;
        result.path.closed = doc["closed"].GetBool();
        for (const auto &entry : doc["segments"].GetArray()) {
            if (!entry.IsObject() || !entry.HasMember("label") || !entry["label"].IsString() || !entry.HasMember("kind") || !entry["kind"].IsUint() ||
                entry["kind"].GetUint() >= static_cast<uint32_t>(path::SegmentKind::END) || !entry.HasMember("control") ||
                !entry["control"].IsArray() || entry["control"].Size() != 4)
                return Fail(error, "spatial-path: invalid segment");
            path::Segment segment;
            segment.kind = static_cast<path::SegmentKind>(entry["kind"].GetUint());
            for (uint32_t i = 0; i < 4; ++i) {
                const auto &p = entry["control"][i];
                if (!p.IsArray() || p.Size() != 3)
                    return Fail(error, "spatial-path: control must contain three coordinates");
                for (uint32_t j = 0; j < 3; ++j) {
                    if (!p[j].IsNumber())
                        return Fail(error, "spatial-path: coordinate is not numeric");
                    segment.control[i][j] = p[j].GetDouble();
                }
            }
            result.path.segments.push_back(segment);
            result.labels.emplace_back(entry["label"].GetString(), entry["label"].GetStringLength());
        }
        if (!Valid(result, error))
            return false;
        output = std::move(result);
        return true;
    }
    bool WriteSpatialPathSource(const SpatialPathSource &s, std::string &output, std::string &error)
    {
        if (!Valid(s, error))
            return false;
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> w(buffer);
        w.StartObject();
        w.Key("schema");
        w.Uint(s.schema);
        w.Key("closed");
        w.Bool(s.path.closed);
        w.Key("segments");
        w.StartArray();
        for (size_t i = 0; i < s.path.segments.size(); ++i) {
            const auto &segment = s.path.segments[i];
            w.StartObject();
            w.Key("label");
            w.String(s.labels[i].data(), static_cast<rapidjson::SizeType>(s.labels[i].size()));
            w.Key("kind");
            w.Uint(static_cast<uint32_t>(segment.kind));
            w.Key("control");
            w.StartArray();
            for (const auto &p : segment.control) {
                w.StartArray();
                for (const auto x : p)
                    w.Double(x);
                w.EndArray();
            }
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();
        if (!w.IsComplete() || buffer.GetSize() > 1024 * 1024)
            return Fail(error, "spatial-path: encoding failed");
        output.assign(buffer.GetString(), buffer.GetSize());
        return true;
    }
    void RegisterSpatialPathSource(SerializationContext *context)
    {
        context->Register<path::SegmentKind>("SpatialPath.SegmentKind")
            .Enum(path::SegmentKind::LINEAR, "Linear")
            .Enum(path::SegmentKind::BEZIER, "Bezier");
        context->Register<SpatialControlPoint>("SpatialPath.ControlPoint")
            .Member<&SpatialControlPoint::x>("x")
            .Member<&SpatialControlPoint::y>("y")
            .Member<&SpatialControlPoint::z>("z");
        context->Register<SpatialSegmentDescription>("SpatialPath.SegmentDescription")
            .Member<&SpatialSegmentDescription::label>("label")
            .Member<&SpatialSegmentDescription::kind>("kind")
            .Member<&SpatialSegmentDescription::start>("start")
            .Member<&SpatialSegmentDescription::handleOut>("handleOut")
            .Member<&SpatialSegmentDescription::handleIn>("handleIn")
            .Member<&SpatialSegmentDescription::end>("end");
        context->Register<SpatialPathSource>("Content.SpatialPathSource")
            .Member<&SpatialPathSource::schema>("schema")
            .Member<&SpatialPathSource::SetClosed, &SpatialPathSource::GetClosed>("closed")
            .Member<&SpatialPathSource::SetSegments, &SpatialPathSource::GetSegments>("segments");
    }
    bool SpatialPathSource::GetClosed() const
    {
        return path.closed;
    }
    void SpatialPathSource::SetClosed(bool value)
    {
        path.closed = value;
    }
    std::vector<SpatialSegmentDescription> SpatialPathSource::GetSegments() const
    {
        std::vector<SpatialSegmentDescription> result;
        const auto                             point = [](const path::Point &p) { return SpatialControlPoint{p[0], p[1], p[2]}; };
        for (size_t i = 0; i < path.segments.size(); ++i) {
            const auto &s = path.segments[i];
            result.push_back({i < labels.size() ? labels[i] : std::string{}, s.kind, point(s.control[0]), point(s.control[1]), point(s.control[2]),
                              point(s.control[3])});
        }
        return result;
    }
    void SpatialPathSource::SetSegments(const std::vector<SpatialSegmentDescription> &value)
    {
        path.segments.clear();
        labels.clear();
        const auto point = [](const SpatialControlPoint &p) { return path::Point{p.x, p.y, p.z}; };
        for (const auto &s : value) {
            path.segments.push_back({s.kind, {point(s.start), point(s.handleOut), point(s.handleIn), point(s.end)}});
            labels.push_back(s.label);
        }
    }
} // namespace sky::content
