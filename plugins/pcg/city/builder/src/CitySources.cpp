//
// Created on 2026/12/02.
//

#include "CitySources.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <content/scene/SceneLayer.h>
#include <core/hash/Sha256.h>
#include <framework/serialization/SerializationContext.h>
#include <iterator>
#include <limits>
#include <meshoptimizer.h>
#include <set>
#include <tuple>

namespace sky::pcg::city {
    using namespace json;
    bool UuidText(std::string_view text)
    {
        if (text.size() != 36)
            return false;
        for (size_t i = 0; i < text.size(); ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23) {
                if (text[i] != '-')
                    return false;
            } else if (GetDigit(text[i]) == std::string::npos)
                return false;
        }
        return static_cast<bool>(Uuid::CreateFromString(text));
    }
    bool DigestBytes(std::span<const uint8_t> bytes, std::string &output)
    {
        const auto  digest = Sha256(bytes);
        std::string result;
        for (uint8_t byte : digest) {
            result += "0123456789abcdef"[byte >> 4];
            result += "0123456789abcdef"[byte & 15];
        }
        output = std::move(result);
        return true;
    }
    bool DigestJson(const Value &value, std::string &output)
    {
        std::string encoded;
        if (!Encode(value, encoded, true))
            return false;
        const std::vector<uint8_t> bytes(encoded.begin(), encoded.end());
        return DigestBytes(bytes, output);
    }
    namespace {
        struct BudgetContribution {
            std::string owner, sample;
            uint64_t    amount = 0, placements = 0;
            bool        overflow = false;
        };
        using BudgetContributions = std::map<std::string, BudgetContribution>;

        bool AddBudgetValue(uint64_t &total, uint64_t value)
        {
            if (value > std::numeric_limits<uint64_t>::max() - total) {
                total = std::numeric_limits<uint64_t>::max();
                return false;
            }
            total += value;
            return true;
        }
        void
        AddContribution(BudgetContributions &values, const std::string &key, const std::string &owner, const std::string &sample, uint64_t amount)
        {
            auto &value = values[key];
            if (value.placements == 0 || owner < value.owner)
                value.owner = owner;
            if (value.placements == 0 || sample < value.sample)
                value.sample = sample;
            ++value.placements;
            value.overflow |= !AddBudgetValue(value.amount, amount);
        }
        std::string BudgetValue(uint64_t value, bool overflow = false)
        {
            return overflow ? "overflow" : std::to_string(value);
        }
        std::string DiagnosticName(std::string_view name)
        {
            constexpr size_t limit = 96;
            auto             end   = std::min(limit, name.size());
            while (end < name.size() && end > 0 && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80)
                --end;
            return std::string(name.substr(0, end)) + (end < name.size() ? "..." : "");
        }
        ProductStatus BudgetFailure(const char                *scope,
                                    const char                *dimension,
                                    uint64_t                   measured,
                                    uint64_t                   limit,
                                    const BudgetContributions &contributions,
                                    std::string                context  = {},
                                    bool                       overflow = false)
        {
            std::string message = std::string("v2 ") + scope + " budget exceeded: dimension=" + dimension +
                                  " measured=" + BudgetValue(measured, overflow) + " limit=" + std::to_string(limit);
            if (!context.empty())
                message += " " + context;
            std::vector<const BudgetContribution *> ordered;
            for (const auto &[key, value] : contributions)
                ordered.push_back(&value);
            std::sort(ordered.begin(), ordered.end(), [](const auto *a, const auto *b) {
                if (a->overflow != b->overflow)
                    return a->overflow;
                if (a->amount != b->amount)
                    return a->amount > b->amount;
                return std::tie(a->owner, a->sample) < std::tie(b->owner, b->sample);
            });
            message += " contributors=[";
            const auto count = std::min<size_t>(4, ordered.size());
            for (size_t i = 0; i < count; ++i) {
                const auto &value = *ordered[i];
                if (i != 0)
                    message += "; ";
                message += DiagnosticName(value.owner) + " amount=" + BudgetValue(value.amount, value.overflow) +
                           " placements=" + std::to_string(value.placements) + " sample=" + DiagnosticName(value.sample);
            }
            message += "] omitted=" + std::to_string(ordered.size() - count);
            return {ProductError::InvalidData, std::move(message)};
        }

        void U32(std::vector<uint8_t> &bytes, uint32_t value)
        {
            for (uint32_t i = 0; i < 4; ++i)
                bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
        }
        bool Glb(const CityCell &cell, const Value &appearance, std::vector<uint8_t> &output)
        {
            rapidjson::Document doc;
            auto               &a = doc.GetAllocator();
            Value views(rapidjson::kArrayType), accessors(rapidjson::kArrayType), primitives(rapidjson::kArrayType), materials(rapidjson::kArrayType);
            std::vector<uint8_t> binary;
            if (!appearance.IsObject() || !appearance.HasMember("materials") || !appearance["materials"].IsObject())
                return false;
            for (const auto &[material, bucket] : cell) {
                const auto count = static_cast<uint32_t>(bucket.vertices.size());
                if (!count)
                    return false;
                const uint32_t view = views.Size();
                views.PushBack(Object({{"buffer", Value(0)},
                                       {"byteOffset", Value(static_cast<uint64_t>(binary.size()))},
                                       {"byteLength", Value(uint64_t{count} * 32)},
                                       {"byteStride", Value(32)},
                                       {"target", Value(34962)}},
                                      a),
                               a);
                for (const auto &v : bucket.vertices)
                    for (double n : v) {
                        const float f = static_cast<float>(n);
                        if (!std::isfinite(f))
                            return false;
                        U32(binary, std::bit_cast<uint32_t>(f));
                    }
                Value          attrs(rapidjson::kObjectType);
                const char    *names[]   = {"POSITION", "NORMAL", "TEXCOORD_0"};
                const uint32_t offsets[] = {0, 12, 24};
                for (uint32_t attr = 0; attr < 3; ++attr) {
                    auto accessor = Object({{"bufferView", Value(view)},
                                            {"byteOffset", Value(offsets[attr])},
                                            {"componentType", Value(5126)},
                                            {"count", Value(count)},
                                            {"type", Text(attr == 2 ? "VEC2" : "VEC3", a)}},
                                           a);
                    if (attr == 0) {
                        std::array<double, 3> low{}, high{};
                        for (size_t i = 0; i < 3; ++i)
                            low[i] = high[i] = bucket.vertices.front()[i];
                        for (const auto &v : bucket.vertices)
                            for (size_t i = 0; i < 3; ++i) {
                                low[i]  = std::min(low[i], v[i]);
                                high[i] = std::max(high[i], v[i]);
                            }
                        accessor.AddMember("min", Numbers(low, a), a);
                        accessor.AddMember("max", Numbers(high, a), a);
                    }
                    attrs.AddMember(Text(names[attr], a), Value(accessors.Size()), a);
                    accessors.PushBack(accessor, a);
                }
                const uint32_t indices = accessors.Size();
                accessors.PushBack(
                    Object(
                        {{"bufferView", Value(views.Size())}, {"componentType", Value(5125)}, {"count", Value(count)}, {"type", Text("SCALAR", a)}},
                        a),
                    a);
                views.PushBack(Object({{"buffer", Value(0)},
                                       {"byteOffset", Value(static_cast<uint64_t>(binary.size()))},
                                       {"byteLength", Value(uint64_t{count} * 4)},
                                       {"target", Value(34963)}},
                                      a),
                               a);
                for (uint32_t i = 0; i < count; ++i)
                    U32(binary, i);
                const auto found = appearance["materials"].FindMember(material.c_str());
                if (found == appearance["materials"].MemberEnd())
                    return false;
                const auto &spec = found->value;
                if (!spec.IsObject() || !spec.HasMember("color") || !spec["color"].IsArray() || spec["color"].Size() != 3 ||
                    !spec.HasMember("roughness") || !spec["roughness"].IsNumber() || !spec.HasMember("metallic") || !spec["metallic"].IsNumber())
                    return false;
                Value color(rapidjson::kArrayType);
                for (const auto &v : spec["color"].GetArray()) {
                    if (!v.IsNumber() || v.GetDouble() < 0 || v.GetDouble() > 1)
                        return false;
                    color.PushBack(Value(std::pow(v.GetDouble(), 2.2)), a);
                }
                color.PushBack(1, a);
                materials.PushBack(Object({{"name", Text(material, a)},
                                           {"pbrMetallicRoughness", Object({{"baseColorFactor", std::move(color)},
                                                                            {"roughnessFactor", Copy(spec["roughness"], a)},
                                                                            {"metallicFactor", Copy(spec["metallic"], a)}},
                                                                           a)}},
                                          a),
                                   a);
                primitives.PushBack(
                    Object({{"attributes", std::move(attrs)}, {"indices", Value(indices)}, {"material", Value(materials.Size() - 1)}}, a), a);
            }
            auto        root = Object({{"asset", Object({{"version", Text("2.0", a)}, {"generator", Text("SkyEngine City PoC", a)}}, a)},
                                       {"scene", Value(0)},
                                       {"scenes", Array({Object({{"nodes", Array({Value(0)}, a)}}, a)}, a)},
                                       {"nodes", Array({Object({{"mesh", Value(0)}}, a)}, a)},
                                       {"meshes", Array({Object({{"primitives", std::move(primitives)}}, a)}, a)},
                                       {"materials", std::move(materials)},
                                       {"buffers", Array({Object({{"byteLength", Value(static_cast<uint64_t>(binary.size()))}}, a)}, a)},
                                       {"bufferViews", std::move(views)},
                                       {"accessors", std::move(accessors)}},
                                      a);
            std::string encoded;
            if (!Encode(root, encoded))
                return false;
            while (encoded.size() % 4)
                encoded += ' ';
            while (binary.size() % 4)
                binary.push_back(0);
            const auto total = 28 + encoded.size() + binary.size();
            if (total > std::numeric_limits<uint32_t>::max())
                return false;
            U32(output, 0x46546c67);
            U32(output, 2);
            U32(output, static_cast<uint32_t>(total));
            U32(output, static_cast<uint32_t>(encoded.size()));
            U32(output, 0x4e4f534a);
            output.insert(output.end(), encoded.begin(), encoded.end());
            U32(output, static_cast<uint32_t>(binary.size()));
            U32(output, 0x004e4942);
            output.insert(output.end(), binary.begin(), binary.end());
            return true;
        }
        Value *Identity(rapidjson::Document &records, const std::string &name, const Uuid &ns)
        {
            for (auto &item : records.GetArray())
                if (name == item["file"].GetString())
                    return &item;
            auto &a = records.GetAllocator();
            records.PushBack(Object({{"file", Text(name, a)}, {"id", Text(Uuid::CreateNameV5(ns, name).ToString(), a)}}, a), a);
            return &records[records.Size() - 1];
        }
        Value *ObjectPath(Value &root, std::initializer_list<const char *> path, Allocator &a)
        {
            Value *p = &root;
            for (const char *key : path) {
                if (!p->IsObject())
                    return nullptr;
                if (!p->HasMember(key))
                    p->AddMember(Text(key, a), Value(rapidjson::kObjectType), a);
                p = &(*p)[key];
            }
            return p->IsObject() ? p : nullptr;
        }
        bool Transform(Value &value, const Value &translation, Allocator &a)
        {
            auto *elements = Find(value, {"data", "elements", "data", "elements"});
            if (!elements || !elements->IsObject())
                return false;
            for (const char *name : {"translation", "scale", "rotation"})
                if (!elements->HasMember(name) || !(*elements)[name].IsArray())
                    return false;
            (*elements)["translation"] = Copy(translation, a);
            (*elements)["scale"]       = Array({Value(1), Value(1), Value(1)}, a);
            (*elements)["rotation"]    = Array({Value(0), Value(0), Value(0), Value(1)}, a);
            return true;
        }
        bool BuildMaterialIdMap(const Value &materials, std::map<std::string, std::string> &output)
        {
            output.clear();
            for (const auto &record : materials.GetArray()) {
                const auto stem = std::filesystem::path(record["file"].GetString()).stem().string();
                if (!output.emplace(stem, record["id"].GetString()).second)
                    return false;
            }
            return true;
        }
        bool AttachMaterialBindings(Value &record, const Value &bindings, Allocator &allocator)
        {
            auto       *settings = ObjectPath(record, {"cook", "settings", "common"}, allocator);
            std::string encoded;
            if (!settings || !Encode(bindings, encoded, true))
                return false;
            if (settings->HasMember("materialBindings"))
                (*settings)["materialBindings"] = Text(encoded, allocator);
            else
                settings->AddMember("materialBindings", Text(encoded, allocator), allocator);
            return true;
        }
        void AppendHlodQuad(CityPrimitive &prim,
                            std::array<double, 3> a,
                            std::array<double, 3> b,
                            std::array<double, 3> c,
                            std::array<double, 3> d,
                            std::array<double, 3> n)
        {
            const std::array<std::array<double, 3>, 6> pts{a, b, c, a, c, d};
            for (const auto &p : pts)
                prim.vertices.push_back({p[0], p[1], p[2], n[0], n[1], n[2], 0.0, 0.0});
        }
        void EmitHlodProxyBox(CityCell &cell, const v2::HlodProxyBox &box, const std::array<double, 3> &origin)
        {
            const double x0 = box.min[0] - origin[0], y0 = box.min[1] - origin[1], z0 = box.min[2] - origin[2];
            const double x1 = box.max[0] - origin[0], y1 = box.max[1] - origin[1], z1 = box.max[2] - origin[2];
            if (x1 <= x0 + 1e-4 || z1 <= z0 + 1e-4)
                return;
            // Roof / top surface (+Y)
            AppendHlodQuad(cell[box.roofMaterial], {x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {0.0, 1.0, 0.0});
            if (box.flatOnly || y1 <= y0 + 1e-4)
                return;
            auto &wall = cell[box.wallMaterial];
            // -Z face
            AppendHlodQuad(wall, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}, {0.0, 0.0, -1.0});
            // +Z face
            AppendHlodQuad(wall, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {x0, y0, z1}, {0.0, 0.0, 1.0});
            // -X face
            AppendHlodQuad(wall, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {x0, y0, z0}, {-1.0, 0.0, 0.0});
            // +X face
            AppendHlodQuad(wall, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}, {1.0, 0.0, 0.0});
        }
        const char *DistrictName(v2::DistrictKind d)
        {
            switch (d) {
            case v2::DistrictKind::CBD: return "cbd";
            case v2::DistrictKind::COMMERCIAL: return "commercial";
            case v2::DistrictKind::RESIDENTIAL: return "residential";
            case v2::DistrictKind::INDUSTRIAL: return "industrial";
            case v2::DistrictKind::PARK: return "park";
            case v2::DistrictKind::CIVIC: return "civic";
            case v2::DistrictKind::WATERFRONT: return "waterfront";
            default: return "commercial";
            }
        }
        bool SimplifyPrimitiveForHlod(const CityPrimitive &input, double targetRatio, CityPrimitive &output)
        {
            output = {};
            const size_t rawCount = input.vertices.size();
            if (rawCount < 3 || (rawCount % 3) != 0)
                return false;
            struct PackedVertex {
                float data[8];
            };
            std::vector<PackedVertex> rawVerts(rawCount);
            for (size_t i = 0; i < rawCount; ++i)
                for (size_t k = 0; k < 8; ++k)
                    rawVerts[i].data[k] = static_cast<float>(input.vertices[i][k]);

            std::vector<uint32_t> remap(rawCount);
            const size_t          uniqueCount =
                meshopt_generateVertexRemap(remap.data(), nullptr, rawCount, rawVerts.data(), rawCount, sizeof(PackedVertex));
            if (uniqueCount < 3)
                return false;

            std::vector<PackedVertex> uniqueVerts(uniqueCount);
            std::vector<uint32_t>     indices(rawCount);
            meshopt_remapVertexBuffer(uniqueVerts.data(), rawVerts.data(), rawCount, sizeof(PackedVertex), remap.data());
            meshopt_remapIndexBuffer(indices.data(), nullptr, rawCount, remap.data());

            const size_t desiredTris = std::max<size_t>(1, static_cast<size_t>(std::llround((rawCount / 3) * std::clamp(targetRatio, 0.02, 1.0))));
            const size_t targetIndices = desiredTris * 3;
            std::vector<uint32_t> simplified(indices.size());
            float                 resultError = 0.0f;
            size_t                outCount =
                meshopt_simplify(simplified.data(), indices.data(), indices.size(), &uniqueVerts[0].data[0], uniqueCount, sizeof(PackedVertex),
                                 targetIndices, 0.08f, 0u, &resultError);
            if (outCount == 0 || (outCount > targetIndices * 2 && rawCount > 12)) {
                const size_t sloppyCount = meshopt_simplifySloppy(simplified.data(), indices.data(), indices.size(), &uniqueVerts[0].data[0],
                                                                  uniqueCount, sizeof(PackedVertex), targetIndices, 0.15f, &resultError);
                if (sloppyCount >= 3)
                    outCount = sloppyCount;
            }
            if (outCount < 3) {
                simplified = indices;
                outCount   = indices.size();
            }
            simplified.resize(outCount);
            output.vertices.reserve(outCount);
            for (const uint32_t idx : simplified) {
                const auto &v = uniqueVerts[idx].data;
                output.vertices.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]});
            }
            return !output.vertices.empty();
        }
        bool BuildInstancedMeshComponent(const Value                               &t,
                                         const std::string                         &meshUuid,
                                         const std::vector<const v2::Placement *>  &placements,
                                         Value                                     &outComponent,
                                         Allocator                                 &a)
        {
            Value transforms(rapidjson::kArrayType);
            for (const auto *p : placements) {
                const double halfYaw = p->yaw * 0.5;
                transforms.PushBack(
                    Object({{"elements", Object({{"translation", Numbers(p->position, a)},
                                                 {"scale", Array({Value(1), Value(1), Value(1)}, a)},
                                                 {"rotation", Array({Value(0), Value(std::sin(halfYaw)), Value(0), Value(std::cos(halfYaw))}, a)}},
                                                a)}},
                           a),
                    a);
            }
            if (t.HasMember("instancedMesh") && t["instancedMesh"].IsObject()) {
                auto  comp      = Copy(t["instancedMesh"], a);
                auto *meshField = Find(comp, {"data", "elements", "mesh"});
                auto *matField  = Find(comp, {"data", "elements", "material"});
                auto *trField   = Find(comp, {"data", "elements", "transforms"});
                if (!meshField || !matField || !trField || !trField->IsArray())
                    return false;
                *meshField   = Text(meshUuid, a);
                *matField    = Text(Uuid{}.ToString(), a);
                *trField     = std::move(transforms);
                outComponent = std::move(comp);
                return true;
            }
            const auto typeUuid = MakeTypeId("InstancedStaticMeshComponent").ToString();
            outComponent        = Object({{"type", Text(typeUuid, a)},
                                          {"data", Object({{"elements", Object({{"mesh", Text(meshUuid, a)},
                                                                                {"material", Text(Uuid{}.ToString(), a)},
                                                                                {"transforms", std::move(transforms)},
                                                                                {"castShadow", Value(true)},
                                                                                {"receiveShadow", Value(true)},
                                                                                {"minDrawDistance", Value(0.0)},
                                                                                {"maxDrawDistance", Value(0.0)}},
                                                                               a)}},
                                                          a)}},
                                         a);
            return true;
        }
        bool BuildCollisionActor(const Value                               &t,
                                 const Uuid                                &ns,
                                 const std::string                         &name,
                                 const std::vector<const v2::ConvexBody *> &bodies,
                                 size_t                                     begin,
                                 size_t                                     end,
                                 Value                                     &outActor,
                                 Allocator                                 &a,
                                 ProductStatus                             &failure)
        {
            auto  compound = Copy(t["compoundShape"], a);
            auto *children = Find(compound, {"elements", "children"});
            children->SetArray();
            for (size_t i = begin; i < end; ++i) {
                const auto &body = *bodies[i];
                if (body.points.size() > v2::BudgetLimits::MAX_CONVEX_VERTICES) {
                    BudgetContributions contributions;
                    AddContribution(contributions, body.id, "collision=" + body.id, body.id, body.points.size());
                    failure = BudgetFailure("convex vertex", "convexVertices", body.points.size(), v2::BudgetLimits::MAX_CONVEX_VERTICES,
                                            contributions);
                    return false;
                }
                if (body.points.size() < 6) {
                    failure = {ProductError::InvalidData, "invalid convex body point count"};
                    return false;
                }
                auto  convex = Copy(t["convexShape"], a);
                auto *points = Find(convex, {"elements", "points"});
                points->SetArray();
                for (const auto &point : body.points)
                    points->PushBack(Numbers(point, a), a);
                children->PushBack(std::move(convex), a);
            }
            auto  bodyComp = Copy(t["body"], a), transform = Copy(t["transform"], a);
            auto *shape = Find(bodyComp, {"data", "elements", "shape"}), *kind = Find(bodyComp, {"data", "elements", "kind"}),
                 *gravity = Find(bodyComp, {"data", "elements", "gravityEnabled"});
            if (!shape || !kind || !kind->IsUint() || !gravity || !gravity->IsBool() ||
                !Transform(transform, Array({Value(0), Value(0), Value(0)}, a), a)) {
                failure = {ProductError::InvalidData, "invalid v2 body template slots"};
                return false;
            }
            *shape   = std::move(compound);
            *kind    = Value(0);
            *gravity = Value(false);
            outActor = Object({{"uuid", Text(Uuid::CreateNameV5(ns, name).ToString(), a)},
                               {"name", Text(name, a)},
                               {"components", Array({std::move(transform), std::move(bodyComp)}, a)}},
                              a);
            return true;
        }
        bool ValidateUniqueActorIds(const Value &actors, std::set<std::string> &ids)
        {
            for (const auto &actor : actors.GetArray())
                if (!actor.IsObject() || !actor.HasMember("uuid") || !actor["uuid"].IsString() ||
                    !UuidText({actor["uuid"].GetString(), actor["uuid"].GetStringLength()}) ||
                    !ids.insert(Uuid::CreateFromString(actor["uuid"].GetString()).ToString()).second)
                    return false;
            return true;
        }
        bool ValidateUniqueActorIds(const Value &actors)
        {
            std::set<std::string> ids;
            return ValidateUniqueActorIds(actors, ids);
        }
        bool SerializeManifestJsonl(const Value &manifestDoc, std::string &output)
        {
            std::vector<const Value *> records;
            for (const auto &record : manifestDoc.GetArray())
                records.push_back(&record);
            std::sort(records.begin(), records.end(), [](const auto *x, const auto *y) {
                return std::string_view((*x)["file"].GetString()) < std::string_view((*y)["file"].GetString());
            });
            output.clear();
            for (const auto *record : records) {
                std::string line;
                if (!Encode(*record, line, true))
                    return false;
                output += line + '\n';
            }
            return true;
        }
        bool BuildBaseWorld(const Value &entries, SourceDocuments &docs, Value &output, Allocator &a)
        {
            const auto identity = [&](const std::string &key) { return Text(Uuid::CreateNameV5(docs.nameSpace, key).ToString(), a); };
            auto      &t        = docs.worldTemplate;
            for (const char *name : {"transform", "mesh", "body", "subSystems", "sceneActors"})
                if (!t.IsObject() || !t.HasMember(name))
                    return false;
            if (!t["sceneActors"].IsArray())
                return false;
            Value actors(rapidjson::kArrayType), roots(rapidjson::kArrayType);
            for (const auto &entry : entries.GetArray()) {
                auto  mesh = Copy(t["mesh"], a), transform = Copy(t["transform"], a);
                auto *meshField = Find(mesh, {"data", "elements", "mesh"}), *material = Find(mesh, {"data", "elements", "material"});
                if (!meshField || !material || !meshField->IsString() || !material->IsString() || !Transform(transform, entry["origin"], a))
                    return false;
                *meshField = Copy(entry["uuid"], a);
                *material  = Text(Uuid{}.ToString(), a);
                actors.PushBack(Object({{"uuid", identity(entry["key"].GetString())},
                                        {"name", Copy(entry["key"], a)},
                                        {"components", Array({std::move(transform), std::move(mesh)}, a)}},
                                       a),
                                a);
                roots.PushBack(Object({{"uuid", Copy(entry["uuid"], a)}, {"type", Text("AuroraMesh", a)}}, a), a);
            }
            for (const auto &actor : t["sceneActors"].GetArray())
                actors.PushBack(Copy(actor, a), a);
            if (!ValidateUniqueActorIds(actors))
                return false;
            output = Object({{"actors", std::move(actors)}, {"subSystems", Copy(t["subSystems"], a)}, {"assetRoots", std::move(roots)}}, a);
            return true;
        }
        bool ConvertJsonToSceneValue(const Value &val, sky::scene::SceneValue &out)
        {
            if (val.IsNull()) {
                out = sky::scene::SceneValue{};
                return true;
            }
            if (val.IsBool()) {
                out = sky::scene::SceneValue(val.GetBool());
                return true;
            }
            if (val.IsInt64()) {
                out = sky::scene::SceneValue(val.GetInt64());
                return true;
            }
            if (val.IsUint64()) {
                out = sky::scene::SceneValue(val.GetUint64());
                return true;
            }
            if (val.IsNumber()) {
                const double d = val.GetDouble();
                if (!std::isfinite(d)) {
                    return false;
                }
                out = sky::scene::SceneValue(d);
                return true;
            }
            if (val.IsString()) {
                out = sky::scene::SceneValue(std::string(val.GetString(), val.GetStringLength()));
                return true;
            }
            if (val.IsArray()) {
                sky::scene::SceneValueArray arr;
                arr.reserve(val.Size());
                for (const auto &elem : val.GetArray()) {
                    sky::scene::SceneValue converted;
                    if (!ConvertJsonToSceneValue(elem, converted)) {
                        return false;
                    }
                    arr.push_back(std::move(converted));
                }
                out = sky::scene::SceneValue(std::move(arr));
                return true;
            }
            if (val.IsObject()) {
                // Unwrap legacy reflected object envelopes ({"classId": ..., "elements": {...}}) for native SceneLayer fields.
                if (val.HasMember("elements") && val["elements"].IsObject()) {
                    bool envelopeOnly = true;
                    for (auto it = val.MemberBegin(); it != val.MemberEnd(); ++it) {
                        const std::string_view key(it->name.GetString(), it->name.GetStringLength());
                        if (key != "elements" && key != "classId") {
                            envelopeOnly = false;
                            break;
                        }
                    }
                    if (envelopeOnly) {
                        return ConvertJsonToSceneValue(val["elements"], out);
                    }
                }
                sky::scene::SceneValueObject obj;
                for (auto it = val.MemberBegin(); it != val.MemberEnd(); ++it) {
                    sky::scene::SceneValue converted;
                    if (!ConvertJsonToSceneValue(it->value, converted)) {
                        return false;
                    }
                    obj.emplace(std::string(it->name.GetString(), it->name.GetStringLength()), std::move(converted));
                }
                out = sky::scene::SceneValue(std::move(obj));
                return true;
            }
            return false;
        }

        std::string ResolveCityComponentName(const Value &compObj)
        {
            if (!compObj.IsObject()) {
                return {};
            }
            if (!compObj.HasMember("type") || !compObj["type"].IsString()) {
                const Value *elements = Find(compObj, {"data", "elements"});
                if (elements && elements->IsObject()) {
                    if (Find(*elements, {"data", "elements", "translation"}) != nullptr) {
                        return "TransformComponent";
                    }
                    if (elements->HasMember("transforms")) {
                        return "InstancedStaticMeshComponent";
                    }
                    if (elements->HasMember("mesh")) {
                        return "StaticMeshComponent";
                    }
                    if (elements->HasMember("shape")) {
                        return "PhysicsBodyComponent";
                    }
                }
                return {};
            }
            const std::string raw = compObj["type"].GetString();
            const Uuid        id  = Uuid::CreateFromString(raw);
            if (!id) {
                return raw;
            }
            static const char *kKnown[] = {
                "TransformComponent",
                "StaticMeshComponent",
                "InstancedStaticMeshComponent",
                "PhysicsBodyComponent",
                "CameraComponent",
                "DirectLightComponent",
                "PointLightComponent",
                "SpotLightComponent",
                "EnvironmentComponent",
                "LodGroupComponent",
            };
            for (const char *name : kKnown) {
                if (id == MakeTypeId(name)) {
                    return name;
                }
            }
            return raw;
        }

        bool ConvertLegacyActorToPrimSpec(const Value &actorObj, sky::scene::ScenePrimSpec &outSpec)
        {
            if (!actorObj.IsObject() || !actorObj.HasMember("uuid") || !actorObj["uuid"].IsString() || !actorObj.HasMember("name") ||
                !actorObj["name"].IsString() || !actorObj.HasMember("components") || !actorObj["components"].IsArray()) {
                return false;
            }
            outSpec.specifier   = sky::scene::PrimSpecifier::DEF;
            outSpec.typeName    = "Actor";
            outSpec.uuid        = Uuid::CreateFromString(actorObj["uuid"].GetString());
            outSpec.displayName = actorObj["name"].GetString();
            if (!outSpec.uuid || !*outSpec.uuid) {
                return false;
            }
            for (const auto &comp : actorObj["components"].GetArray()) {
                const std::string compName = ResolveCityComponentName(comp);
                if (compName.empty()) {
                    return false;
                }
                const Value *elements = Find(comp, {"data", "elements"});
                if (!elements || !elements->IsObject()) {
                    continue;
                }
                if (compName == "TransformComponent") {
                    const Value *trObj = Find(*elements, {"data", "elements"});
                    if (trObj && trObj->IsObject()) {
                        if (trObj->HasMember("translation") && (*trObj)["translation"].IsArray() && (*trObj)["translation"].Size() == 3) {
                            const auto &t               = (*trObj)["translation"];
                            outSpec.transform.translate = Vector3(static_cast<float>(t[0].GetDouble()), static_cast<float>(t[1].GetDouble()),
                                                                  static_cast<float>(t[2].GetDouble()));
                        }
                        if (trObj->HasMember("rotation") && (*trObj)["rotation"].IsArray() && (*trObj)["rotation"].Size() == 4) {
                            // Legacy Transform JSON stores quaternion as [x, y, z, w]; SceneLayer orient is Quaternion(w, x, y, z).
                            const auto &r            = (*trObj)["rotation"];
                            outSpec.transform.orient = Quaternion(static_cast<float>(r[3].GetDouble()), static_cast<float>(r[0].GetDouble()),
                                                                  static_cast<float>(r[1].GetDouble()), static_cast<float>(r[2].GetDouble()));
                        }
                        if (trObj->HasMember("scale") && (*trObj)["scale"].IsArray() && (*trObj)["scale"].Size() == 3) {
                            const auto &s           = (*trObj)["scale"];
                            outSpec.transform.scale = Vector3(static_cast<float>(s[0].GetDouble()), static_cast<float>(s[1].GetDouble()),
                                                              static_cast<float>(s[2].GetDouble()));
                        }
                    }
                    continue;
                }
                sky::scene::SceneComponentSpec cspec;
                cspec.present = true;
                for (auto it = elements->MemberBegin(); it != elements->MemberEnd(); ++it) {
                    sky::scene::SceneValue fieldVal;
                    if (!ConvertJsonToSceneValue(it->value, fieldVal)) {
                        return false;
                    }
                    cspec.fields.emplace(std::string(it->name.GetString(), it->name.GetStringLength()), std::move(fieldVal));
                }
                outSpec.components.emplace(compName, std::move(cspec));
            }
            return true;
        }

        bool EmitLayeredWorldFiles(const std::string            &worldFile,
                                   const Value                  &legacyWorld,
                                   std::vector<SourceGroupFile> &files)
        {
            std::string stem = worldFile;
            if (stem.ends_with(".world")) {
                stem.resize(stem.size() - 6);
            }
            if (stem.empty()) {
                stem = "city";
            }
            const std::string baseFileName = stem + ".base.layer.world";

            sky::scene::SceneLayerData rootLayer = sky::scene::MakeAssemblyRootLayer(baseFileName);
            sky::scene::SceneLayerData baseLayer = sky::scene::MakeEmptySubLayer();

            sky::scene::ScenePrimSpec worldRoot;
            worldRoot.specifier = sky::scene::PrimSpecifier::DEF;
            worldRoot.typeName  = "Scope";
            baseLayer.prims.emplace("/World", std::move(worldRoot));

            auto makeUniquePath = [](const sky::scene::SceneLayerData &layer, const std::string &parent, const std::string &rawName) {
                const std::string base = sky::scene::SanitizePrimName(rawName);
                std::string       cand = sky::scene::JoinPrimPath(parent, base);
                uint32_t          idx  = 1;
                while (layer.prims.contains(cand)) {
                    cand = sky::scene::JoinPrimPath(parent, base + "_" + std::to_string(idx++));
                }
                return cand;
            };

            if (legacyWorld.HasMember("actors") && legacyWorld["actors"].IsArray()) {
                for (const auto &actor : legacyWorld["actors"].GetArray()) {
                    sky::scene::ScenePrimSpec spec;
                    if (!ConvertLegacyActorToPrimSpec(actor, spec)) {
                        return false;
                    }
                    const std::string primPath = makeUniquePath(baseLayer, "/World", spec.displayName.value_or("Actor"));
                    baseLayer.prims.emplace(primPath, std::move(spec));
                }
            }

            if (legacyWorld.HasMember("cells") && legacyWorld["cells"].IsArray()) {
                uint32_t cellIdx = 0;
                for (const auto &cellObj : legacyWorld["cells"].GetArray()) {
                    if (!cellObj.IsObject() || !cellObj.HasMember("uuid") || !cellObj["uuid"].IsString() || !cellObj.HasMember("actors") ||
                        !cellObj["actors"].IsArray()) {
                        return false;
                    }
                    const Uuid cellUuid = Uuid::CreateFromString(cellObj["uuid"].GetString());
                    if (!cellUuid) {
                        return false;
                    }
                    const std::string cellToken       = "Cell_" + std::to_string(cellIdx++);
                    const std::string payloadFileName = stem + "." + cellToken + ".payload.world";

                    sky::scene::SceneLayerData payloadLayer = sky::scene::MakeEmptyPrefabLayer("/CellRoot");
                    sky::scene::ScenePrimSpec  payloadRoot;
                    payloadRoot.specifier = sky::scene::PrimSpecifier::DEF;
                    payloadRoot.typeName  = "Scope";
                    payloadLayer.prims.emplace("/CellRoot", std::move(payloadRoot));

                    for (const auto &actor : cellObj["actors"].GetArray()) {
                        sky::scene::ScenePrimSpec actorSpec;
                        if (!ConvertLegacyActorToPrimSpec(actor, actorSpec)) {
                            return false;
                        }
                        const std::string childPath = makeUniquePath(payloadLayer, "/CellRoot", actorSpec.displayName.value_or("Actor"));
                        payloadLayer.prims.emplace(childPath, std::move(actorSpec));
                    }

                    std::string payloadJson;
                    if (!sky::scene::SerializeSceneLayerJson(payloadLayer, payloadJson, false)) {
                        return false;
                    }
                    files.push_back({payloadFileName, std::vector<uint8_t>(payloadJson.begin(), payloadJson.end())});

                    sky::scene::ScenePrimSpec cellContainer;
                    cellContainer.specifier = sky::scene::PrimSpecifier::DEF;
                    cellContainer.typeName  = "Scope";
                    cellContainer.uuid      = cellUuid;
                    cellContainer.payloads.prependItems.push_back({payloadFileName, "/CellRoot"});

                    sky::scene::SceneCellMetadata meta;
                    if (cellObj.HasMember("bounds") && cellObj["bounds"].IsObject()) {
                        const auto &b = cellObj["bounds"];
                        if (b.HasMember("min") && b["min"].IsArray() && b["min"].Size() == 3 && b.HasMember("max") && b["max"].IsArray() &&
                            b["max"].Size() == 3) {
                            meta.hasBounds = true;
                            meta.boundsMin = Vector3(static_cast<float>(b["min"][0].GetDouble()), static_cast<float>(b["min"][1].GetDouble()),
                                                     static_cast<float>(b["min"][2].GetDouble()));
                            meta.boundsMax = Vector3(static_cast<float>(b["max"][0].GetDouble()), static_cast<float>(b["max"][1].GetDouble()),
                                                     static_cast<float>(b["max"][2].GetDouble()));
                        }
                    }
                    if (cellObj.HasMember("loadRadius") && cellObj["loadRadius"].IsNumber()) {
                        meta.loadRadius = static_cast<float>(cellObj["loadRadius"].GetDouble());
                    }
                    if (cellObj.HasMember("unloadRadius") && cellObj["unloadRadius"].IsNumber()) {
                        meta.unloadRadius = static_cast<float>(cellObj["unloadRadius"].GetDouble());
                    }
                    if (cellObj.HasMember("hlodCell") && cellObj["hlodCell"].IsString()) {
                        meta.hlodCell = Uuid::CreateFromString(cellObj["hlodCell"].GetString());
                    }
                    if (cellObj.HasMember("initialTarget") && cellObj["initialTarget"].IsUint()) {
                        const uint32_t rawTarget = cellObj["initialTarget"].GetUint();
                        if (rawTarget < static_cast<uint32_t>(sky::scene::SceneCellInitialTarget::END)) {
                            meta.initialTarget = static_cast<sky::scene::SceneCellInitialTarget>(rawTarget);
                        }
                    }
                    cellContainer.streamingCell = std::move(meta);
                    baseLayer.prims.emplace(sky::scene::JoinPrimPath("/World", cellToken), std::move(cellContainer));
                }
            }

            if (legacyWorld.HasMember("subSystems") && legacyWorld["subSystems"].IsArray()) {
                for (const auto &sub : legacyWorld["subSystems"].GetArray()) {
                    if (!sub.IsObject() || !sub.HasMember("name") || !sub["name"].IsString()) {
                        return false;
                    }
                    const std::string subName = sub["name"].GetString();
                    if (subName.empty()) {
                        return false;
                    }
                    sky::scene::SceneConfigSpec cfgSpec;
                    cfgSpec.present = true;
                    cfgSpec.enabled = sub.HasMember("enabled") && sub["enabled"].IsBool() ? sub["enabled"].GetBool() : true;
                    const Value *cfgObj = nullptr;
                    if (sub.HasMember("config") && sub["config"].IsObject()) {
                        cfgObj = &sub["config"];
                        if (cfgObj->HasMember("elements") && (*cfgObj)["elements"].IsObject()) {
                            cfgObj = &(*cfgObj)["elements"];
                        }
                    } else if (sub.HasMember("fields") && sub["fields"].IsObject()) {
                        cfgObj = &sub["fields"];
                    }
                    if (cfgObj) {
                        for (auto it = cfgObj->MemberBegin(); it != cfgObj->MemberEnd(); ++it) {
                            sky::scene::SceneValue fieldVal;
                            if (!ConvertJsonToSceneValue(it->value, fieldVal)) {
                                return false;
                            }
                            cfgSpec.fields.emplace(std::string(it->name.GetString(), it->name.GetStringLength()), std::move(fieldVal));
                        }
                    }
                    baseLayer.worldConfig.emplace(subName, std::move(cfgSpec));
                }
            }

            std::string rootJson;
            std::string baseJson;
            if (!sky::scene::SerializeSceneLayerJson(rootLayer, rootJson, true) ||
                !sky::scene::SerializeSceneLayerJson(baseLayer, baseJson, false)) {
                return false;
            }
            files.push_back({worldFile, std::vector<uint8_t>(rootJson.begin(), rootJson.end())});
            files.push_back({baseFileName, std::vector<uint8_t>(baseJson.begin(), baseJson.end())});
            return true;
        }

        bool File(std::vector<SourceGroupFile> &files, const std::string &name, const Value &json)
        {
            std::string encoded;
            if (!Encode(json, encoded))
                return false;
            encoded += '\n';
            files.push_back({name, std::vector<uint8_t>(encoded.begin(), encoded.end())});
            return true;
        }
    } // namespace
    Value LayoutJson(const v2::Layout &layout, const v2::BuildingLayout &buildings, Allocator &a)
    {
        const auto ring = [&](const v2::Ring &points) {
            Value result(rapidjson::kArrayType);
            for (const auto &p : points)
                result.PushBack(Numbers(p, a), a);
            return result;
        };
        Value blocks(rapidjson::kArrayType), lots(rapidjson::kArrayType), masses(rapidjson::kArrayType), placements(rapidjson::kArrayType);
        for (const auto &block : layout.blocks)
            blocks.PushBack(Object({{"id", Text(block.id, a)},
                                    {"district", Text(DistrictName(block.district), a)},
                                    {"isPark", Value(block.isPark)},
                                    {"isWater", Value(block.isWater)},
                                    {"curb", ring(block.curb)},
                                    {"buildable", ring(block.buildable)},
                                    {"courtyard", ring(block.courtyard)}},
                                   a),
                            a);
        for (const auto &lot : layout.lots) {
            Value fronts(rapidjson::kArrayType);
            for (const auto &front : lot.fronts)
                fronts.PushBack(
                    Object({{"road", Text(front.road, a)}, {"rank", Value(front.rank)}, {"a", Numbers(front.a, a)}, {"b", Numbers(front.b, a)}}, a),
                    a);
            lots.PushBack(Object({{"id", Text(lot.id, a)},
                                  {"block", Text(lot.block, a)},
                                  {"polygon", ring(lot.polygon)},
                                  {"footprint", ring(lot.footprint)},
                                  {"fronts", std::move(fronts)},
                                  {"primary", Value(lot.primary)},
                                  {"corner", Value(lot.corner)}},
                                 a),
                          a);
        }
        for (const auto &mass : buildings.buildings)
            masses.PushBack(Object({{"id", Text(mass.id, a)},
                                    {"family", Text(mass.family, a)},
                                    {"material", Text(mass.material, a)},
                                    {"footprint", ring(mass.footprint)},
                                    {"height", Value(mass.height)},
                                    {"floors", Value(mass.floors)}},
                                   a),
                            a);
        for (const auto &placement : buildings.placements)
            placements.PushBack(Object({{"id", Text(placement.id, a)},
                                        {"building", Text(placement.building, a)},
                                        {"module", Text(placement.module, a)},
                                        {"position", Numbers(placement.position, a)},
                                        {"yaw", Value(placement.yaw)}},
                                       a),
                                a);
        return Object({{"schema", Value(2)},
                       {"blocks", std::move(blocks)},
                       {"lots", std::move(lots)},
                       {"buildings", std::move(masses)},
                       {"placements", std::move(placements)}},
                      a);
    }
    ProductStatus EncodeLayoutSources(const CityInputs             &limits,
                                      const v2::Assembly           &assembly,
                                      SourceDocuments              &docs,
                                      std::vector<SourceGroupFile> &outputFiles,
                                      CityBuildReport              &outputReport)
    {
        // A late source or actor budget failure must not replace a previously accepted batch.
        auto                         report = outputReport;
        std::vector<SourceGroupFile> files;
        BudgetContributions          triangleContributions, byteContributions, placementContributions;
        bool                         triangleOverflow = false, byteOverflow = false;
        report.triangles        = assembly.geometry.triangles;
        report.sourceGlbBytes   = 0;
        report.hlodClusters     = 0;
        report.hlod2Clusters    = 0;
        report.instancedBatches = 0;
        std::set<std::string> usedModules;
        for (const auto &placement : assembly.placements) {
            const auto found = docs.modules.find(placement.module);
            if (found == docs.modules.end())
                return {ProductError::InvalidData, "unverified module placement: " + placement.module};
            const auto &module = found->second;
            triangleOverflow |= !AddBudgetValue(report.triangles, module.triangles);
            const bool unique = usedModules.insert(module.uuid).second;
            if (unique)
                byteOverflow |= !AddBudgetValue(report.sourceGlbBytes, module.bytes);
            AddContribution(triangleContributions, placement.module, "module=" + placement.module, placement.id, module.triangles);
            AddContribution(byteContributions, module.uuid, "module=" + placement.module + " source=" + module.source, placement.id,
                            unique ? module.bytes : 0);
            AddContribution(placementContributions, placement.module, "module=" + placement.module, placement.id, 1);
        }
        const auto moduleBytes = report.sourceGlbBytes;
        if (triangleOverflow || (limits.max_triangles > 0 && report.triangles > limits.max_triangles))
            return BudgetFailure("expanded module geometry", "triangles", report.triangles, limits.max_triangles, triangleContributions,
                                 "generatedSurfaceTriangles=" + std::to_string(assembly.geometry.triangles) +
                                     " uniqueSourceGlbBytes=" + BudgetValue(moduleBytes, byteOverflow),
                                 triangleOverflow);
        if (byteOverflow || (limits.max_glb_bytes > 0 && moduleBytes > limits.max_glb_bytes))
            return BudgetFailure("source byte", "sourceGlbBytes", moduleBytes, limits.max_glb_bytes, byteContributions, "generatedSurfaceBytes=0",
                                 byteOverflow);
        if (limits.max_placements > 0 && assembly.placements.size() > limits.max_placements)
            return BudgetFailure("placement", "placements", assembly.placements.size(), limits.max_placements, placementContributions);
        if (limits.max_collision_pieces > 0 && assembly.collisions.size() > limits.max_collision_pieces) {
            BudgetContributions contributions;
            for (const auto &body : assembly.collisions)
                AddContribution(contributions, body.id, "collision=" + body.id, body.id, 1);
            return BudgetFailure("collision", "collisionPieces", assembly.collisions.size(), limits.max_collision_pieces, contributions);
        }

        rapidjson::Document                scratch;
        auto                              &a = scratch.GetAllocator();
        std::map<std::string, std::string> materials;
        if (!BuildMaterialIdMap(docs.materials, materials))
            return {ProductError::InvalidData, "duplicate material stem"};

        struct SurfaceEntryInfo {
            std::string           filename, uuid, sha256;
            std::array<double, 3> origin{0.0, 0.0, 0.0};
            std::array<double, 3> minBound{0.0, 0.0, 0.0};
            std::array<double, 3> maxBound{0.0, 0.0, 0.0};
            bool                  hasBounds = false;
        };
        std::map<CellKey, SurfaceEntryInfo> surfaceInfos;
        Value                               entries(rapidjson::kArrayType);
        for (const auto &[key, cell] : assembly.geometry.cells) {
            const auto filename = "city-v2-surface-" + std::to_string(key[0]) + "-" + std::to_string(key[1]) + ".glb";
            auto      *record   = Identity(docs.manifest, filename, docs.nameSpace);
            Value      bindings(rapidjson::kObjectType);
            for (const auto &[material, primitive] : cell) {
                const auto found = materials.find(material);
                if (found == materials.end())
                    return {ProductError::NotFound, "missing v2 material: " + material};
                bindings.AddMember(Text(material, a), Text(found->second, a), a);
            }
            if (!AttachMaterialBindings(*record, bindings, docs.manifest.GetAllocator()))
                return {ProductError::InvalidData, "invalid v2 material settings"};
            SourceGroupFile source;
            source.name = filename;
            if (!Glb(cell, docs.appearance, source.bytes))
                return {ProductError::InvalidData, "invalid v2 surface geometry or appearance"};
            byteOverflow |= !AddBudgetValue(report.sourceGlbBytes, source.bytes.size());
            AddContribution(byteContributions, filename, "surface=" + filename, filename, source.bytes.size());
            if (byteOverflow || (limits.max_glb_bytes > 0 && report.sourceGlbBytes > limits.max_glb_bytes))
                return BudgetFailure("source byte", "sourceGlbBytes", report.sourceGlbBytes, limits.max_glb_bytes, byteContributions,
                                     "generatedSurfaceBytes=" + BudgetValue(report.sourceGlbBytes - moduleBytes, byteOverflow), byteOverflow);
            std::string sourceHash;
            if (!DigestBytes(source.bytes, sourceHash))
                return {ProductError::InvalidData, "v2 geometry hashing failed"};
            files.push_back(std::move(source));

            SurfaceEntryInfo info;
            info.filename = filename;
            info.uuid     = (*record)["id"].GetString();
            info.sha256   = sourceHash;
            if (const auto origIt = assembly.geometry.cellOrigins.find(key); origIt != assembly.geometry.cellOrigins.end())
                info.origin = origIt->second;
            for (const auto &[mat, prim] : cell) {
                for (const auto &v : prim.vertices) {
                    const double wx = v[0] + info.origin[0], wy = v[1] + info.origin[1], wz = v[2] + info.origin[2];
                    if (!info.hasBounds) {
                        info.minBound  = {wx, wy, wz};
                        info.maxBound  = {wx, wy, wz};
                        info.hasBounds = true;
                    } else {
                        info.minBound[0] = std::min(info.minBound[0], wx);
                        info.minBound[1] = std::min(info.minBound[1], wy);
                        info.minBound[2] = std::min(info.minBound[2], wz);
                        info.maxBound[0] = std::max(info.maxBound[0], wx);
                        info.maxBound[1] = std::max(info.maxBound[1], wy);
                        info.maxBound[2] = std::max(info.maxBound[2], wz);
                    }
                }
            }
            entries.PushBack(Object({{"key", Text(filename, a)},
                                     {"uuid", Text(info.uuid, a)},
                                     {"sha256", Text(sourceHash, a)},
                                     {"origin", Numbers(info.origin, a)},
                                     {"source", Text(docs.sourcePrefix + filename, a)}},
                                    a),
                             a);
            surfaceInfos.emplace(key, std::move(info));
        }

        auto &t = docs.worldTemplate;
        for (const auto *name : {"convexShape", "compoundShape"}) {
            const auto *elements = Find(t, {name, "elements"});
            if (!elements || !elements->IsObject() || !elements->HasMember("type") || !(*elements)["type"].IsUint() ||
                !elements->HasMember("points") || !(*elements)["points"].IsArray() || !elements->HasMember("children") ||
                !elements->HasMember("children") || !(*elements)["children"].IsArray())
                return {ProductError::InvalidData, "missing project convex/compound shape slots"};
        }
        constexpr size_t kCompoundChunk = v2::BudgetLimits::MAX_COMPOUND_CHILDREN;
        Value            world;
        uint64_t         totalActors    = 0;
        uint64_t         collisionCount = 0;

        if (!limits.streaming.enabled) {
            if (!BuildBaseWorld(entries, docs, world, a))
                return {ProductError::InvalidData, "invalid v2 World template"};
            std::vector<const v2::ConvexBody *> allBodies;
            allBodies.reserve(assembly.collisions.size());
            for (const auto &body : assembly.collisions)
                allBodies.push_back(&body);
            for (size_t begin = 0; begin < allBodies.size(); begin += kCompoundChunk) {
                Value         actor;
                ProductStatus failure;
                const auto    name = "collision-v2-" + std::to_string(begin / kCompoundChunk);
                if (!BuildCollisionActor(t, docs.nameSpace, name, allBodies, begin, std::min(begin + kCompoundChunk, allBodies.size()), actor, a,
                                         failure))
                    return failure;
                world["actors"].PushBack(std::move(actor), a);
                ++collisionCount;
            }
            usedModules.clear();
            for (const auto &placement : assembly.placements) {
                const auto &module = docs.modules.at(placement.module);
                auto        mesh = Copy(t["mesh"], a), transform = Copy(t["transform"], a);
                auto       *meshField = Find(mesh, {"data", "elements", "mesh"}), *material = Find(mesh, {"data", "elements", "material"});
                if (!meshField || !meshField->IsString() || !material || !material->IsString() ||
                    !Transform(transform, Numbers(placement.position, a), a))
                    return {ProductError::InvalidData, "invalid module actor template"};
                *meshField     = Text(module.uuid, a);
                *material      = Text(Uuid{}.ToString(), a);
                auto *rotation = Find(transform, {"data", "elements", "data", "elements", "rotation"});
                *rotation      = Array({Value(0), Value(std::sin(placement.yaw * .5)), Value(0), Value(std::cos(placement.yaw * .5))}, a);
                world["actors"].PushBack(Object({{"uuid", Text(Uuid::CreateNameV5(docs.nameSpace, placement.id).ToString(), a)},
                                                 {"name", Text(placement.id, a)},
                                                 {"components", Array({std::move(transform), std::move(mesh)}, a)}},
                                                a),
                                         a);
                if (usedModules.insert(module.uuid).second)
                    world["assetRoots"].PushBack(Object({{"uuid", Text(module.uuid, a)}, {"type", Text("AuroraMesh", a)}}, a), a);
            }
            if (!ValidateUniqueActorIds(world["actors"]))
                return {ProductError::InvalidData, "duplicate or invalid v2 World actor identity"};
            totalActors  = world["actors"].Size();
            report.cells = entries.Size();
        } else {
            // Streaming mode: persistent actors keep template sceneActors; city geometry, collisions, and instanced batches live in world["cells"].
            for (const char *name : {"transform", "mesh", "body", "subSystems", "sceneActors"})
                if (!t.IsObject() || !t.HasMember(name))
                    return {ProductError::InvalidData, "invalid v2 World template"};
            if (!t["sceneActors"].IsArray())
                return {ProductError::InvalidData, "invalid v2 World template"};

            Value persistentActors(rapidjson::kArrayType), roots(rapidjson::kArrayType), cellsJson(rapidjson::kArrayType);
            for (const auto &actor : t["sceneActors"].GetArray())
                persistentActors.PushBack(Copy(actor, a), a);
            std::set<std::string> seenAssetRoots;
            for (const auto &[key, info] : surfaceInfos)
                if (seenAssetRoots.insert(info.uuid).second)
                    roots.PushBack(Object({{"uuid", Text(info.uuid, a)}, {"type", Text("AuroraMesh", a)}}, a), a);

            const double cellSize = limits.streaming.cellSize;
            std::map<CellKey, std::vector<const v2::ConvexBody *>> cellBodies;
            for (const auto &body : assembly.collisions)
                cellBodies[body.cell].push_back(&body);
            std::map<CellKey, std::vector<const v2::Placement *>> cellPlacements;
            for (const auto &placement : assembly.placements) {
                const CellKey pk{static_cast<int32_t>(std::floor(placement.position[0] / cellSize)),
                                 static_cast<int32_t>(std::floor(placement.position[2] / cellSize))};
                cellPlacements[pk].push_back(&placement);
            }
            std::set<CellKey> allCellKeys;
            for (const auto &[k, _] : surfaceInfos)
                allCellKeys.insert(k);
            for (const auto &[k, _] : cellBodies)
                allCellKeys.insert(k);
            for (const auto &[k, _] : cellPlacements)
                allCellKeys.insert(k);

            // Build offline HLOD cluster proxies grouping adjacent detail cells.
            std::map<CellKey, std::string> detailToHlodCellUuid;
            if (limits.streaming.generateHlod && !surfaceInfos.empty()) {
                const double hlodSize = limits.streaming.hlodClusterSize;
                struct HlodClusterData {
                    CityCell              merged;
                    std::array<double, 3> origin{0.0, 0.0, 0.0};
                    std::array<double, 3> minBound{0.0, 0.0, 0.0};
                    std::array<double, 3> maxBound{0.0, 0.0, 0.0};
                    bool                  hasBounds = false;
                    std::vector<CellKey>  childCells;
                };
                std::map<CellKey, HlodClusterData> clusters;
                for (const auto &ck : allCellKeys) {
                    const double cx = (static_cast<double>(ck[0]) + 0.5) * cellSize;
                    const double cz = (static_cast<double>(ck[1]) + 0.5) * cellSize;
                    const CellKey hk{static_cast<int32_t>(std::floor(cx / hlodSize)), static_cast<int32_t>(std::floor(cz / hlodSize))};
                    auto         &cluster = clusters[hk];
                    cluster.origin        = {(static_cast<double>(hk[0]) + 0.5) * hlodSize, 0.0, (static_cast<double>(hk[1]) + 0.5) * hlodSize};
                    cluster.childCells.push_back(ck);
                    if (const auto sIt = assembly.geometry.cells.find(ck); sIt != assembly.geometry.cells.end()) {
                        const auto &info = surfaceInfos.at(ck);
                        const double dx  = info.origin[0] - cluster.origin[0];
                        const double dy  = info.origin[1] - cluster.origin[1];
                        const double dz  = info.origin[2] - cluster.origin[2];
                        for (const auto &[mat, prim] : sIt->second) {
                            auto &dst = cluster.merged[mat].vertices;
                            dst.reserve(dst.size() + prim.vertices.size());
                            for (auto v : prim.vertices) {
                                v[0] += dx;
                                v[1] += dy;
                                v[2] += dz;
                                dst.push_back(v);
                            }
                        }
                        if (info.hasBounds) {
                            if (!cluster.hasBounds) {
                                cluster.minBound  = info.minBound;
                                cluster.maxBound  = info.maxBound;
                                cluster.hasBounds = true;
                            } else {
                                for (size_t i = 0; i < 3; ++i) {
                                    cluster.minBound[i] = std::min(cluster.minBound[i], info.minBound[i]);
                                    cluster.maxBound[i] = std::max(cluster.maxBound[i], info.maxBound[i]);
                                }
                            }
                        }
                    }
                }
                std::map<CellKey, std::vector<const v2::HlodProxyBox *>> clusterBoxes;
                for (const auto &box : assembly.hlodBoxes) {
                    const double bx = (box.min[0] + box.max[0]) * 0.5;
                    const double bz = (box.min[2] + box.max[2]) * 0.5;
                    const CellKey hk{static_cast<int32_t>(std::floor(bx / hlodSize)), static_cast<int32_t>(std::floor(bz / hlodSize))};
                    clusterBoxes[hk].push_back(&box);
                }
                // Optional L2 Far Skyline HLOD grouping L1 clusters into coarse horizon tiles (skyline towers + ground/water).
                std::map<CellKey, std::string> hlod1ToHlod2CellUuid;
                if (limits.streaming.generateL2Skyline && !clusters.empty()) {
                    const double l2Size = limits.streaming.l2ClusterSize;
                    struct L2ClusterData {
                        std::array<double, 3> origin{0.0, 0.0, 0.0};
                        std::array<double, 3> minBound{0.0, 0.0, 0.0};
                        std::array<double, 3> maxBound{0.0, 0.0, 0.0};
                        bool                  hasBounds = false;
                        std::string           fallbackMaterial;
                        std::vector<CellKey>  childL1Keys;
                    };
                    std::map<CellKey, L2ClusterData> l2Clusters;
                    for (const auto &[hk, cluster] : clusters) {
                        if (cluster.merged.empty())
                            continue;
                        const CellKey sk{static_cast<int32_t>(std::floor(cluster.origin[0] / l2Size)),
                                         static_cast<int32_t>(std::floor(cluster.origin[2] / l2Size))};
                        auto &l2   = l2Clusters[sk];
                        l2.origin  = {(static_cast<double>(sk[0]) + 0.5) * l2Size, 0.0, (static_cast<double>(sk[1]) + 0.5) * l2Size};
                        l2.childL1Keys.push_back(hk);
                        if (l2.fallbackMaterial.empty())
                            l2.fallbackMaterial = cluster.merged.begin()->first;
                        if (cluster.hasBounds) {
                            if (!l2.hasBounds) {
                                l2.minBound  = cluster.minBound;
                                l2.maxBound  = cluster.maxBound;
                                l2.hasBounds = true;
                            } else {
                                for (size_t i = 0; i < 3; ++i) {
                                    l2.minBound[i] = std::min(l2.minBound[i], cluster.minBound[i]);
                                    l2.maxBound[i] = std::max(l2.maxBound[i], cluster.maxBound[i]);
                                }
                            }
                        }
                    }
                    std::map<CellKey, std::vector<const v2::HlodProxyBox *>> l2Boxes;
                    for (const auto &box : assembly.hlodBoxes) {
                        const double height = box.max[1] - box.min[1];
                        if (!box.flatOnly && height < limits.streaming.l2MinBuildingHeight)
                            continue;
                        const double  bx = (box.min[0] + box.max[0]) * 0.5;
                        const double  bz = (box.min[2] + box.max[2]) * 0.5;
                        const CellKey sk{static_cast<int32_t>(std::floor(bx / l2Size)), static_cast<int32_t>(std::floor(bz / l2Size))};
                        l2Boxes[sk].push_back(&box);
                    }
                    for (const auto &[sk, l2] : l2Clusters) {
                        CityCell skylineCell;
                        const std::string groundMat = !limits.materials.grass.empty() ? limits.materials.grass : l2.fallbackMaterial;
                        const double      gx0       = (l2.hasBounds ? l2.minBound[0] : sk[0] * l2Size) - l2.origin[0];
                        const double      gx1       = (l2.hasBounds ? l2.maxBound[0] : (sk[0] + 1) * l2Size) - l2.origin[0];
                        const double      gz0       = (l2.hasBounds ? l2.minBound[2] : sk[1] * l2Size) - l2.origin[2];
                        const double      gz1       = (l2.hasBounds ? l2.maxBound[2] : (sk[1] + 1) * l2Size) - l2.origin[2];
                        const double      gy        = l2.hasBounds ? std::max(l2.minBound[1], -0.2) : 0.0;
                        AppendHlodQuad(skylineCell[groundMat], {gx0, gy, gz0}, {gx0, gy, gz1}, {gx1, gy, gz1}, {gx1, gy, gz0}, {0.0, 1.0, 0.0});
                        if (const auto boxIt = l2Boxes.find(sk); boxIt != l2Boxes.end()) {
                            for (const auto *box : boxIt->second)
                                EmitHlodProxyBox(skylineCell, *box, l2.origin);
                        }
                        if (skylineCell.empty())
                            continue;
                        const auto l2File = "city-v2-hlod2-" + std::to_string(sk[0]) + "-" + std::to_string(sk[1]) + ".glb";
                        auto      *record = Identity(docs.manifest, l2File, docs.nameSpace);
                        Value      bindings(rapidjson::kObjectType);
                        for (const auto &[mat, _] : skylineCell) {
                            const auto found = materials.find(mat);
                            if (found == materials.end())
                                return {ProductError::NotFound, "missing v2 material for L2 HLOD: " + mat};
                            bindings.AddMember(Text(mat, a), Text(found->second, a), a);
                        }
                        if (!AttachMaterialBindings(*record, bindings, docs.manifest.GetAllocator()))
                            return {ProductError::InvalidData, "invalid v2 L2 HLOD material settings"};
                        SourceGroupFile l2Source;
                        l2Source.name = l2File;
                        if (!Glb(skylineCell, docs.appearance, l2Source.bytes))
                            return {ProductError::InvalidData, "invalid v2 L2 HLOD proxy geometry"};
                        byteOverflow |= !AddBudgetValue(report.sourceGlbBytes, l2Source.bytes.size());
                        AddContribution(byteContributions, l2File, "hlod2=" + l2File, l2File, l2Source.bytes.size());
                        if (byteOverflow || (limits.max_glb_bytes > 0 && report.sourceGlbBytes > limits.max_glb_bytes))
                            return BudgetFailure("source byte", "sourceGlbBytes", report.sourceGlbBytes, limits.max_glb_bytes, byteContributions,
                                                 "generatedSurfaceBytes=" + BudgetValue(report.sourceGlbBytes - moduleBytes, byteOverflow),
                                                 byteOverflow);
                        files.push_back(std::move(l2Source));

                        const std::string l2MeshUuid = (*record)["id"].GetString();
                        if (seenAssetRoots.insert(l2MeshUuid).second)
                            roots.PushBack(Object({{"uuid", Text(l2MeshUuid, a)}, {"type", Text("AuroraMesh", a)}}, a), a);

                        auto  mesh = Copy(t["mesh"], a), transform = Copy(t["transform"], a);
                        auto *meshField = Find(mesh, {"data", "elements", "mesh"}), *material = Find(mesh, {"data", "elements", "material"});
                        if (!meshField || !material || !meshField->IsString() || !material->IsString() ||
                            !Transform(transform, Numbers(l2.origin, a), a))
                            return {ProductError::InvalidData, "invalid L2 HLOD actor template"};
                        *meshField = Text(l2MeshUuid, a);
                        *material  = Text(Uuid{}.ToString(), a);

                        const auto l2CellName = "hlod2-cell-" + std::to_string(sk[0]) + "-" + std::to_string(sk[1]);
                        const auto l2CellUuid = Uuid::CreateNameV5(docs.nameSpace, l2CellName).ToString();
                        Value      l2Actors(rapidjson::kArrayType);
                        l2Actors.PushBack(Object({{"uuid", Text(Uuid::CreateNameV5(docs.nameSpace, l2File).ToString(), a)},
                                                  {"name", Text(l2File, a)},
                                                  {"components", Array({std::move(transform), std::move(mesh)}, a)}},
                                                 a),
                                          a);
                        const auto minB = l2.hasBounds ? l2.minBound : std::array<double, 3>{sk[0] * l2Size, 0.0, sk[1] * l2Size};
                        const auto maxB = l2.hasBounds ? l2.maxBound : std::array<double, 3>{(sk[0] + 1) * l2Size, 10.0, (sk[1] + 1) * l2Size};
                        cellsJson.PushBack(
                            Object({{"uuid", Text(l2CellUuid, a)},
                                    {"initialTarget", Value(0u)},
                                    {"bounds", Object({{"min", Numbers(minB, a)}, {"max", Numbers(maxB, a)}}, a)},
                                    {"loadRadius", Value(limits.streaming.l2LoadRadius)},
                                    {"unloadRadius", Value(limits.streaming.l2UnloadRadius)},
                                    {"actors", std::move(l2Actors)}},
                                   a),
                            a);
                        ++report.hlod2Clusters;
                        for (const auto &hk : l2.childL1Keys)
                            hlod1ToHlod2CellUuid.emplace(hk, l2CellUuid);
                    }
                }

                for (const auto &[hk, cluster] : clusters) {
                    if (cluster.merged.empty())
                        continue;
                    CityCell simplifiedCell;
                    if (!assembly.hlodBoxes.empty()) {
                        // Architectural HLOD proxy: 1 coarse ground plate + crisp 10-triangle building & water envelopes (zero sliver shards).
                        const std::string groundMat = !limits.materials.grass.empty() ? limits.materials.grass : cluster.merged.begin()->first;
                        const double      gx0       = (cluster.hasBounds ? cluster.minBound[0] : hk[0] * hlodSize) - cluster.origin[0];
                        const double      gx1       = (cluster.hasBounds ? cluster.maxBound[0] : (hk[0] + 1) * hlodSize) - cluster.origin[0];
                        const double      gz0       = (cluster.hasBounds ? cluster.minBound[2] : hk[1] * hlodSize) - cluster.origin[2];
                        const double      gz1       = (cluster.hasBounds ? cluster.maxBound[2] : (hk[1] + 1) * hlodSize) - cluster.origin[2];
                        const double      gy        = cluster.hasBounds ? std::max(cluster.minBound[1], -0.2) : 0.0;
                        AppendHlodQuad(simplifiedCell[groundMat], {gx0, gy, gz0}, {gx0, gy, gz1}, {gx1, gy, gz1}, {gx1, gy, gz0}, {0.0, 1.0, 0.0});
                        if (const auto boxIt = clusterBoxes.find(hk); boxIt != clusterBoxes.end()) {
                            for (const auto *box : boxIt->second)
                                EmitHlodProxyBox(simplifiedCell, *box, cluster.origin);
                        }
                    } else {
                        for (const auto &[mat, prim] : cluster.merged) {
                            CityPrimitive simp;
                            if (SimplifyPrimitiveForHlod(prim, limits.streaming.hlodTargetRatio, simp))
                                simplifiedCell.emplace(mat, std::move(simp));
                        }
                    }
                    if (simplifiedCell.empty())
                        continue;
                    const auto hlodFile = "city-v2-hlod-" + std::to_string(hk[0]) + "-" + std::to_string(hk[1]) + ".glb";
                    auto      *record   = Identity(docs.manifest, hlodFile, docs.nameSpace);
                    Value      bindings(rapidjson::kObjectType);
                    for (const auto &[mat, _] : simplifiedCell) {
                        const auto found = materials.find(mat);
                        if (found == materials.end())
                            return {ProductError::NotFound, "missing v2 material for HLOD: " + mat};
                        bindings.AddMember(Text(mat, a), Text(found->second, a), a);
                    }
                    if (!AttachMaterialBindings(*record, bindings, docs.manifest.GetAllocator()))
                        return {ProductError::InvalidData, "invalid v2 HLOD material settings"};
                    SourceGroupFile hlodSource;
                    hlodSource.name = hlodFile;
                    if (!Glb(simplifiedCell, docs.appearance, hlodSource.bytes))
                        return {ProductError::InvalidData, "invalid v2 HLOD proxy geometry"};
                    byteOverflow |= !AddBudgetValue(report.sourceGlbBytes, hlodSource.bytes.size());
                    AddContribution(byteContributions, hlodFile, "hlod=" + hlodFile, hlodFile, hlodSource.bytes.size());
                    if (byteOverflow || (limits.max_glb_bytes > 0 && report.sourceGlbBytes > limits.max_glb_bytes))
                        return BudgetFailure("source byte", "sourceGlbBytes", report.sourceGlbBytes, limits.max_glb_bytes, byteContributions,
                                             "generatedSurfaceBytes=" + BudgetValue(report.sourceGlbBytes - moduleBytes, byteOverflow),
                                             byteOverflow);
                    files.push_back(std::move(hlodSource));

                    const std::string hlodMeshUuid = (*record)["id"].GetString();
                    if (seenAssetRoots.insert(hlodMeshUuid).second)
                        roots.PushBack(Object({{"uuid", Text(hlodMeshUuid, a)}, {"type", Text("AuroraMesh", a)}}, a), a);

                    auto  mesh = Copy(t["mesh"], a), transform = Copy(t["transform"], a);
                    auto *meshField = Find(mesh, {"data", "elements", "mesh"}), *material = Find(mesh, {"data", "elements", "material"});
                    if (!meshField || !material || !meshField->IsString() || !material->IsString() ||
                        !Transform(transform, Numbers(cluster.origin, a), a))
                        return {ProductError::InvalidData, "invalid HLOD actor template"};
                    *meshField = Text(hlodMeshUuid, a);
                    *material  = Text(Uuid{}.ToString(), a);

                    const auto hlodCellName = "hlod-cell-" + std::to_string(hk[0]) + "-" + std::to_string(hk[1]);
                    const auto hlodCellUuid = Uuid::CreateNameV5(docs.nameSpace, hlodCellName).ToString();
                    Value      hlodActors(rapidjson::kArrayType);
                    hlodActors.PushBack(Object({{"uuid", Text(Uuid::CreateNameV5(docs.nameSpace, hlodFile).ToString(), a)},
                                                {"name", Text(hlodFile, a)},
                                                {"components", Array({std::move(transform), std::move(mesh)}, a)}},
                                               a),
                                        a);
                    const auto minB = cluster.hasBounds ? cluster.minBound
                                                        : std::array<double, 3>{hk[0] * hlodSize, 0.0, hk[1] * hlodSize};
                    const auto maxB = cluster.hasBounds ? cluster.maxBound
                                                        : std::array<double, 3>{(hk[0] + 1) * hlodSize, 10.0, (hk[1] + 1) * hlodSize};
                    Value hlodCellObj = Object({{"uuid", Text(hlodCellUuid, a)},
                                                {"initialTarget", Value(0u)},
                                                {"bounds", Object({{"min", Numbers(minB, a)}, {"max", Numbers(maxB, a)}}, a)},
                                                {"loadRadius", Value(limits.streaming.hlodLoadRadius)},
                                                {"unloadRadius", Value(limits.streaming.hlodUnloadRadius)},
                                                {"actors", std::move(hlodActors)}},
                                               a);
                    if (const auto l2It = hlod1ToHlod2CellUuid.find(hk); l2It != hlod1ToHlod2CellUuid.end())
                        hlodCellObj.AddMember("hlodCell", Text(l2It->second, a), a);
                    cellsJson.PushBack(std::move(hlodCellObj), a);
                    ++report.hlodClusters;
                    for (const auto &ck : cluster.childCells)
                        detailToHlodCellUuid.emplace(ck, hlodCellUuid);
                }
            }

            // Emit each spatial detail cell with its surface mesh, chunked collisions, and instanced/static placements.
            for (const auto &ck : allCellKeys) {
                Value                 cellActors(rapidjson::kArrayType);
                std::array<double, 3> minB{ck[0] * cellSize, 0.0, ck[1] * cellSize};
                std::array<double, 3> maxB{(ck[0] + 1) * cellSize, 10.0, (ck[1] + 1) * cellSize};
                if (const auto sIt = surfaceInfos.find(ck); sIt != surfaceInfos.end()) {
                    const auto &info = sIt->second;
                    if (info.hasBounds) {
                        minB = info.minBound;
                        maxB = info.maxBound;
                    }
                    auto  mesh = Copy(t["mesh"], a), transform = Copy(t["transform"], a);
                    auto *meshField = Find(mesh, {"data", "elements", "mesh"}), *material = Find(mesh, {"data", "elements", "material"});
                    if (!meshField || !material || !meshField->IsString() || !material->IsString() ||
                        !Transform(transform, Numbers(info.origin, a), a))
                        return {ProductError::InvalidData, "invalid v2 cell surface actor template"};
                    *meshField = Text(info.uuid, a);
                    *material  = Text(Uuid{}.ToString(), a);
                    cellActors.PushBack(Object({{"uuid", Text(Uuid::CreateNameV5(docs.nameSpace, info.filename).ToString(), a)},
                                                {"name", Text(info.filename, a)},
                                                {"components", Array({std::move(transform), std::move(mesh)}, a)}},
                                               a),
                                        a);
                }
                if (const auto bIt = cellBodies.find(ck); bIt != cellBodies.end()) {
                    const auto &bodies = bIt->second;
                    for (size_t begin = 0; begin < bodies.size(); begin += kCompoundChunk) {
                        Value         actor;
                        ProductStatus failure;
                        const auto    name = "collision-v2-" + std::to_string(ck[0]) + "-" + std::to_string(ck[1]) + "-" +
                                          std::to_string(begin / kCompoundChunk);
                        if (!BuildCollisionActor(t, docs.nameSpace, name, bodies, begin, std::min(begin + kCompoundChunk, bodies.size()), actor, a,
                                                 failure))
                            return failure;
                        cellActors.PushBack(std::move(actor), a);
                        ++collisionCount;
                    }
                }
                if (const auto pIt = cellPlacements.find(ck); pIt != cellPlacements.end()) {
                    if (limits.streaming.useInstancing) {
                        std::map<std::string, std::vector<const v2::Placement *>> byModule;
                        for (const auto *p : pIt->second)
                            byModule[p->module].push_back(p);
                        for (const auto &[modToken, batch] : byModule) {
                            const auto &module = docs.modules.at(modToken);
                            auto        transform = Copy(t["transform"], a);
                            if (!Transform(transform, Array({Value(0), Value(0), Value(0)}, a), a))
                                return {ProductError::InvalidData, "invalid instanced batch transform"};
                            Value instComp;
                            if (!BuildInstancedMeshComponent(t, module.uuid, batch, instComp, a))
                                return {ProductError::InvalidData, "invalid instanced mesh component template"};
                            const auto batchName =
                                "instanced-" + std::to_string(ck[0]) + "-" + std::to_string(ck[1]) + "-" + modToken;
                            cellActors.PushBack(Object({{"uuid", Text(Uuid::CreateNameV5(docs.nameSpace, batchName).ToString(), a)},
                                                        {"name", Text(batchName, a)},
                                                        {"components", Array({std::move(transform), std::move(instComp)}, a)}},
                                                       a),
                                                a);
                            ++report.instancedBatches;
                            if (seenAssetRoots.insert(module.uuid).second)
                                roots.PushBack(Object({{"uuid", Text(module.uuid, a)}, {"type", Text("AuroraMesh", a)}}, a), a);
                        }
                    } else {
                        for (const auto *placement : pIt->second) {
                            const auto &module = docs.modules.at(placement->module);
                            auto        mesh = Copy(t["mesh"], a), transform = Copy(t["transform"], a);
                            auto       *meshField = Find(mesh, {"data", "elements", "mesh"}), *material = Find(mesh, {"data", "elements", "material"});
                            if (!meshField || !meshField->IsString() || !material || !material->IsString() ||
                                !Transform(transform, Numbers(placement->position, a), a))
                                return {ProductError::InvalidData, "invalid module actor template"};
                            *meshField     = Text(module.uuid, a);
                            *material      = Text(Uuid{}.ToString(), a);
                            auto *rotation = Find(transform, {"data", "elements", "data", "elements", "rotation"});
                            *rotation      = Array({Value(0), Value(std::sin(placement->yaw * .5)), Value(0), Value(std::cos(placement->yaw * .5))}, a);
                            cellActors.PushBack(Object({{"uuid", Text(Uuid::CreateNameV5(docs.nameSpace, placement->id).ToString(), a)},
                                                        {"name", Text(placement->id, a)},
                                                        {"components", Array({std::move(transform), std::move(mesh)}, a)}},
                                                       a),
                                                a);
                            if (seenAssetRoots.insert(module.uuid).second)
                                roots.PushBack(Object({{"uuid", Text(module.uuid, a)}, {"type", Text("AuroraMesh", a)}}, a), a);
                        }
                    }
                }
                const auto cellName = "cell-" + std::to_string(ck[0]) + "-" + std::to_string(ck[1]);
                const auto cellUuid = Uuid::CreateNameV5(docs.nameSpace, cellName).ToString();
                Value      cellObj  = Object({{"uuid", Text(cellUuid, a)},
                                              {"initialTarget", Value(0u)},
                                              {"bounds", Object({{"min", Numbers(minB, a)}, {"max", Numbers(maxB, a)}}, a)},
                                              {"loadRadius", Value(limits.streaming.loadRadius)},
                                              {"unloadRadius", Value(limits.streaming.unloadRadius)},
                                              {"actors", std::move(cellActors)}},
                                             a);
                if (const auto hIt = detailToHlodCellUuid.find(ck); hIt != detailToHlodCellUuid.end())
                    cellObj.AddMember("hlodCell", Text(hIt->second, a), a);
                cellsJson.PushBack(std::move(cellObj), a);
            }

            std::set<std::string> allActorIds;
            if (!ValidateUniqueActorIds(persistentActors, allActorIds))
                return {ProductError::InvalidData, "duplicate or invalid v2 World actor identity"};
            totalActors = persistentActors.Size();
            for (const auto &cellObj : cellsJson.GetArray()) {
                if (!ValidateUniqueActorIds(cellObj["actors"], allActorIds))
                    return {ProductError::InvalidData, "duplicate or invalid v2 World cell actor identity"};
                totalActors += cellObj["actors"].Size();
            }
            report.cells = allCellKeys.size();
            world        = Object({{"actors", std::move(persistentActors)},
                                   {"cells", std::move(cellsJson)},
                                   {"subSystems", Copy(t["subSystems"], a)},
                                   {"assetRoots", std::move(roots)}},
                                  a);
        }

        report.actors = totalActors;
        if (limits.max_actors > 0 && report.actors > limits.max_actors)
            return BudgetFailure("actor", "actors", report.actors, limits.max_actors, placementContributions,
                                 "generatedSurfaceActors=" + std::to_string(entries.Size()) + " collisionActors=" +
                                     std::to_string(collisionCount) + " templateActors=" + std::to_string(t["sceneActors"].Size()));
        if (limits.streaming.enabled && limits.streaming.emitLayeredWorld) {
            if (!EmitLayeredWorldFiles(docs.worldFile, world, files))
                return {ProductError::InvalidData, "v2 layered World serialization failed"};
        } else {
            if (!File(files, docs.worldFile, world))
                return {ProductError::InvalidData, "v2 World serialization failed"};
        }
        const auto  worldId = std::string((*Identity(docs.manifest, docs.worldFile, docs.nameSpace))["id"].GetString());
        std::string manifest;
        if (!SerializeManifestJsonl(docs.manifest, manifest))
            return {ProductError::InvalidData, "v2 manifest serialization failed"};
        files.push_back({"assets.jsonl", std::vector<uint8_t>(manifest.begin(), manifest.end())});
        if (!DigestJson(Object({{"world", Copy(world, a)}, {"surfaces", Copy(entries, a)}}, a), report.geometryDigest))
            return {ProductError::InvalidData, "v2 geometry fingerprint failed"};
        auto generation = Object({{"schema", Value(4)},
                                  {"producer", Text("PCG.City.Native.v2", a)},
                                  {"planningDigest", Text(report.planningDigest, a)},
                                  {"geometryDigest", Text(report.geometryDigest, a)},
                                  {"world", Text(worldId, a)},
                                  {"cells", std::move(entries)},
                                  {"hlodClusters", Value(report.hlodClusters)},
                                  {"hlod2Clusters", Value(report.hlod2Clusters)},
                                  {"instancedBatches", Value(report.instancedBatches)},
                                  {"triangles", Value(report.triangles)},
                                  {"sourceGlbBytes", Value(report.sourceGlbBytes)},
                                  {"placements", Value(static_cast<uint64_t>(assembly.placements.size()))},
                                  {"collisionPieces", Value(static_cast<uint64_t>(assembly.collisions.size()))},
                                  {"actors", Value(report.actors)}},
                                 a);
        if (!File(files, "city-generation.json", generation))
            return {ProductError::InvalidData, "v2 generation serialization failed"};
        outputFiles.insert(outputFiles.end(), std::make_move_iterator(files.begin()), std::make_move_iterator(files.end()));
        outputReport = std::move(report);
        return {};
    }
} // namespace sky::pcg::city
