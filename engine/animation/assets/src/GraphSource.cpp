#include <animation/assets/GraphAsset.h>
#include <animation/core/AnimationMath.h>

#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <cmath>
#include <string>

namespace sky::animation {

    namespace {
        constexpr size_t kMaxGraphTextSize = 8u * 1024u * 1024u;

        void AddErr(GraphValidation &v, std::string msg, AnimationError err = AnimationError::InvalidGraph)
        {
            v.diagnostics.push_back(GraphDiagnostic{err, std::move(msg)});
        }

        bool ReadUuidField(const rapidjson::Value &obj, const char *key, Uuid &out)
        {
            out = {};
            if (!obj.HasMember(key) || obj[key].IsNull()) {
                return true;
            }
            if (!obj[key].IsString()) {
                return false;
            }
            const std::string_view sv(obj[key].GetString(), obj[key].GetStringLength());
            if (sv.empty() || sv == Uuid{}.ToString()) {
                return true;
            }
            out = Uuid::CreateFromString(sv);
            return static_cast<bool>(out);
        }

        bool ReadVec3Field(const rapidjson::Value &obj, const char *key, Vector3 &out, const Vector3 &fallback)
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

        bool ReadParamValue(const rapidjson::Value &val, GraphParameterType type, AnimationParam &out)
        {
            switch (type) {
            case GraphParameterType::Bool:
            case GraphParameterType::Trigger:
                if (!val.IsBool()) {
                    return false;
                }
                out = val.GetBool();
                return true;
            case GraphParameterType::Int:
                if (!val.IsInt()) {
                    return false;
                }
                out = static_cast<int32_t>(val.GetInt());
                return true;
            case GraphParameterType::Float:
                if (!val.IsNumber() || !std::isfinite(val.GetDouble())) {
                    return false;
                }
                out = static_cast<float>(val.GetDouble());
                return true;
            case GraphParameterType::Vec3:
                if (!val.IsArray() || val.Size() != 3 || !val[0].IsNumber() || !val[1].IsNumber() || !val[2].IsNumber()) {
                    return false;
                }
                out = Vector3{static_cast<float>(val[0].GetDouble()), static_cast<float>(val[1].GetDouble()),
                              static_cast<float>(val[2].GetDouble())};
                return true;
            case GraphParameterType::END:
                break;
            }
            return false;
        }

        template <typename WriterT>
        void WriteParamValue(WriterT &w, const AnimationParam &val)
        {
            if (std::holds_alternative<bool>(val)) {
                w.Bool(std::get<bool>(val));
            } else if (std::holds_alternative<int32_t>(val)) {
                w.Int(std::get<int32_t>(val));
            } else if (std::holds_alternative<float>(val)) {
                w.Double(std::get<float>(val));
            } else if (std::holds_alternative<Vector3>(val)) {
                const auto &v = std::get<Vector3>(val);
                w.StartArray();
                w.Double(v.x);
                w.Double(v.y);
                w.Double(v.z);
                w.EndArray();
            }
        }

        template <typename WriterT>
        void WriteUuidOpt(WriterT &w, const char *key, const Uuid &id)
        {
            if (id) {
                w.Key(key);
                w.String(id.ToString().c_str());
            }
        }

        template <typename WriterT>
        void WriteVec3Arr(WriterT &w, const char *key, const Vector3 &v)
        {
            w.Key(key);
            w.StartArray();
            w.Double(v.x);
            w.Double(v.y);
            w.Double(v.z);
            w.EndArray();
        }
    } // namespace

    GraphValidation ParseGraphSource(std::string_view text, GraphSource &out, const Uuid &legacyDocument)
    {
        GraphSource     parsed;
        GraphValidation res;
        if (text.empty() || text.size() > kMaxGraphTextSize) {
            AddErr(res, "graph source is empty or exceeds 8 MiB");
            return res;
        }
        rapidjson::Document doc;
        doc.Parse(text.data(), text.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            AddErr(res, "graph source is not valid JSON");
            return res;
        }

        // Auto-migrate legacy empty `{}` or `{"version": 1}` documents.
        if (doc.MemberCount() == 0 || (doc.MemberCount() == 1 && doc.HasMember("version") && doc["version"].IsUint() && doc["version"].GetUint() == 1u)) {
            parsed.definition.version  = GRAPH_VERSION;
            parsed.definition.document = legacyDocument ? legacyDocument : Uuid::Create();
            auto v                     = ValidateGraphSource(parsed, GraphValidationMode::Draft);
            if (v) {
                out = std::move(parsed);
            }
            return v;
        }

        auto &def = parsed.definition;
        if (doc.HasMember("version")) {
            if (!doc["version"].IsUint()) {
                AddErr(res, "graph source 'version' must be unsigned integer", AnimationError::UnsupportedVersion);
                return res;
            }
            const uint32_t v = doc["version"].GetUint();
            if (v != GRAPH_VERSION && v != GRAPH_LEGACY_VERSION) {
                AddErr(res, "unsupported graph source version", AnimationError::UnsupportedVersion);
                return res;
            }
            def.version = GRAPH_VERSION; // Upgrade v2 -> v3 cleanly in memory.
        }
        if (!ReadUuidField(doc, "document", def.document) || !ReadUuidField(doc, "skeleton", def.skeleton) ||
            !ReadUuidField(doc, "output", def.output)) {
            AddErr(res, "invalid top-level UUID field in graph source");
            return res;
        }
        if (!def.document) {
            def.document = legacyDocument ? legacyDocument : Uuid::Create();
        }
        if (doc.HasMember("locomotionRootBone") && doc["locomotionRootBone"].IsString()) {
            def.locomotionRootBone = doc["locomotionRootBone"].GetString();
        }

        // Parameters.
        std::unordered_map<Uuid, GraphParameterType> paramTypeById;
        if (doc.HasMember("parameters")) {
            if (!doc["parameters"].IsArray()) {
                AddErr(res, "'parameters' must be array");
                return res;
            }
            for (const auto &pv : doc["parameters"].GetArray()) {
                if (!pv.IsObject() || !pv.HasMember("name") || !pv["name"].IsString()) {
                    AddErr(res, "invalid parameter object");
                    return res;
                }
                GraphParameter p;
                if (!ReadUuidField(pv, "id", p.id)) {
                    AddErr(res, "invalid parameter id");
                    return res;
                }
                p.name = pv["name"].GetString();
                if (pv.HasMember("type")) {
                    if (pv["type"].IsString()) {
                        if (!ParseGraphParameterType(pv["type"].GetString(), p.type)) {
                            AddErr(res, "invalid parameter type string");
                            return res;
                        }
                    } else if (pv["type"].IsUint() && IsValidGraphParameterType(pv["type"].GetUint())) {
                        p.type = static_cast<GraphParameterType>(pv["type"].GetUint());
                    } else {
                        AddErr(res, "invalid parameter type value");
                        return res;
                    }
                }
                if (pv.HasMember("default")) {
                    if (!ReadParamValue(pv["default"], p.type, p.defaultValue)) {
                        AddErr(res, "parameter default value mismatches type for " + p.name);
                        return res;
                    }
                } else {
                    switch (p.type) {
                    case GraphParameterType::Bool:
                    case GraphParameterType::Trigger: p.defaultValue = false; break;
                    case GraphParameterType::Int:     p.defaultValue = int32_t{0}; break;
                    case GraphParameterType::Float:   p.defaultValue = 0.f; break;
                    case GraphParameterType::Vec3:    p.defaultValue = VEC3_ZERO; break;
                    case GraphParameterType::END:     break;
                    }
                }
                paramTypeById[p.id] = p.type;
                def.parameters.push_back(std::move(p));
            }
        }

        // Bone masks.
        if (doc.HasMember("boneMasks")) {
            if (!doc["boneMasks"].IsArray()) {
                AddErr(res, "'boneMasks' must be array");
                return res;
            }
            for (const auto &mv : doc["boneMasks"].GetArray()) {
                if (!mv.IsObject() || !mv.HasMember("name") || !mv["name"].IsString()) {
                    AddErr(res, "invalid boneMask object");
                    return res;
                }
                GraphBoneMask m;
                if (!ReadUuidField(mv, "id", m.id)) {
                    AddErr(res, "invalid boneMask id");
                    return res;
                }
                m.name = mv["name"].GetString();
                if (mv.HasMember("includeDescendants") && mv["includeDescendants"].IsBool()) {
                    m.includeDescendants = mv["includeDescendants"].GetBool();
                }
                if (mv.HasMember("bones") && mv["bones"].IsArray()) {
                    for (const auto &bn : mv["bones"].GetArray()) {
                        if (bn.IsString()) {
                            m.bones.emplace_back(bn.GetString());
                        }
                    }
                }
                def.boneMasks.push_back(std::move(m));
            }
        }

        // Nodes.
        if (doc.HasMember("nodes")) {
            if (!doc["nodes"].IsArray()) {
                AddErr(res, "'nodes' must be array");
                return res;
            }
            for (const auto &nv : doc["nodes"].GetArray()) {
                if (!nv.IsObject()) {
                    AddErr(res, "invalid node entry");
                    return res;
                }
                GraphNode n;
                if (!ReadUuidField(nv, "id", n.id) || !ReadUuidField(nv, "clip", n.clip) ||
                    !ReadUuidField(nv, "alphaParameter", n.alphaParameter) || !ReadUuidField(nv, "xParameter", n.xParameter) ||
                    !ReadUuidField(nv, "yParameter", n.yParameter) || !ReadUuidField(nv, "boneMask", n.boneMask) ||
                    !ReadUuidField(nv, "targetParameter", n.targetParameter) || !ReadUuidField(nv, "poleParameter", n.poleParameter) ||
                    !ReadUuidField(nv, "entryState", n.entryState)) {
                    AddErr(res, "invalid UUID in graph node");
                    return res;
                }
                if (nv.HasMember("kind")) {
                    if (nv["kind"].IsString()) {
                        if (!ParseGraphNodeKind(nv["kind"].GetString(), n.kind)) {
                            AddErr(res, "unknown node kind");
                            return res;
                        }
                    } else if (nv["kind"].IsUint() && IsValidGraphNodeKind(nv["kind"].GetUint())) {
                        n.kind = static_cast<GraphNodeKind>(nv["kind"].GetUint());
                    } else {
                        AddErr(res, "invalid node kind");
                        return res;
                    }
                }
                if (nv.HasMember("name") && nv["name"].IsString()) { n.name = nv["name"].GetString(); }
                if (nv.HasMember("loop") && nv["loop"].IsBool()) { n.loop = nv["loop"].GetBool(); }
                if (nv.HasMember("playRate") && nv["playRate"].IsNumber()) { n.playRate = static_cast<float>(nv["playRate"].GetDouble()); }
                if (nv.HasMember("syncGroup") && nv["syncGroup"].IsString()) { n.syncGroup = nv["syncGroup"].GetString(); }
                if (nv.HasMember("alpha") && nv["alpha"].IsNumber()) { n.alpha = static_cast<float>(nv["alpha"].GetDouble()); }
                if (nv.HasMember("blendMode")) {
                    if (!nv["blendMode"].IsUint() || !IsValidPoseBlendMode(nv["blendMode"].GetUint())) {
                        AddErr(res, "invalid node blendMode");
                        return res;
                    }
                    n.blendMode = static_cast<PoseBlendMode>(nv["blendMode"].GetUint());
                }
                if (nv.HasMember("cacheName") && nv["cacheName"].IsString()) { n.cacheName = nv["cacheName"].GetString(); }
                if (nv.HasMember("slotName") && nv["slotName"].IsString()) { n.slotName = nv["slotName"].GetString(); }
                if (nv.HasMember("boneName") && nv["boneName"].IsString()) { n.boneName = nv["boneName"].GetString(); }
                if (nv.HasMember("midBoneName") && nv["midBoneName"].IsString()) { n.midBoneName = nv["midBoneName"].GetString(); }
                if (nv.HasMember("tipBoneName") && nv["tipBoneName"].IsString()) { n.tipBoneName = nv["tipBoneName"].GetString(); }
                if (nv.HasMember("chainBoneNames") && nv["chainBoneNames"].IsArray()) {
                    for (const auto &bn : nv["chainBoneNames"].GetArray()) {
                        if (bn.IsString()) { n.chainBoneNames.emplace_back(bn.GetString()); }
                    }
                }
                if (!ReadVec3Field(nv, "targetPosition", n.targetPosition, VEC3_ZERO) ||
                    !ReadVec3Field(nv, "polePosition", n.polePosition, {0.f, 0.f, 1.f}) ||
                    !ReadVec3Field(nv, "forwardAxis", n.forwardAxis, {0.f, 0.f, 1.f}) ||
                    !ReadVec3Field(nv, "modifyTranslation", n.modifyDelta.translation, VEC3_ZERO) ||
                    !ReadVec3Field(nv, "modifyScale", n.modifyDelta.scale, VEC3_ONE)) {
                    AddErr(res, "invalid vector field in graph node");
                    return res;
                }
                if (nv.HasMember("modifyRotation")) {
                    const auto &q = nv["modifyRotation"];
                    if (!q.IsArray() || q.Size() != 4 || !q[0].IsNumber() || !q[1].IsNumber() || !q[2].IsNumber() || !q[3].IsNumber()) {
                        AddErr(res, "modifyRotation must be [x,y,z,w] numbers");
                        return res;
                    }
                    Quaternion rot(static_cast<float>(q[3].GetDouble()), static_cast<float>(q[0].GetDouble()),
                                   static_cast<float>(q[1].GetDouble()), static_cast<float>(q[2].GetDouble()));
                    if (!IsFiniteQuat(rot) || rot.Dot(rot) <= 1e-8f) {
                        AddErr(res, "modifyRotation must be finite and non-zero");
                        return res;
                    }
                    rot.Normalize();
                    n.modifyDelta.rotation = rot;
                }
                if (nv.HasMember("maxAngleDeg") && nv["maxAngleDeg"].IsNumber()) { n.maxAngleDeg = static_cast<float>(nv["maxAngleDeg"].GetDouble()); }
                if (nv.HasMember("maxIterations") && nv["maxIterations"].IsUint()) { n.maxIterations = nv["maxIterations"].GetUint(); }
                if (nv.HasMember("usePoleVector") && nv["usePoleVector"].IsBool()) { n.usePoleVector = nv["usePoleVector"].GetBool(); }
                if (nv.HasMember("samples") && nv["samples"].IsArray()) {
                    for (const auto &sv : nv["samples"].GetArray()) {
                        if (!sv.IsObject()) {
                            AddErr(res, "invalid BlendSpace sample");
                            return res;
                        }
                        BlendSpaceSample s;
                        if (!ReadUuidField(sv, "clip", s.clip)) {
                            AddErr(res, "invalid BlendSpace sample clip UUID");
                            return res;
                        }
                        if (sv.HasMember("x") && sv["x"].IsNumber()) { s.x = static_cast<float>(sv["x"].GetDouble()); }
                        if (sv.HasMember("y") && sv["y"].IsNumber()) { s.y = static_cast<float>(sv["y"].GetDouble()); }
                        if (sv.HasMember("playRate") && sv["playRate"].IsNumber()) { s.playRate = static_cast<float>(sv["playRate"].GetDouble()); }
                        n.samples.push_back(s);
                    }
                }
                def.nodes.push_back(std::move(n));
            }
        }

        // Links.
        if (doc.HasMember("links")) {
            if (!doc["links"].IsArray()) {
                AddErr(res, "'links' must be array");
                return res;
            }
            for (const auto &lv : doc["links"].GetArray()) {
                if (!lv.IsObject()) {
                    AddErr(res, "invalid link entry");
                    return res;
                }
                GraphLink l;
                if (!ReadUuidField(lv, "id", l.id) || !ReadUuidField(lv, "fromNode", l.fromNode) || !ReadUuidField(lv, "toNode", l.toNode)) {
                    AddErr(res, "invalid UUID in graph link");
                    return res;
                }
                auto readPin = [&](const char *key, GraphPin &dst) -> bool {
                    if (!lv.HasMember(key)) { return true; }
                    if (lv[key].IsString()) { return ParseGraphPin(lv[key].GetString(), dst); }
                    if (lv[key].IsUint() && IsValidGraphPin(lv[key].GetUint())) { dst = static_cast<GraphPin>(lv[key].GetUint()); return true; }
                    return false;
                };
                if (!readPin("fromPin", l.fromPin) || !readPin("toPin", l.toPin)) {
                    AddErr(res, "invalid pin in graph link");
                    return res;
                }
                def.links.push_back(l);
            }
        }

        // States.
        if (doc.HasMember("states")) {
            if (!doc["states"].IsArray()) {
                AddErr(res, "'states' must be array");
                return res;
            }
            for (const auto &sv : doc["states"].GetArray()) {
                if (!sv.IsObject()) {
                    AddErr(res, "invalid state entry");
                    return res;
                }
                GraphState s;
                if (!ReadUuidField(sv, "id", s.id) || !ReadUuidField(sv, "ownerMachine", s.ownerMachine) || !ReadUuidField(sv, "output", s.output)) {
                    AddErr(res, "invalid UUID in graph state");
                    return res;
                }
                if (sv.HasMember("name") && sv["name"].IsString()) { s.name = sv["name"].GetString(); }
                if (sv.HasMember("enterEvent") && sv["enterEvent"].IsString()) { s.enterEvent = sv["enterEvent"].GetString(); }
                if (sv.HasMember("exitEvent") && sv["exitEvent"].IsString()) { s.exitEvent = sv["exitEvent"].GetString(); }
                def.states.push_back(std::move(s));
            }
        }

        // Transitions.
        if (doc.HasMember("transitions")) {
            if (!doc["transitions"].IsArray()) {
                AddErr(res, "'transitions' must be array");
                return res;
            }
            for (const auto &tv : doc["transitions"].GetArray()) {
                if (!tv.IsObject()) {
                    AddErr(res, "invalid transition entry");
                    return res;
                }
                GraphTransition tr;
                if (!ReadUuidField(tv, "id", tr.id) || !ReadUuidField(tv, "ownerMachine", tr.ownerMachine) ||
                    !ReadUuidField(tv, "from", tr.from) || !ReadUuidField(tv, "to", tr.to) ||
                    !ReadUuidField(tv, "timeSourceNode", tr.timeSourceNode)) {
                    AddErr(res, "invalid UUID in graph transition");
                    return res;
                }
                if (tv.HasMember("fromAnyState") && tv["fromAnyState"].IsBool()) { tr.fromAnyState = tv["fromAnyState"].GetBool(); }
                if (tv.HasMember("priority") && tv["priority"].IsInt()) { tr.priority = tv["priority"].GetInt(); }
                if (tv.HasMember("duration") && tv["duration"].IsNumber()) { tr.duration = static_cast<float>(tv["duration"].GetDouble()); }
                if (tv.HasMember("blendMode")) {
                    if (!tv["blendMode"].IsUint() || !IsValidGraphTransitionBlendMode(tv["blendMode"].GetUint())) {
                        AddErr(res, "invalid transition blendMode");
                        return res;
                    }
                    tr.blendMode = static_cast<GraphTransitionBlendMode>(tv["blendMode"].GetUint());
                }
                if (tv.HasMember("curve")) {
                    if (!tv["curve"].IsUint() || !IsValidGraphTransitionCurve(tv["curve"].GetUint())) {
                        AddErr(res, "invalid transition curve");
                        return res;
                    }
                    tr.curve = static_cast<GraphTransitionCurve>(tv["curve"].GetUint());
                }
                if (tv.HasMember("interruptible") && tv["interruptible"].IsBool()) { tr.interruptible = tv["interruptible"].GetBool(); }
                if (tv.HasMember("hasExitTime") && tv["hasExitTime"].IsBool()) { tr.hasExitTime = tv["hasExitTime"].GetBool(); }
                if (tv.HasMember("exitTime") && tv["exitTime"].IsNumber()) { tr.exitTime = static_cast<float>(tv["exitTime"].GetDouble()); }
                if (tv.HasMember("combine")) {
                    if (!tv["combine"].IsUint() || !IsValidGraphConditionCombine(tv["combine"].GetUint())) {
                        AddErr(res, "invalid transition combine");
                        return res;
                    }
                    tr.combine = static_cast<GraphConditionCombine>(tv["combine"].GetUint());
                }
                if (tv.HasMember("conditions") && tv["conditions"].IsArray()) {
                    for (const auto &cv : tv["conditions"].GetArray()) {
                        if (!cv.IsObject()) {
                            AddErr(res, "invalid condition entry");
                            return res;
                        }
                        GraphCondition c;
                        if (!ReadUuidField(cv, "parameter", c.parameter)) {
                            AddErr(res, "invalid condition parameter UUID");
                            return res;
                        }
                        if (cv.HasMember("comparison")) {
                            if (cv["comparison"].IsString()) {
                                if (!ParseGraphComparison(cv["comparison"].GetString(), c.comparison)) {
                                    AddErr(res, "invalid condition comparison");
                                    return res;
                                }
                            } else if (cv["comparison"].IsUint() && IsValidGraphComparison(cv["comparison"].GetUint())) {
                                c.comparison = static_cast<GraphComparison>(cv["comparison"].GetUint());
                            } else {
                                AddErr(res, "invalid condition comparison value");
                                return res;
                            }
                        }
                        const auto ptIt = paramTypeById.find(c.parameter);
                        if (ptIt != paramTypeById.end() && cv.HasMember("value")) {
                            if (!ReadParamValue(cv["value"], ptIt->second, c.value)) {
                                AddErr(res, "condition value does not match parameter type");
                                return res;
                            }
                        }
                        tr.conditions.push_back(std::move(c));
                    }
                }
                def.transitions.push_back(std::move(tr));
            }
        }

        // Editor layout.
        if (doc.HasMember("editor") && doc["editor"].IsObject()) {
            const auto &ed = doc["editor"];
            if (ed.HasMember("panX") && ed["panX"].IsNumber()) { parsed.editor.panX = static_cast<float>(ed["panX"].GetDouble()); }
            if (ed.HasMember("panY") && ed["panY"].IsNumber()) { parsed.editor.panY = static_cast<float>(ed["panY"].GetDouble()); }
            if (ed.HasMember("zoom") && ed["zoom"].IsNumber()) { parsed.editor.zoom = static_cast<float>(ed["zoom"].GetDouble()); }
            if (ed.HasMember("nodes") && ed["nodes"].IsArray()) {
                for (const auto &np : ed["nodes"].GetArray()) {
                    if (!np.IsObject()) { continue; }
                    GraphNodePosition pos;
                    if (!ReadUuidField(np, "node", pos.node)) {
                        AddErr(res, "invalid editor node UUID");
                        return res;
                    }
                    if (np.HasMember("x") && np["x"].IsNumber()) { pos.x = static_cast<float>(np["x"].GetDouble()); }
                    if (np.HasMember("y") && np["y"].IsNumber()) { pos.y = static_cast<float>(np["y"].GetDouble()); }
                    parsed.editor.nodes.push_back(pos);
                }
            }
        }

        auto v = ValidateGraphSource(parsed, GraphValidationMode::Draft);
        if (v) {
            out = std::move(parsed);
        }
        return v;
    }

    GraphValidation WriteGraphSource(const GraphSource &source, std::string &out, bool includeEditor)
    {
        auto validation = ValidateGraphSource(source, GraphValidationMode::Draft);
        if (!validation) {
            return validation;
        }

        // Single-pass RapidJSON serialization (zero intermediate double-parsing).
        rapidjson::StringBuffer                          buf;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
        const auto                                      &def = source.definition;

        w.StartObject();
        w.Key("version");
        w.Uint(GRAPH_VERSION);
        WriteUuidOpt(w, "document", def.document);
        WriteUuidOpt(w, "skeleton", def.skeleton);
        WriteUuidOpt(w, "output", def.output);
        if (!def.locomotionRootBone.empty()) {
            w.Key("locomotionRootBone");
            w.String(def.locomotionRootBone.c_str());
        }

        w.Key("parameters");
        w.StartArray();
        for (const auto &p : def.parameters) {
            w.StartObject();
            WriteUuidOpt(w, "id", p.id);
            w.Key("name");
            w.String(p.name.c_str());
            w.Key("type");
            w.String(GraphParameterTypeToString(p.type));
            w.Key("default");
            WriteParamValue(w, p.defaultValue);
            w.EndObject();
        }
        w.EndArray();

        if (!def.boneMasks.empty()) {
            w.Key("boneMasks");
            w.StartArray();
            for (const auto &m : def.boneMasks) {
                w.StartObject();
                WriteUuidOpt(w, "id", m.id);
                w.Key("name");
                w.String(m.name.c_str());
                w.Key("includeDescendants");
                w.Bool(m.includeDescendants);
                w.Key("bones");
                w.StartArray();
                for (const auto &bn : m.bones) {
                    w.String(bn.c_str());
                }
                w.EndArray();
                w.EndObject();
            }
            w.EndArray();
        }

        w.Key("nodes");
        w.StartArray();
        for (const auto &n : def.nodes) {
            w.StartObject();
            WriteUuidOpt(w, "id", n.id);
            w.Key("kind");
            w.String(GraphNodeKindToString(n.kind));
            w.Key("name");
            w.String(n.name.c_str());
            WriteUuidOpt(w, "clip", n.clip);
            if (n.kind == GraphNodeKind::Clip || n.kind == GraphNodeKind::BlendSpace1D || n.kind == GraphNodeKind::BlendSpace2D) {
                w.Key("loop");
                w.Bool(n.loop);
                w.Key("playRate");
                w.Double(n.playRate);
                if (!n.syncGroup.empty()) {
                    w.Key("syncGroup");
                    w.String(n.syncGroup.c_str());
                }
            }
            if (n.kind == GraphNodeKind::Blend2 || n.kind == GraphNodeKind::LayeredBoneBlend || n.kind == GraphNodeKind::AdditiveBlend ||
                n.kind == GraphNodeKind::ModifyBone || n.kind == GraphNodeKind::TwoBoneIK || n.kind == GraphNodeKind::LookAt ||
                n.kind == GraphNodeKind::FABRIK) {
                w.Key("alpha");
                w.Double(n.alpha);
                WriteUuidOpt(w, "alphaParameter", n.alphaParameter);
            }
            if (n.kind == GraphNodeKind::LayeredBoneBlend || n.kind == GraphNodeKind::AdditiveBlend) {
                w.Key("blendMode");
                w.Uint(static_cast<uint32_t>(n.blendMode));
                WriteUuidOpt(w, "boneMask", n.boneMask);
            }
            if (n.kind == GraphNodeKind::BlendSpace1D || n.kind == GraphNodeKind::BlendSpace2D) {
                WriteUuidOpt(w, "xParameter", n.xParameter);
                WriteUuidOpt(w, "yParameter", n.yParameter);
                w.Key("samples");
                w.StartArray();
                for (const auto &s : n.samples) {
                    w.StartObject();
                    WriteUuidOpt(w, "clip", s.clip);
                    w.Key("x");
                    w.Double(s.x);
                    if (n.kind == GraphNodeKind::BlendSpace2D) {
                        w.Key("y");
                        w.Double(s.y);
                    }
                    w.Key("playRate");
                    w.Double(s.playRate);
                    w.EndObject();
                }
                w.EndArray();
            }
            if (!n.cacheName.empty()) {
                w.Key("cacheName");
                w.String(n.cacheName.c_str());
            }
            if (!n.slotName.empty()) {
                w.Key("slotName");
                w.String(n.slotName.c_str());
            }
            if (!n.boneName.empty()) {
                w.Key("boneName");
                w.String(n.boneName.c_str());
            }
            if (!n.midBoneName.empty()) {
                w.Key("midBoneName");
                w.String(n.midBoneName.c_str());
            }
            if (!n.tipBoneName.empty()) {
                w.Key("tipBoneName");
                w.String(n.tipBoneName.c_str());
            }
            if (!n.chainBoneNames.empty()) {
                w.Key("chainBoneNames");
                w.StartArray();
                for (const auto &bn : n.chainBoneNames) {
                    w.String(bn.c_str());
                }
                w.EndArray();
            }
            if (n.kind == GraphNodeKind::ModifyBone) {
                WriteVec3Arr(w, "modifyTranslation", n.modifyDelta.translation);
                WriteVec3Arr(w, "modifyScale", n.modifyDelta.scale);
                w.Key("modifyRotation");
                w.StartArray();
                w.Double(n.modifyDelta.rotation.x);
                w.Double(n.modifyDelta.rotation.y);
                w.Double(n.modifyDelta.rotation.z);
                w.Double(n.modifyDelta.rotation.w);
                w.EndArray();
            }
            if (n.kind == GraphNodeKind::TwoBoneIK || n.kind == GraphNodeKind::LookAt || n.kind == GraphNodeKind::FABRIK) {
                WriteVec3Arr(w, "targetPosition", n.targetPosition);
                WriteUuidOpt(w, "targetParameter", n.targetParameter);
            }
            if (n.kind == GraphNodeKind::TwoBoneIK) {
                WriteVec3Arr(w, "polePosition", n.polePosition);
                WriteUuidOpt(w, "poleParameter", n.poleParameter);
                w.Key("usePoleVector");
                w.Bool(n.usePoleVector);
            }
            if (n.kind == GraphNodeKind::LookAt) {
                WriteVec3Arr(w, "forwardAxis", n.forwardAxis);
                w.Key("maxAngleDeg");
                w.Double(n.maxAngleDeg);
            }
            if (n.kind == GraphNodeKind::FABRIK) {
                w.Key("maxIterations");
                w.Uint(n.maxIterations);
            }
            if (n.kind == GraphNodeKind::StateMachine) {
                WriteUuidOpt(w, "entryState", n.entryState);
            }
            w.EndObject();
        }
        w.EndArray();

        w.Key("links");
        w.StartArray();
        for (const auto &l : def.links) {
            w.StartObject();
            WriteUuidOpt(w, "id", l.id);
            WriteUuidOpt(w, "fromNode", l.fromNode);
            w.Key("fromPin");
            w.String(GraphPinToString(l.fromPin));
            WriteUuidOpt(w, "toNode", l.toNode);
            w.Key("toPin");
            w.String(GraphPinToString(l.toPin));
            w.EndObject();
        }
        w.EndArray();

        w.Key("states");
        w.StartArray();
        for (const auto &s : def.states) {
            w.StartObject();
            WriteUuidOpt(w, "id", s.id);
            w.Key("name");
            w.String(s.name.c_str());
            WriteUuidOpt(w, "ownerMachine", s.ownerMachine);
            WriteUuidOpt(w, "output", s.output);
            if (!s.enterEvent.empty()) {
                w.Key("enterEvent");
                w.String(s.enterEvent.c_str());
            }
            if (!s.exitEvent.empty()) {
                w.Key("exitEvent");
                w.String(s.exitEvent.c_str());
            }
            w.EndObject();
        }
        w.EndArray();

        w.Key("transitions");
        w.StartArray();
        for (const auto &tr : def.transitions) {
            w.StartObject();
            WriteUuidOpt(w, "id", tr.id);
            WriteUuidOpt(w, "ownerMachine", tr.ownerMachine);
            WriteUuidOpt(w, "from", tr.from);
            if (tr.fromAnyState) {
                w.Key("fromAnyState");
                w.Bool(true);
            }
            WriteUuidOpt(w, "to", tr.to);
            w.Key("priority");
            w.Int(tr.priority);
            w.Key("duration");
            w.Double(tr.duration);
            w.Key("blendMode");
            w.Uint(static_cast<uint32_t>(tr.blendMode));
            w.Key("curve");
            w.Uint(static_cast<uint32_t>(tr.curve));
            w.Key("interruptible");
            w.Bool(tr.interruptible);
            w.Key("hasExitTime");
            w.Bool(tr.hasExitTime);
            WriteUuidOpt(w, "timeSourceNode", tr.timeSourceNode);
            w.Key("exitTime");
            w.Double(tr.exitTime);
            w.Key("combine");
            w.Uint(static_cast<uint32_t>(tr.combine));
            w.Key("conditions");
            w.StartArray();
            for (const auto &c : tr.conditions) {
                w.StartObject();
                WriteUuidOpt(w, "parameter", c.parameter);
                w.Key("comparison");
                w.String(GraphComparisonToString(c.comparison));
                w.Key("value");
                WriteParamValue(w, c.value);
                w.EndObject();
            }
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();

        if (includeEditor) {
            w.Key("editor");
            w.StartObject();
            w.Key("panX");
            w.Double(source.editor.panX);
            w.Key("panY");
            w.Double(source.editor.panY);
            w.Key("zoom");
            w.Double(source.editor.zoom);
            w.Key("nodes");
            w.StartArray();
            for (const auto &np : source.editor.nodes) {
                w.StartObject();
                WriteUuidOpt(w, "node", np.node);
                w.Key("x");
                w.Double(np.x);
                w.Key("y");
                w.Double(np.y);
                w.EndObject();
            }
            w.EndArray();
            w.EndObject();
        }

        w.EndObject();
        out.assign(buf.GetString(), buf.GetSize());
        return validation;
    }

} // namespace sky::animation
