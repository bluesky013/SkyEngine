#include <animation/assets/SkeletonAsset.h>

#include <animation/core/AnimationMath.h>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <cmath>
#include <string>

namespace sky::animation {

    namespace {
        void SaveTransformScalar(BinaryOutputArchive &ar, const Transform &t)
        {
            ar.SaveValue(t.translation.x);
            ar.SaveValue(t.translation.y);
            ar.SaveValue(t.translation.z);
            ar.SaveValue(t.scale.x);
            ar.SaveValue(t.scale.y);
            ar.SaveValue(t.scale.z);
            ar.SaveValue(t.rotation.x);
            ar.SaveValue(t.rotation.y);
            ar.SaveValue(t.rotation.z);
            ar.SaveValue(t.rotation.w);
        }

        bool LoadTransformScalar(BinaryInputArchive &ar, Transform &t)
        {
            ar.LoadValue(t.translation.x);
            ar.LoadValue(t.translation.y);
            ar.LoadValue(t.translation.z);
            ar.LoadValue(t.scale.x);
            ar.LoadValue(t.scale.y);
            ar.LoadValue(t.scale.z);
            ar.LoadValue(t.rotation.x);
            ar.LoadValue(t.rotation.y);
            ar.LoadValue(t.rotation.z);
            ar.LoadValue(t.rotation.w);
            return ar.IsValid();
        }

        bool LoadCheckedString(BinaryInputArchive &ar, std::string &out, uint32_t maxLen = 4096u)
        {
            uint32_t length = 0;
            ar.LoadValue(length);
            if (length == 0 || length > maxLen || !ar.IsValid()) {
                return false;
            }
            out.resize(length);
            ar.LoadValue(out.data(), length);
            return ar.IsValid() && out.find('\0') == std::string::npos;
        }

        bool ReadVec3Json(const rapidjson::Value &obj, const char *key, Vector3 &out, const Vector3 &fallback)
        {
            out = fallback;
            if (!obj.HasMember(key)) {
                return true;
            }
            const auto &v = obj[key];
            if (!v.IsArray() || v.Size() != 3) {
                return false;
            }
            for (rapidjson::SizeType i = 0; i < 3; ++i) {
                if (!v[i].IsNumber() || !std::isfinite(v[i].GetDouble())) {
                    return false;
                }
            }
            out = Vector3{static_cast<float>(v[0].GetDouble()), static_cast<float>(v[1].GetDouble()), static_cast<float>(v[2].GetDouble())};
            return true;
        }

        bool ReadQuatJson(const rapidjson::Value &obj, const char *key, Quaternion &out)
        {
            out = Quaternion{1.f, 0.f, 0.f, 0.f};
            if (!obj.HasMember(key)) {
                return true;
            }
            const auto &v = obj[key];
            if (!v.IsArray() || v.Size() != 4) {
                return false;
            }
            for (rapidjson::SizeType i = 0; i < 4; ++i) {
                if (!v[i].IsNumber() || !std::isfinite(v[i].GetDouble())) {
                    return false;
                }
            }
            // JSON convention matches existing `.skeleton` files: [x, y, z, w].
            Quaternion q(static_cast<float>(v[3].GetDouble()),
                         static_cast<float>(v[0].GetDouble()),
                         static_cast<float>(v[1].GetDouble()),
                         static_cast<float>(v[2].GetDouble()));
            if (!animation::IsFiniteQuat(q) || q.Dot(q) <= 1e-8f) {
                return false;
            }
            q.Normalize();
            out = q;
            return true;
        }

        const char *SocketScaleRuleToString(SocketScaleRule rule) noexcept
        {
            switch (rule) {
            case SocketScaleRule::InheritBone:     return "InheritBone";
            case SocketScaleRule::IgnoreBoneScale: return "IgnoreBoneScale";
            case SocketScaleRule::UnitScale:       return "UnitScale";
            case SocketScaleRule::END:             break;
            }
            return "InheritBone";
        }

        bool ParseSocketScaleRule(std::string_view text, SocketScaleRule &out) noexcept
        {
            if (text == "InheritBone") {
                out = SocketScaleRule::InheritBone;
                return true;
            }
            if (text == "IgnoreBoneScale") {
                out = SocketScaleRule::IgnoreBoneScale;
                return true;
            }
            if (text == "UnitScale") {
                out = SocketScaleRule::UnitScale;
                return true;
            }
            return false;
        }
    } // namespace

    void SkeletonAssetData::clear()
    {
        version = CURRENT_VERSION;
        boneData.clear();
        refPos.clear();
        sockets.clear();
        humanoidMap.clear();
        validation = {};
    }

    void SkeletonAssetData::Save(BinaryOutputArchive &ar) const
    {
        ar.SaveValue(CURRENT_VERSION);
        ar.SaveValue(static_cast<uint32_t>(boneData.size()));
        for (const auto &bone : boneData) {
            ar.SaveValue(std::string(bone.name.GetStr()));
            ar.SaveValue(bone.parentIndex);
        }
        ar.SaveValue(static_cast<uint32_t>(refPos.size()));
        for (const auto &t : refPos) {
            SaveTransformScalar(ar, t);
        }
        ar.SaveValue(static_cast<uint32_t>(sockets.size()));
        for (const auto &s : sockets) {
            ar.SaveValue(std::string(s.name.GetStr()));
            ar.SaveValue(std::string(s.boneName.GetStr()));
            ar.SaveValue(static_cast<uint8_t>(s.scaleRule));
            SaveTransformScalar(ar, s.localOffset);
        }
        ar.SaveValue(static_cast<uint32_t>(humanoidMap.size()));
        for (const auto &m : humanoidMap) {
            ar.SaveValue(static_cast<uint8_t>(m.slot));
            ar.SaveValue(std::string(m.boneName.GetStr()));
        }
    }

    void SkeletonAssetData::Load(BinaryInputArchive &ar)
    {
        clear();
        ar.LoadValue(version);
        if (version != CURRENT_VERSION && version != LEGACY_VERSION) {
            validation = AnimationStatus::Error(AnimationError::UnsupportedVersion,
                                                "unsupported skeleton product version; recook the source");
            return;
        }

        uint32_t count = 0;
        ar.LoadValue(count);
        if (count == 0 || count > ANIM_MAX_BONE || !ar.IsValid()) {
            validation = AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton requires 1..256 bones");
            return;
        }
        boneData.resize(count);
        for (auto &bone : boneData) {
            std::string name;
            if (!LoadCheckedString(ar, name)) {
                validation = AnimationStatus::Error(AnimationError::InvalidSkeleton, "invalid skeleton bone name");
                return;
            }
            bone.name = Name(name.c_str());
            ar.LoadValue(bone.parentIndex);
        }

        ar.LoadValue(count);
        if (count != boneData.size() || !ar.IsValid()) {
            validation = AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton reference transform count mismatch");
            return;
        }
        refPos.resize(count);
        for (auto &t : refPos) {
            if (version == LEGACY_VERSION) {
                ar.LoadValue(reinterpret_cast<char *>(&t), sizeof(Transform));
            } else if (!LoadTransformScalar(ar, t)) {
                validation = AnimationStatus::Error(AnimationError::InvalidSkeleton, "truncated skeleton reference transforms");
                return;
            }
        }

        if (version == CURRENT_VERSION) {
            uint32_t socketCount = 0;
            ar.LoadValue(socketCount);
            if (!ar.IsValid() || socketCount > 1024u) {
                validation = AnimationStatus::Error(AnimationError::InvalidSocket, "invalid skeleton socket count");
                return;
            }
            sockets.resize(socketCount);
            for (auto &s : sockets) {
                std::string sName;
                std::string bName;
                uint8_t     ruleRaw = 0;
                if (!LoadCheckedString(ar, sName) || !LoadCheckedString(ar, bName)) {
                    validation = AnimationStatus::Error(AnimationError::InvalidSocket, "invalid socket name or bone name");
                    return;
                }
                ar.LoadValue(ruleRaw);
                if (!ar.IsValid() || !IsValidSocketScaleRule(ruleRaw)) {
                    validation = AnimationStatus::Error(AnimationError::InvalidSocket, "invalid socket scaleRule");
                    return;
                }
                s.name      = Name(sName.c_str());
                s.boneName  = Name(bName.c_str());
                s.scaleRule = static_cast<SocketScaleRule>(ruleRaw);
                if (!LoadTransformScalar(ar, s.localOffset)) {
                    validation = AnimationStatus::Error(AnimationError::InvalidSocket, "truncated socket transform");
                    return;
                }
            }

            uint32_t hCount = 0;
            ar.LoadValue(hCount);
            if (!ar.IsValid() || hCount > static_cast<uint32_t>(HumanoidBoneSlot::END)) {
                validation = AnimationStatus::Error(AnimationError::InvalidSkeleton, "invalid humanoid map count");
                return;
            }
            humanoidMap.resize(hCount);
            for (auto &m : humanoidMap) {
                uint8_t     slotRaw = 0;
                std::string bName;
                ar.LoadValue(slotRaw);
                if (!ar.IsValid() || !IsValidHumanoidBoneSlot(slotRaw) || !LoadCheckedString(ar, bName)) {
                    validation = AnimationStatus::Error(AnimationError::InvalidSkeleton, "invalid humanoid slot entry");
                    return;
                }
                m.slot     = static_cast<HumanoidBoneSlot>(slotRaw);
                m.boneName = Name(bName.c_str());
            }
        }

        validation = ar.IsValid() ? Skeleton::Validate(*this)
                                  : AnimationStatus::Error(AnimationError::InvalidSkeleton, "truncated skeleton binary product");
    }

    AnimationStatus ParseSkeletonSource(std::string_view jsonText, SkeletonData &outData)
    {
        if (jsonText.empty() || jsonText.size() > (8u * 1024u * 1024u)) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton source is empty or exceeds 8 MiB");
        }
        rapidjson::Document doc;
        doc.Parse(jsonText.data(), jsonText.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton source is not valid JSON");
        }
        if (doc.HasMember("version")) {
            if (!doc["version"].IsUint()) {
                return AnimationStatus::Error(AnimationError::UnsupportedVersion, "skeleton source 'version' must be unsigned integer");
            }
            const uint32_t ver = doc["version"].GetUint();
            if (ver != SkeletonAssetData::CURRENT_VERSION && ver != SkeletonAssetData::LEGACY_VERSION) {
                return AnimationStatus::Error(AnimationError::UnsupportedVersion, "unsupported skeleton source version");
            }
        }
        if (!doc.HasMember("bones") || !doc["bones"].IsArray()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton source requires a 'bones' array");
        }
        const auto &bonesArr = doc["bones"];
        if (bonesArr.Empty() || bonesArr.Size() > ANIM_MAX_BONE) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton requires 1..256 bones");
        }

        SkeletonData parsed;
        parsed.boneData.reserve(bonesArr.Size());
        parsed.refPos.reserve(bonesArr.Size());
        for (rapidjson::SizeType i = 0; i < bonesArr.Size(); ++i) {
            const auto &b = bonesArr[i];
            if (!b.IsObject() || !b.HasMember("name") || !b["name"].IsString() || b["name"].GetStringLength() == 0) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone entry requires non-empty string 'name'");
            }
            BoneIndex parent = INVALID_BONE_ID;
            if (b.HasMember("parent")) {
                if (!b["parent"].IsInt()) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone 'parent' must be integer index or -1");
                }
                const int p = b["parent"].GetInt();
                if (p < -1 || p >= static_cast<int>(bonesArr.Size())) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone 'parent' out of range");
                }
                parent = (p < 0) ? INVALID_BONE_ID : static_cast<BoneIndex>(p);
            }
            Transform tr;
            if (!ReadVec3Json(b, "translation", tr.translation, VEC3_ZERO) ||
                !ReadVec3Json(b, "scale", tr.scale, VEC3_ONE) ||
                !ReadQuatJson(b, "rotation", tr.rotation)) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "invalid bone TRS fields");
            }
            parsed.boneData.push_back(BoneData{Name(b["name"].GetString()), parent});
            parsed.refPos.push_back(tr);
        }

        if (doc.HasMember("sockets")) {
            if (!doc["sockets"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "'sockets' must be an array");
            }
            const auto &sArr = doc["sockets"];
            parsed.sockets.reserve(sArr.Size());
            for (rapidjson::SizeType i = 0; i < sArr.Size(); ++i) {
                const auto &s = sArr[i];
                if (!s.IsObject() || !s.HasMember("name") || !s["name"].IsString() ||
                    !s.HasMember("bone") || !s["bone"].IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidSocket, "socket entry requires string 'name' and 'bone'");
                }
                SocketData sd;
                sd.name     = Name(s["name"].GetString());
                sd.boneName = Name(s["bone"].GetString());
                if (s.HasMember("scaleRule")) {
                    if (!s["scaleRule"].IsString() || !ParseSocketScaleRule(s["scaleRule"].GetString(), sd.scaleRule)) {
                        return AnimationStatus::Error(AnimationError::InvalidSocket, "invalid socket scaleRule");
                    }
                }
                if (!ReadVec3Json(s, "translation", sd.localOffset.translation, VEC3_ZERO) ||
                    !ReadVec3Json(s, "scale", sd.localOffset.scale, VEC3_ONE) ||
                    !ReadQuatJson(s, "rotation", sd.localOffset.rotation)) {
                    return AnimationStatus::Error(AnimationError::InvalidSocket, "invalid socket transform fields");
                }
                parsed.sockets.push_back(sd);
            }
        }

        if (doc.HasMember("humanoidMap")) {
            if (!doc["humanoidMap"].IsObject()) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "'humanoidMap' must be an object");
            }
            for (auto it = doc["humanoidMap"].MemberBegin(); it != doc["humanoidMap"].MemberEnd(); ++it) {
                HumanoidBoneSlot slot = HumanoidBoneSlot::Hips;
                if (!ParseHumanoidBoneSlot(it->name.GetString(), slot) || !it->value.IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "invalid humanoidMap entry");
                }
                parsed.humanoidMap.push_back(HumanoidBoneMapping{slot, Name(it->value.GetString())});
            }
        }

        if (const auto s = Skeleton::Validate(parsed); !s) {
            return s;
        }
        outData = std::move(parsed);
        return AnimationStatus::Ok();
    }

    AnimationStatus WriteSkeletonSource(const SkeletonData &data, std::string &outJson)
    {
        if (const auto s = Skeleton::Validate(data); !s) {
            return s;
        }
        rapidjson::StringBuffer                          buf;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
        w.StartObject();
        w.Key("version");
        w.Uint(SkeletonAssetData::CURRENT_VERSION);

        w.Key("bones");
        w.StartArray();
        for (size_t i = 0; i < data.boneData.size(); ++i) {
            const auto &b = data.boneData[i];
            const auto &t = data.refPos[i];
            w.StartObject();
            w.Key("name");
            w.String(b.name.GetStr().data(), static_cast<rapidjson::SizeType>(b.name.GetStr().size()));
            w.Key("parent");
            w.Int(b.parentIndex == INVALID_BONE_ID ? -1 : static_cast<int>(b.parentIndex));
            w.Key("translation");
            w.StartArray();
            w.Double(t.translation.x);
            w.Double(t.translation.y);
            w.Double(t.translation.z);
            w.EndArray();
            w.Key("rotation");
            w.StartArray();
            w.Double(t.rotation.x);
            w.Double(t.rotation.y);
            w.Double(t.rotation.z);
            w.Double(t.rotation.w);
            w.EndArray();
            w.Key("scale");
            w.StartArray();
            w.Double(t.scale.x);
            w.Double(t.scale.y);
            w.Double(t.scale.z);
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();

        if (!data.sockets.empty()) {
            w.Key("sockets");
            w.StartArray();
            for (const auto &s : data.sockets) {
                w.StartObject();
                w.Key("name");
                w.String(s.name.GetStr().data(), static_cast<rapidjson::SizeType>(s.name.GetStr().size()));
                w.Key("bone");
                w.String(s.boneName.GetStr().data(), static_cast<rapidjson::SizeType>(s.boneName.GetStr().size()));
                w.Key("scaleRule");
                w.String(SocketScaleRuleToString(s.scaleRule));
                w.Key("translation");
                w.StartArray();
                w.Double(s.localOffset.translation.x);
                w.Double(s.localOffset.translation.y);
                w.Double(s.localOffset.translation.z);
                w.EndArray();
                w.Key("rotation");
                w.StartArray();
                w.Double(s.localOffset.rotation.x);
                w.Double(s.localOffset.rotation.y);
                w.Double(s.localOffset.rotation.z);
                w.Double(s.localOffset.rotation.w);
                w.EndArray();
                w.Key("scale");
                w.StartArray();
                w.Double(s.localOffset.scale.x);
                w.Double(s.localOffset.scale.y);
                w.Double(s.localOffset.scale.z);
                w.EndArray();
                w.EndObject();
            }
            w.EndArray();
        }

        if (!data.humanoidMap.empty()) {
            w.Key("humanoidMap");
            w.StartObject();
            for (const auto &m : data.humanoidMap) {
                w.Key(HumanoidBoneSlotToString(m.slot));
                w.String(m.boneName.GetStr().data(), static_cast<rapidjson::SizeType>(m.boneName.GetStr().size()));
            }
            w.EndObject();
        }

        w.EndObject();
        outJson.assign(buf.GetString(), buf.GetSize());
        return AnimationStatus::Ok();
    }

    SkeletonPtr FetchOrCreateSkeletonByAsset(const std::shared_ptr<Asset<Skeleton>> &asset, AnimationStatus *status)
    {
        if (asset == nullptr) {
            if (status != nullptr) {
                *status = AnimationStatus::Error(AnimationError::InvalidAsset, "skeleton asset is missing");
            }
            return {};
        }
        const auto &data = asset->Data();
        const bool  supportedVer =
            (data.version == SkeletonAssetData::CURRENT_VERSION || data.version == SkeletonAssetData::LEGACY_VERSION);
        const auto validation =
            supportedVer ? data.validation
                         : AnimationStatus::Error(AnimationError::UnsupportedVersion, "unsupported skeleton product version; recook source");
        if (status != nullptr) {
            *status = validation;
        }
        if (!validation) {
            return {};
        }
        return asset->GetOrCreateResource([status](Asset<Skeleton> &value) { return Skeleton::BuildSkeleton(value.Data(), status); });
    }

} // namespace sky::animation
