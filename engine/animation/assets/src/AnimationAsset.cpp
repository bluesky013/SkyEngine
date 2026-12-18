#include <animation/assets/AnimationAsset.h>

#include <animation/core/AnimationMath.h>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace sky::animation {

    namespace {
        bool LoadCheckedString(BinaryInputArchive &ar, std::string &out, uint32_t maxLen = 4096u, bool allowEmpty = false)
        {
            uint32_t len = 0;
            ar.LoadValue(len);
            if (!ar.IsValid() || len > maxLen || (!allowEmpty && len == 0)) {
                return false;
            }
            out.resize(len);
            if (len > 0) {
                ar.LoadValue(out.data(), len);
            }
            return ar.IsValid() && out.find('\0') == std::string::npos;
        }

        void AppendBytes(std::vector<uint8_t> &bulk, const void *src, size_t bytes, AnimBulkSlice &outSlice)
        {
            if (bytes == 0) {
                outSlice = {0, 0};
                return;
            }
            // Align to 4 bytes for typed reads.
            while ((bulk.size() & 3u) != 0u) {
                bulk.push_back(0);
            }
            outSlice.offset = static_cast<uint32_t>(bulk.size());
            outSlice.size   = static_cast<uint32_t>(bytes);
            bulk.resize(bulk.size() + bytes);
            std::memcpy(bulk.data() + outSlice.offset, src, bytes);
        }

        template <typename T>
        bool ReadSliceVec(const std::shared_ptr<Asset<AnimationClip>> &asset, const AnimBulkSlice &slice, std::vector<T> &out)
        {
            out.clear();
            if (slice.size == 0) {
                return true;
            }
            if ((slice.size % sizeof(T)) != 0) {
                return false;
            }
            const auto bytes = asset->ReadBulk(slice.offset, slice.size);
            if (bytes.size() != slice.size) {
                return false;
            }
            out.resize(slice.size / sizeof(T));
            std::memcpy(out.data(), bytes.data(), slice.size);
            return true;
        }

        bool ParseOptionalUuidString(std::string_view text, Uuid &out)
        {
            out = {};
            if (text.empty() || text == Uuid{}.ToString()) {
                return true;
            }
            out = Uuid::CreateFromString(text);
            return static_cast<bool>(out);
        }

        const char *InterpToStr(AnimInterpolation interp) noexcept
        {
            switch (interp) {
            case AnimInterpolation::Linear:      return "Linear";
            case AnimInterpolation::Step:        return "Step";
            case AnimInterpolation::CubicSpline: return "CubicSpline";
            case AnimInterpolation::END:         break;
            }
            return "Linear";
        }

        bool ParseInterp(std::string_view s, AnimInterpolation &out) noexcept
        {
            if (s == "Linear" || s == "LINEAR") { out = AnimInterpolation::Linear; return true; }
            if (s == "Step" || s == "STEP")     { out = AnimInterpolation::Step;   return true; }
            if (s == "CubicSpline" || s == "CUBIC_SPLINE") { out = AnimInterpolation::CubicSpline; return true; }
            return false;
        }
    } // namespace

    void AnimationClipAssetData::clear()
    {
        version           = CURRENT_VERSION;
        name.clear();
        frameRate         = 30.f;
        skeleton          = {};
        sourceFrameCount  = 0;
        encoding          = ClipTrackEncoding::Raw;
        aclSkeletonLayout = 0;
        aclNumBones       = 0;
        aclNumSamples     = 0;
        aclBlob           = {};
        channels.clear();
        curves.clear();
        events.clear();
        sourceTracks.clear();
        sourceCurves.clear();
        sourceEvents.clear();
        sourceAclBlob.clear();
        aclHint    = {};
        validation = {};
    }

    void AnimationClipAssetData::Save(BinaryOutputArchive &ar) const
    {
        ar.SaveValue(CURRENT_VERSION);
        ar.SaveValue(name);
        ar.SaveValue(frameRate);
        ar.SaveValue(skeleton.ToString());
        ar.SaveValue(sourceFrameCount);
        ar.SaveValue(static_cast<uint8_t>(encoding));
        ar.SaveValue(aclSkeletonLayout);
        ar.SaveValue(aclNumBones);
        ar.SaveValue(aclNumSamples);
        ar.SaveValue(aclBlob.offset);
        ar.SaveValue(aclBlob.size);

        ar.SaveValue(static_cast<uint32_t>(channels.size()));
        for (const auto &ch : channels) {
            ar.SaveValue(ch.name);
            ar.SaveValue(static_cast<uint8_t>(ch.posInterp));
            ar.SaveValue(static_cast<uint8_t>(ch.scaleInterp));
            ar.SaveValue(static_cast<uint8_t>(ch.rotInterp));
            ar.SaveValue(ch.posTimes.offset);
            ar.SaveValue(ch.posTimes.size);
            ar.SaveValue(ch.posValues.offset);
            ar.SaveValue(ch.posValues.size);
            ar.SaveValue(ch.scaleTimes.offset);
            ar.SaveValue(ch.scaleTimes.size);
            ar.SaveValue(ch.scaleValues.offset);
            ar.SaveValue(ch.scaleValues.size);
            ar.SaveValue(ch.rotTimes.offset);
            ar.SaveValue(ch.rotTimes.size);
            ar.SaveValue(ch.rotValues.offset);
            ar.SaveValue(ch.rotValues.size);
        }

        ar.SaveValue(static_cast<uint32_t>(curves.size()));
        for (const auto &c : curves) {
            ar.SaveValue(c.name);
            ar.SaveValue(static_cast<uint8_t>(c.interp));
            ar.SaveValue(c.times.offset);
            ar.SaveValue(c.times.size);
            ar.SaveValue(c.values.offset);
            ar.SaveValue(c.values.size);
        }

        ar.SaveValue(static_cast<uint32_t>(events.size()));
        for (const auto &e : events) {
            ar.SaveValue(e.time);
            ar.SaveValue(e.name);
            ar.SaveValue(e.payloadJson);
        }
    }

    void AnimationClipAssetData::Load(BinaryInputArchive &ar)
    {
        clear();
        ar.LoadValue(version);
        if (version != CURRENT_VERSION) {
            validation = AnimationStatus::Error(AnimationError::UnsupportedVersion,
                                                "unsupported AnimationClip product version; recook source");
            return;
        }
        if (!LoadCheckedString(ar, name, 4096u, true)) {
            validation = AnimationStatus::Error(AnimationError::InvalidAsset, "invalid clip name");
            return;
        }
        ar.LoadValue(frameRate);
        std::string skelStr;
        if (!LoadCheckedString(ar, skelStr, 64u, true)) {
            validation = AnimationStatus::Error(AnimationError::InvalidAsset, "invalid clip skeleton UUID string");
            return;
        }
        if (!ParseOptionalUuidString(skelStr, skeleton)) {
            validation = AnimationStatus::Error(AnimationError::InvalidAsset, "invalid clip skeleton UUID format");
            return;
        }
        ar.LoadValue(sourceFrameCount);

        uint8_t encRaw = 0;
        ar.LoadValue(encRaw);
        if (!ar.IsValid() || !IsValidClipTrackEncoding(encRaw)) {
            validation = AnimationStatus::Error(AnimationError::InvalidAsset, "invalid clip track encoding");
            return;
        }
        encoding = static_cast<ClipTrackEncoding>(encRaw);
        ar.LoadValue(aclSkeletonLayout);
        ar.LoadValue(aclNumBones);
        ar.LoadValue(aclNumSamples);
        ar.LoadValue(aclBlob.offset);
        ar.LoadValue(aclBlob.size);

        if (!std::isfinite(frameRate) || frameRate < 0.f) {
            validation = AnimationStatus::Error(AnimationError::InvalidDuration, "clip frameRate invalid");
            return;
        }

        uint32_t chCount = 0;
        ar.LoadValue(chCount);
        if (!ar.IsValid() || chCount > ANIM_MAX_BONE) {
            validation = AnimationStatus::Error(AnimationError::InvalidChannel, "clip channel count exceeds 256");
            return;
        }
        channels.resize(chCount);
        for (auto &ch : channels) {
            if (!LoadCheckedString(ar, ch.name, 4096u, false)) {
                validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid channel bone name");
                return;
            }
            uint8_t pi = 0, si = 0, ri = 0;
            ar.LoadValue(pi);
            ar.LoadValue(si);
            ar.LoadValue(ri);
            if (!IsValidAnimInterpolation(pi) || !IsValidAnimInterpolation(si) || !IsValidAnimInterpolation(ri)) {
                validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid channel interpolation enum");
                return;
            }
            ch.posInterp   = static_cast<AnimInterpolation>(pi);
            ch.scaleInterp = static_cast<AnimInterpolation>(si);
            ch.rotInterp   = static_cast<AnimInterpolation>(ri);
            ar.LoadValue(ch.posTimes.offset);
            ar.LoadValue(ch.posTimes.size);
            ar.LoadValue(ch.posValues.offset);
            ar.LoadValue(ch.posValues.size);
            ar.LoadValue(ch.scaleTimes.offset);
            ar.LoadValue(ch.scaleTimes.size);
            ar.LoadValue(ch.scaleValues.offset);
            ar.LoadValue(ch.scaleValues.size);
            ar.LoadValue(ch.rotTimes.offset);
            ar.LoadValue(ch.rotTimes.size);
            ar.LoadValue(ch.rotValues.offset);
            ar.LoadValue(ch.rotValues.size);
        }

        uint32_t curveCount = 0;
        ar.LoadValue(curveCount);
        if (!ar.IsValid() || curveCount > 512u) {
            validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid curve count");
            return;
        }
        curves.resize(curveCount);
        for (auto &c : curves) {
            uint8_t ci = 0;
            if (!LoadCheckedString(ar, c.name, 4096u, false)) {
                validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid curve name");
                return;
            }
            ar.LoadValue(ci);
            if (!IsValidAnimInterpolation(ci)) {
                validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid curve interpolation");
                return;
            }
            c.interp = static_cast<AnimInterpolation>(ci);
            ar.LoadValue(c.times.offset);
            ar.LoadValue(c.times.size);
            ar.LoadValue(c.values.offset);
            ar.LoadValue(c.values.size);
        }

        uint32_t evCount = 0;
        ar.LoadValue(evCount);
        if (!ar.IsValid() || evCount > 4096u) {
            validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid event count");
            return;
        }
        events.resize(evCount);
        for (auto &e : events) {
            ar.LoadValue(e.time);
            if (!LoadCheckedString(ar, e.name, 4096u, false) || !LoadCheckedString(ar, e.payloadJson, 65536u, true)) {
                validation = AnimationStatus::Error(AnimationError::InvalidChannel, "invalid event entry");
                return;
            }
        }

        validation = ar.IsValid() ? AnimationStatus::Ok()
                                  : AnimationStatus::Error(AnimationError::InvalidAsset, "truncated AnimationClip binary product");
    }

    AnimationStatus AnimationClipAssetData::PopulateFromClip(const AnimationClip &clip, const Uuid &skeletonUuid, const AnimAclBuildHint &hint)
    {
        if (const auto s = clip.Validate(); !s) {
            return s;
        }
        clear();
        name             = std::string(clip.GetName().GetStr());
        frameRate        = clip.GetFrameRate();
        skeleton         = skeletonUuid;
        sourceFrameCount = clip.GetFrameCount();
        sourceTracks     = clip.GetTracks();
        sourceCurves     = clip.GetCurves();
        sourceEvents     = clip.GetEvents();
        aclHint          = hint;
        if (clip.HasCompressedPayload()) {
            encoding            = ClipTrackEncoding::Acl;
            aclSkeletonLayout   = clip.GetCompressedPayload().GetSkeletonLayout();
            aclNumBones         = clip.GetCompressedPayload().GetNumBones();
            aclNumSamples       = clip.GetCompressedPayload().GetNumSamples();
            const auto blobSpan = clip.GetCompressedPayload().GetBlob();
            sourceAclBlob.assign(blobSpan.begin(), blobSpan.end());
        }
        validation = AnimationStatus::Ok();
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationClipAssetData::BuildBulk(std::vector<uint8_t> &outBulk)
    {
        if (!std::isfinite(frameRate) || frameRate < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "clip frameRate invalid");
        }

        std::vector<uint8_t>           tmpBulk;
        std::vector<AnimChannelHeader> tmpChannels;
        std::vector<AnimCurveHeader>   tmpCurves;
        std::vector<AnimEventHeader>   tmpEvents;
        AnimBulkSlice                  tmpAclBlob{};

        if (!sourceAclBlob.empty() && encoding == ClipTrackEncoding::Acl) {
            AppendBytes(tmpBulk, sourceAclBlob.data(), sourceAclBlob.size(), tmpAclBlob);
        }

        tmpChannels.reserve(sourceTracks.size());
        for (const auto &t : sourceTracks) {
            if (const auto s = t.Validate(); !s) {
                return s;
            }
            AnimChannelHeader ch;
            ch.name        = std::string(t.boneName.GetStr());
            ch.posInterp   = t.position.interpolation;
            ch.scaleInterp = t.scale.interpolation;
            ch.rotInterp   = t.rotation.interpolation;
            AppendBytes(tmpBulk, t.position.times.data(), t.position.times.size() * sizeof(AnimTimeKey), ch.posTimes);
            AppendBytes(tmpBulk, t.position.values.data(), t.position.values.size() * sizeof(Vector3), ch.posValues);
            AppendBytes(tmpBulk, t.scale.times.data(), t.scale.times.size() * sizeof(AnimTimeKey), ch.scaleTimes);
            AppendBytes(tmpBulk, t.scale.values.data(), t.scale.values.size() * sizeof(Vector3), ch.scaleValues);
            AppendBytes(tmpBulk, t.rotation.times.data(), t.rotation.times.size() * sizeof(AnimTimeKey), ch.rotTimes);
            AppendBytes(tmpBulk, t.rotation.values.data(), t.rotation.values.size() * sizeof(Quaternion), ch.rotValues);
            tmpChannels.push_back(std::move(ch));
        }

        tmpCurves.reserve(sourceCurves.size());
        for (const auto &c : sourceCurves) {
            if (const auto s = c.Validate(); !s) {
                return s;
            }
            AnimCurveHeader ch;
            ch.name   = std::string(c.curveName.GetStr());
            ch.interp = c.keys.interpolation;
            AppendBytes(tmpBulk, c.keys.times.data(), c.keys.times.size() * sizeof(AnimTimeKey), ch.times);
            AppendBytes(tmpBulk, c.keys.values.data(), c.keys.values.size() * sizeof(float), ch.values);
            tmpCurves.push_back(std::move(ch));
        }

        tmpEvents.reserve(sourceEvents.size());
        for (const auto &e : sourceEvents) {
            tmpEvents.push_back(AnimEventHeader{e.time, std::string(e.name.GetStr()), e.payloadJson});
        }

        outBulk  = std::move(tmpBulk);
        channels = std::move(tmpChannels);
        curves   = std::move(tmpCurves);
        events   = std::move(tmpEvents);
        aclBlob  = tmpAclBlob;
        return AnimationStatus::Ok();
    }

    AnimationStatus ParseAnimJsonSource(std::string_view  jsonText,
                                        AnimationClip    &outClip,
                                        Uuid             &outSkeletonUuid,
                                        AnimAclBuildHint &outAclHint)
    {
        if (jsonText.empty() || jsonText.size() > (16u * 1024u * 1024u)) {
            return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim JSON is empty or exceeds 16 MiB");
        }
        rapidjson::Document doc;
        doc.Parse(jsonText.data(), jsonText.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim source is not valid JSON");
        }

        AnimationClip    parsedClip;
        Uuid             parsedSkelUuid;
        AnimAclBuildHint parsedHint;

        if (doc.HasMember("name")) {
            if (!doc["name"].IsString()) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim 'name' must be string");
            }
            parsedClip.SetName(Name(doc["name"].GetString()));
        }
        if (doc.HasMember("skeleton")) {
            if (!doc["skeleton"].IsString()) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim 'skeleton' must be string");
            }
            if (!ParseOptionalUuidString(std::string_view(doc["skeleton"].GetString(), doc["skeleton"].GetStringLength()), parsedSkelUuid)) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim 'skeleton' UUID is invalid");
            }
        }
        if (doc.HasMember("frameRate")) {
            if (!doc["frameRate"].IsNumber()) {
                return AnimationStatus::Error(AnimationError::InvalidDuration, ".anim 'frameRate' must be number");
            }
            const float fr = static_cast<float>(doc["frameRate"].GetDouble());
            if (!std::isfinite(fr) || fr < 0.f) {
                return AnimationStatus::Error(AnimationError::InvalidDuration, ".anim 'frameRate' must be finite and non-negative");
            }
            parsedClip.SetFrameRate(fr);
        }
        if (doc.HasMember("frameCount")) {
            if (!doc["frameCount"].IsUint()) {
                return AnimationStatus::Error(AnimationError::InvalidDuration, ".anim 'frameCount' must be unsigned integer");
            }
            parsedClip.SetSourceFrameCount(doc["frameCount"].GetUint());
        }
        if (doc.HasMember("compression")) {
            if (!doc["compression"].IsObject()) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim 'compression' must be object");
            }
            const auto &comp = doc["compression"];
            if (comp.HasMember("enabled")) {
                if (!comp["enabled"].IsBool()) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim compression.enabled must be bool");
                }
                parsedHint.enabled = comp["enabled"].GetBool();
            }
            if (comp.HasMember("errorThreshold")) {
                if (!comp["errorThreshold"].IsNumber()) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim compression.errorThreshold must be number");
                }
                const float errT = static_cast<float>(comp["errorThreshold"].GetDouble());
                if (!std::isfinite(errT) || errT <= 0.f) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim compression.errorThreshold must be positive and finite");
                }
                parsedHint.errorThreshold = errT;
            }
            if (comp.HasMember("level")) {
                if (!comp["level"].IsUint() || comp["level"].GetUint() > 4u) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, ".anim compression.level must be uint in [0, 4]");
                }
                parsedHint.compressionLevel = static_cast<uint8_t>(comp["level"].GetUint());
            }
        }

        if (doc.HasMember("tracks")) {
            if (!doc["tracks"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim 'tracks' must be array");
            }
            for (const auto &trVal : doc["tracks"].GetArray()) {
                if (!trVal.IsObject() || !trVal.HasMember("bone") || !trVal["bone"].IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim track requires string 'bone'");
                }
                AnimBoneTrack track;
                track.boneName = Name(trVal["bone"].GetString());

                auto readVec3Track = [&](const char *key, AnimKeyTrack<Vector3> &dst) -> AnimationStatus {
                    if (!trVal.HasMember(key)) {
                        return AnimationStatus::Ok();
                    }
                    const auto &obj = trVal[key];
                    if (!obj.IsObject()) {
                        return AnimationStatus::Error(AnimationError::InvalidChannel, std::string("track.") + key + " must be object");
                    }
                    if (obj.HasMember("interpolation")) {
                        if (!obj["interpolation"].IsString() || !ParseInterp(obj["interpolation"].GetString(), dst.interpolation)) {
                            return AnimationStatus::Error(AnimationError::InvalidChannel, "invalid interpolation mode");
                        }
                    }
                    if (obj.HasMember("keys")) {
                        if (!obj["keys"].IsArray()) {
                            return AnimationStatus::Error(AnimationError::InvalidChannel, std::string("track.") + key + ".keys must be array");
                        }
                        for (const auto &k : obj["keys"].GetArray()) {
                            if (!k.IsObject() || !k.HasMember("frame") || !k["frame"].IsInt() || !k.HasMember("value") ||
                                !k["value"].IsArray() || k["value"].Size() != 3) {
                                return AnimationStatus::Error(AnimationError::InvalidChannel, "vec3 key requires int frame and 3-number value");
                            }
                            const auto &v = k["value"];
                            if (!v[0].IsNumber() || !v[1].IsNumber() || !v[2].IsNumber()) {
                                return AnimationStatus::Error(AnimationError::InvalidChannel, "vec3 key elements must be numbers");
                            }
                            const Vector3 vec{static_cast<float>(v[0].GetDouble()),
                                              static_cast<float>(v[1].GetDouble()),
                                              static_cast<float>(v[2].GetDouble())};
                            if (!animation::IsFiniteVec3(vec)) {
                                return AnimationStatus::Error(AnimationError::InvalidChannel, "vec3 key contains non-finite values");
                            }
                            dst.times.push_back(k["frame"].GetInt());
                            dst.values.push_back(vec);
                        }
                    }
                    return AnimationStatus::Ok();
                };

                if (const auto s = readVec3Track("position", track.position); !s) {
                    return s;
                }
                if (const auto s = readVec3Track("scale", track.scale); !s) {
                    return s;
                }
                if (trVal.HasMember("rotation")) {
                    const auto &obj = trVal["rotation"];
                    if (!obj.IsObject()) {
                        return AnimationStatus::Error(AnimationError::InvalidChannel, "track.rotation must be object");
                    }
                    if (obj.HasMember("interpolation")) {
                        if (!obj["interpolation"].IsString() || !ParseInterp(obj["interpolation"].GetString(), track.rotation.interpolation)) {
                            return AnimationStatus::Error(AnimationError::InvalidChannel, "invalid rotation interpolation mode");
                        }
                    }
                    if (obj.HasMember("keys")) {
                        if (!obj["keys"].IsArray()) {
                            return AnimationStatus::Error(AnimationError::InvalidChannel, "track.rotation.keys must be array");
                        }
                        for (const auto &k : obj["keys"].GetArray()) {
                            if (!k.IsObject() || !k.HasMember("frame") || !k["frame"].IsInt() || !k.HasMember("value") ||
                                !k["value"].IsArray() || k["value"].Size() != 4) {
                                return AnimationStatus::Error(AnimationError::InvalidChannel, "rotation key requires int frame and [x,y,z,w]");
                            }
                            const auto &v = k["value"];
                            if (!v[0].IsNumber() || !v[1].IsNumber() || !v[2].IsNumber() || !v[3].IsNumber()) {
                                return AnimationStatus::Error(AnimationError::InvalidChannel, "rotation key elements must be numbers");
                            }
                            Quaternion q(static_cast<float>(v[3].GetDouble()),
                                         static_cast<float>(v[0].GetDouble()),
                                         static_cast<float>(v[1].GetDouble()),
                                         static_cast<float>(v[2].GetDouble()));
                            if (!animation::IsFiniteQuat(q) || q.Dot(q) <= 1e-8f) {
                                return AnimationStatus::Error(AnimationError::InvalidChannel, "rotation key is non-finite or zero-length");
                            }
                            q.Normalize();
                            track.rotation.times.push_back(k["frame"].GetInt());
                            track.rotation.values.push_back(q);
                        }
                    }
                }
                if (const auto s = parsedClip.AddTrack(std::move(track)); !s) {
                    return s;
                }
            }
        }

        if (doc.HasMember("curves")) {
            if (!doc["curves"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim 'curves' must be array");
            }
            for (const auto &cVal : doc["curves"].GetArray()) {
                if (!cVal.IsObject() || !cVal.HasMember("name") || !cVal["name"].IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim curve requires string 'name'");
                }
                AnimFloatCurveTrack curve;
                curve.curveName = Name(cVal["name"].GetString());
                if (cVal.HasMember("interpolation")) {
                    if (!cVal["interpolation"].IsString() || !ParseInterp(cVal["interpolation"].GetString(), curve.keys.interpolation)) {
                        return AnimationStatus::Error(AnimationError::InvalidChannel, "invalid curve interpolation");
                    }
                }
                if (cVal.HasMember("keys")) {
                    if (!cVal["keys"].IsArray()) {
                        return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim curve.keys must be array");
                    }
                    for (const auto &k : cVal["keys"].GetArray()) {
                        if (!k.IsObject() || !k.HasMember("frame") || !k["frame"].IsInt() || !k.HasMember("value") || !k["value"].IsNumber()) {
                            return AnimationStatus::Error(AnimationError::InvalidChannel, "curve key requires frame and numeric value");
                        }
                        const float fv = static_cast<float>(k["value"].GetDouble());
                        if (!std::isfinite(fv)) {
                            return AnimationStatus::Error(AnimationError::InvalidChannel, "curve key value must be finite");
                        }
                        curve.keys.times.push_back(k["frame"].GetInt());
                        curve.keys.values.push_back(fv);
                    }
                }
                if (const auto s = parsedClip.AddCurve(std::move(curve)); !s) {
                    return s;
                }
            }
        }

        if (doc.HasMember("events")) {
            if (!doc["events"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim 'events' must be array");
            }
            for (const auto &eVal : doc["events"].GetArray()) {
                if (!eVal.IsObject() || !eVal.HasMember("name") || !eVal["name"].IsString() || !eVal.HasMember("time") || !eVal["time"].IsNumber()) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim event requires 'name' and numeric 'time'");
                }
                AnimEventMarker m;
                m.name = Name(eVal["name"].GetString());
                m.time = static_cast<float>(eVal["time"].GetDouble());
                if (eVal.HasMember("payload")) {
                    if (!eVal["payload"].IsString()) {
                        return AnimationStatus::Error(AnimationError::InvalidChannel, ".anim event payload must be string");
                    }
                    m.payloadJson = eVal["payload"].GetString();
                }
                if (const auto s = parsedClip.AddEvent(std::move(m)); !s) {
                    return s;
                }
            }
        }

        if (const auto s = parsedClip.Validate(); !s) {
            return s;
        }
        outClip.MoveContentsFrom(std::move(parsedClip));
        outSkeletonUuid = parsedSkelUuid;
        outAclHint      = parsedHint;
        return AnimationStatus::Ok();
    }

    AnimationStatus WriteAnimJsonSource(const AnimationClip    &clip,
                                        const Uuid             &skeletonUuid,
                                        const AnimAclBuildHint &aclHint,
                                        std::string            &outJson)
    {
        if (const auto s = clip.Validate(); !s) {
            return s;
        }
        rapidjson::StringBuffer                          buf;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
        w.StartObject();
        w.Key("version");
        w.Uint(AnimationClipAssetData::CURRENT_VERSION);
        w.Key("name");
        w.String(clip.GetName().GetStr().data(), static_cast<rapidjson::SizeType>(clip.GetName().GetStr().size()));
        if (skeletonUuid) {
            w.Key("skeleton");
            w.String(skeletonUuid.ToString().c_str());
        }
        w.Key("frameRate");
        w.Double(clip.GetFrameRate());
        w.Key("frameCount");
        w.Uint(clip.GetFrameCount());

        w.Key("compression");
        w.StartObject();
        w.Key("enabled");
        w.Bool(aclHint.enabled);
        w.Key("errorThreshold");
        w.Double(aclHint.errorThreshold);
        w.Key("level");
        w.Uint(aclHint.compressionLevel);
        w.EndObject();

        w.Key("tracks");
        w.StartArray();
        for (const auto &t : clip.GetTracks()) {
            w.StartObject();
            w.Key("bone");
            w.String(t.boneName.GetStr().data(), static_cast<rapidjson::SizeType>(t.boneName.GetStr().size()));
            auto writeVec3 = [&](const char *key, const AnimKeyTrack<Vector3> &kt) {
                if (kt.Empty()) {
                    return;
                }
                w.Key(key);
                w.StartObject();
                w.Key("interpolation");
                w.String(InterpToStr(kt.interpolation));
                w.Key("keys");
                w.StartArray();
                for (size_t i = 0; i < kt.times.size(); ++i) {
                    w.StartObject();
                    w.Key("frame");
                    w.Int(kt.times[i]);
                    w.Key("value");
                    w.StartArray();
                    w.Double(kt.values[i].x);
                    w.Double(kt.values[i].y);
                    w.Double(kt.values[i].z);
                    w.EndArray();
                    w.EndObject();
                }
                w.EndArray();
                w.EndObject();
            };
            writeVec3("position", t.position);
            writeVec3("scale", t.scale);
            if (!t.rotation.Empty()) {
                w.Key("rotation");
                w.StartObject();
                w.Key("interpolation");
                w.String(InterpToStr(t.rotation.interpolation));
                w.Key("keys");
                w.StartArray();
                for (size_t i = 0; i < t.rotation.times.size(); ++i) {
                    w.StartObject();
                    w.Key("frame");
                    w.Int(t.rotation.times[i]);
                    w.Key("value");
                    w.StartArray();
                    w.Double(t.rotation.values[i].x);
                    w.Double(t.rotation.values[i].y);
                    w.Double(t.rotation.values[i].z);
                    w.Double(t.rotation.values[i].w);
                    w.EndArray();
                    w.EndObject();
                }
                w.EndArray();
                w.EndObject();
            }
            w.EndObject();
        }
        w.EndArray();

        if (!clip.GetCurves().empty()) {
            w.Key("curves");
            w.StartArray();
            for (const auto &c : clip.GetCurves()) {
                w.StartObject();
                w.Key("name");
                w.String(c.curveName.GetStr().data(), static_cast<rapidjson::SizeType>(c.curveName.GetStr().size()));
                w.Key("interpolation");
                w.String(InterpToStr(c.keys.interpolation));
                w.Key("keys");
                w.StartArray();
                for (size_t i = 0; i < c.keys.times.size(); ++i) {
                    w.StartObject();
                    w.Key("frame");
                    w.Int(c.keys.times[i]);
                    w.Key("value");
                    w.Double(c.keys.values[i]);
                    w.EndObject();
                }
                w.EndArray();
                w.EndObject();
            }
            w.EndArray();
        }

        if (!clip.GetEvents().empty()) {
            w.Key("events");
            w.StartArray();
            for (const auto &e : clip.GetEvents()) {
                w.StartObject();
                w.Key("name");
                w.String(e.name.GetStr().data(), static_cast<rapidjson::SizeType>(e.name.GetStr().size()));
                w.Key("time");
                w.Double(e.time);
                if (!e.payloadJson.empty()) {
                    w.Key("payload");
                    w.String(e.payloadJson.c_str());
                }
                w.EndObject();
            }
            w.EndArray();
        }
        w.EndObject();
        outJson.assign(buf.GetString(), buf.GetSize());
        return AnimationStatus::Ok();
    }

    AnimClipPtr FetchOrCreateAnimationClipByAsset(const std::shared_ptr<Asset<AnimationClip>> &asset, AnimationStatus *status)
    {
        auto fail = [&](AnimationStatus err) -> AnimClipPtr {
            if (status != nullptr) {
                *status = std::move(err);
            }
            return {};
        };
        if (asset == nullptr) {
            return fail(AnimationStatus::Error(AnimationError::InvalidAsset, "clip asset is missing"));
        }
        const auto &data = asset->Data();
        if (data.version != AnimationClipAssetData::CURRENT_VERSION) {
            return fail(AnimationStatus::Error(AnimationError::UnsupportedVersion, "unsupported AnimationClip product version; recook source"));
        }
        if (!data.IsLoadValid()) {
            return fail(data.validation);
        }

        AnimationStatus buildStatus;
        const auto clip = asset->GetOrCreateResource([&asset, &buildStatus](Asset<AnimationClip> &value) -> AnimClipPtr {
            const auto &d = value.Data();
            auto        c = CounterPtr<AnimationClip>(new AnimationClip(Name(d.name.c_str())));
            c->SetFrameRate(d.frameRate);
            c->SetSourceFrameCount(d.sourceFrameCount);

            if (d.encoding == ClipTrackEncoding::Acl) {
                if (d.aclBlob.size == 0 || d.aclNumBones == 0 || d.aclNumBones > ANIM_MAX_BONE) {
                    buildStatus = AnimationStatus::Error(AnimationError::InvalidAsset, "ACL clip product has invalid metadata or empty blob");
                    return {};
                }
                const auto blob = asset->ReadBulk(d.aclBlob.offset, d.aclBlob.size);
                if (blob.size() != d.aclBlob.size) {
                    buildStatus = AnimationStatus::Error(AnimationError::InvalidAsset, "failed to read ACL bulk payload");
                    return {};
                }
                if (!c->GetCompressedPayloadMutable().SetBlob(blob, d.aclNumBones, d.aclNumSamples, d.frameRate, d.aclSkeletonLayout)) {
                    buildStatus = AnimationStatus::Error(AnimationError::InvalidAsset, "ACL clip payload failed integrity validation");
                    return {};
                }
            }

            for (const auto &ch : d.channels) {
                AnimBoneTrack tr;
                tr.boneName               = Name(ch.name.c_str());
                tr.position.interpolation = ch.posInterp;
                tr.scale.interpolation    = ch.scaleInterp;
                tr.rotation.interpolation = ch.rotInterp;
                if (!ReadSliceVec(asset, ch.posTimes, tr.position.times) || !ReadSliceVec(asset, ch.posValues, tr.position.values) ||
                    !ReadSliceVec(asset, ch.scaleTimes, tr.scale.times) || !ReadSliceVec(asset, ch.scaleValues, tr.scale.values) ||
                    !ReadSliceVec(asset, ch.rotTimes, tr.rotation.times) || !ReadSliceVec(asset, ch.rotValues, tr.rotation.values)) {
                    buildStatus = AnimationStatus::Error(AnimationError::InvalidChannel, "failed to read clip channel bulk slices");
                    return {};
                }
                if (const auto s = c->AddTrack(std::move(tr)); !s) {
                    buildStatus = s;
                    return {};
                }
            }

            for (const auto &cv : d.curves) {
                AnimFloatCurveTrack ct;
                ct.curveName          = Name(cv.name.c_str());
                ct.keys.interpolation = cv.interp;
                if (!ReadSliceVec(asset, cv.times, ct.keys.times) || !ReadSliceVec(asset, cv.values, ct.keys.values)) {
                    buildStatus = AnimationStatus::Error(AnimationError::InvalidChannel, "failed to read clip curve bulk slices");
                    return {};
                }
                if (const auto s = c->AddCurve(std::move(ct)); !s) {
                    buildStatus = s;
                    return {};
                }
            }

            for (const auto &ev : d.events) {
                if (const auto s = c->AddEvent({ev.time, Name(ev.name.c_str()), ev.payloadJson}); !s) {
                    buildStatus = s;
                    return {};
                }
            }

            buildStatus = c->Validate();
            return buildStatus ? c : AnimClipPtr{};
        });

        if (status != nullptr) {
            *status = clip ? AnimationStatus::Ok() : (buildStatus ? AnimationStatus::Error(AnimationError::InvalidAsset, "failed to materialize clip") : buildStatus);
        }
        return clip;
    }

} // namespace sky::animation
