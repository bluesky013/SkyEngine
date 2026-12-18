//
// Created on 2026/12/02.
//

#include <pcg/city/assets/CityAssets.h>
#include <pcg/city/assets/CityLayoutAssets.h>

#include <cmath>
#include <rapidjson/document.h>
#include <set>

namespace sky::pcg::city {
    namespace {
        using Value = rapidjson::Value;
        const Value *Field(const Value &object, const char *key)
        {
            if (!object.IsObject())
                return nullptr;
            const auto found = object.FindMember(key);
            return found == object.MemberEnd() ? nullptr : &found->value;
        }
        bool Parse(std::string_view text, rapidjson::Document &doc, std::string &error)
        {
            if (text.empty() || text.size() > 64 * 1024 * 1024) {
                error = "authoring document exceeds 64 MiB limit";
                return false;
            }
            doc.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag | rapidjson::kParseFullPrecisionFlag>(text.data(),
                                                                                                                                   text.size());
            if (doc.HasParseError() || !doc.IsObject()) {
                error = "invalid authoring JSON object";
                return false;
            }
            std::vector<std::pair<const Value *, uint32_t>> stack{{&doc, 0}};
            while (!stack.empty()) {
                const auto [value, depth] = stack.back();
                stack.pop_back();
                if (depth > 32) {
                    error = "authoring nesting exceeds 32";
                    return false;
                }
                if (value->IsObject()) {
                    std::set<std::string> names;
                    for (const auto &member : value->GetObject()) {
                        if (!names.emplace(member.name.GetString(), member.name.GetStringLength()).second) {
                            error = "duplicate authoring field";
                            return false;
                        }
                        stack.emplace_back(&member.value, depth + 1);
                    }
                } else if (value->IsArray()) {
                    for (const auto &element : value->GetArray())
                        stack.emplace_back(&element, depth + 1);
                }
            }
            return true;
        }
        bool Number(const Value &v, const char *name, double &out)
        {
            const auto *p = Field(v, name);
            if (!p || !p->IsNumber() || !std::isfinite(p->GetDouble()))
                return false;
            out = p->GetDouble();
            return true;
        }
        bool OptionalNumber(const Value &v, const char *name, double &out)
        {
            return Field(v, name) == nullptr || Number(v, name, out);
        }
        bool Integer(const Value &v, const char *name, uint32_t &out)
        {
            const auto *p = Field(v, name);
            if (!p || !p->IsUint())
                return false;
            out = p->GetUint();
            return true;
        }
        bool OptionalInteger(const Value &v, const char *name, uint32_t &out)
        {
            return Field(v, name) == nullptr || Integer(v, name, out);
        }
        bool OptionalBool(const Value &v, const char *name, bool &out)
        {
            const auto *p = Field(v, name);
            if (!p)
                return true;
            if (!p->IsBool())
                return false;
            out = p->GetBool();
            return true;
        }
        bool Text(const Value &v, const char *name, std::string &out, bool empty = false)
        {
            const auto *p = Field(v, name);
            if (!p || !p->IsString() || p->GetStringLength() > 1024 || (!empty && !p->GetStringLength()))
                return false;
            out.assign(p->GetString(), p->GetStringLength());
            return out.find('\0') == std::string::npos;
        }
        bool OptionalText(const Value &v, const char *name, std::string &out, bool empty = true)
        {
            return Field(v, name) == nullptr || Text(v, name, out, empty);
        }
        bool Strings(const Value &v, const char *name, std::vector<std::string> &out, bool empty = false)
        {
            const auto *p = Field(v, name);
            if (!p || !p->IsArray() || (!empty && p->Empty()))
                return false;
            for (const auto &item : p->GetArray()) {
                if (!item.IsString() || !item.GetStringLength() || item.GetStringLength() > 256)
                    return false;
                std::string text(item.GetString(), item.GetStringLength());
                if (text.find('\0') != std::string::npos)
                    return false;
                out.push_back(std::move(text));
            }
            return true;
        }
        bool ParseDistrict(std::string_view text, v2::DistrictKind &out)
        {
            if (text == "cbd")
                out = v2::DistrictKind::CBD;
            else if (text == "commercial")
                out = v2::DistrictKind::COMMERCIAL;
            else if (text == "residential")
                out = v2::DistrictKind::RESIDENTIAL;
            else if (text == "industrial")
                out = v2::DistrictKind::INDUSTRIAL;
            else if (text == "park")
                out = v2::DistrictKind::PARK;
            else if (text == "civic")
                out = v2::DistrictKind::CIVIC;
            else if (text == "waterfront")
                out = v2::DistrictKind::WATERFRONT;
            else if (text == "any")
                out = v2::DistrictKind::END;
            else
                return false;
            return true;
        }
        bool ParseRoofStyle(std::string_view text, v2::RoofStyle &out)
        {
            if (text == "flat")
                out = v2::RoofStyle::FLAT;
            else if (text == "parapet")
                out = v2::RoofStyle::PARAPET;
            else if (text == "stepped")
                out = v2::RoofStyle::STEPPED;
            else if (text == "gabled")
                out = v2::RoofStyle::GABLED;
            else
                return false;
            return true;
        }
        bool Failed(std::string &error, const char *message)
        {
            error = message;
            return false;
        }
    } // namespace
    bool DecodeBuildDocument(std::string_view text, CityBuildDocument &output, std::string &error)
    {
        rapidjson::Document doc;
        if (!Parse(text, doc, error))
            return false;
        CityBuildDocument d;
        if (!Integer(doc, "schema", d.schema) || d.schema != 2 || !Text(doc, "recipe", d.recipe) ||
            !Text(doc, "profile", d.profile) || !Text(doc, "appearance", d.appearance) || !Text(doc, "integration", d.integration) ||
            !Text(doc, "worldTemplate", d.worldTemplate) || !Text(doc, "materialManifest", d.materialManifest) || !Text(doc, "output", d.output) ||
            !Text(doc, "numericProfile", d.numericProfile) ||
            (d.numericProfile != "citylab-native-v2-mm" && d.numericProfile != "citylab-native-v2-metropolis"))
            return Failed(error, "build document: invalid schema/profile/references");
        const auto *m = Field(doc, "materials");
        if (!m || !m->IsObject())
            return Failed(error, "build document: missing material slots");
        const std::pair<const char *, std::string *> names[] = {{"grass", &d.materials.grass},
                                                                {"asphalt", &d.materials.asphalt},
                                                                {"curb", &d.materials.curb},
                                                                {"paving", &d.materials.paving},
                                                                {"roof", &d.materials.roof}};
        for (const auto &[name, value] : names)
            if (!Text(*m, name, *value))
                return Failed(error, "build document: invalid material slot");
        if (Field(*m, "water") != nullptr) {
            if (!Text(*m, "water", d.materials.water))
                return Failed(error, "build document: invalid water material slot");
        } else {
            d.materials.water = d.materials.grass;
        }
        output = std::move(d);
        error.clear();
        return true;
    }
    bool v2::ResolveBuildingRuleVersion(const CityBuildDocument &document, BuildingRuleVersion &output, std::string &error)
    {
        if (document.schema != 2)
            return Failed(error, "build document: unsupported building rule profile");
        if (document.numericProfile == "citylab-native-v2-mm") {
            output = BuildingRuleVersion::V1;
            error.clear();
            return true;
        }
        if (document.numericProfile == "citylab-native-v2-metropolis") {
            output = BuildingRuleVersion::V2;
            error.clear();
            return true;
        }
        return Failed(error, "build document: unsupported building rule profile");
    }
    bool v2::DecodeRecipeSource(std::string_view text, RecipeSource &output, std::string &error)
    {
        rapidjson::Document doc;
        if (!Parse(text, doc, error))
            return false;
        RecipeSource result;
        const auto  *seed = Field(doc, "seed");
        if (!Integer(doc, "schema", result.schema) || result.schema != 1 || !seed || !seed->IsUint64())
            return Failed(error, "layout recipe: invalid version or seed");
        result.seed = seed->GetUint64();

        if (const auto *proc = Field(doc, "procedural")) {
            if (!proc->IsObject())
                return Failed(error, "layout recipe: invalid procedural configuration");
            result.useProcedural   = true;
            auto &p                = result.procedural;
            p.seed                 = result.seed;
            if (!OptionalNumber(*proc, "widthMeters", p.widthMeters) || !OptionalNumber(*proc, "depthMeters", p.depthMeters) ||
                !OptionalNumber(*proc, "blockSpanX", p.blockSpanX) || !OptionalNumber(*proc, "blockSpanZ", p.blockSpanZ) ||
                !OptionalInteger(*proc, "arterialEvery", p.arterialEvery) || !OptionalInteger(*proc, "collectorEvery", p.collectorEvery) ||
                !OptionalNumber(*proc, "arterialWidth", p.arterialWidth) || !OptionalNumber(*proc, "arterialSidewalk", p.arterialSidewalk) ||
                !OptionalNumber(*proc, "collectorWidth", p.collectorWidth) || !OptionalNumber(*proc, "collectorSidewalk", p.collectorSidewalk) ||
                !OptionalNumber(*proc, "localWidth", p.localWidth) || !OptionalNumber(*proc, "localSidewalk", p.localSidewalk) ||
                !OptionalNumber(*proc, "organicJitter", p.organicJitter) || !OptionalNumber(*proc, "curveOffset", p.curveOffset) ||
                !OptionalNumber(*proc, "elevationAmplitude", p.elevationAmplitude) ||
                !OptionalNumber(*proc, "elevationWavelength", p.elevationWavelength) || !OptionalBool(*proc, "enableRiver", p.enableRiver) ||
                !OptionalNumber(*proc, "riverCenterZ", p.riverCenterZ) || !OptionalNumber(*proc, "riverHalfWidth", p.riverHalfWidth) ||
                !OptionalInteger(*proc, "bridgeSpacingBlocks", p.bridgeSpacingBlocks) ||
                !OptionalNumber(*proc, "cbdRadiusFraction", p.cbdRadiusFraction) ||
                !OptionalNumber(*proc, "commercialRadiusFraction", p.commercialRadiusFraction) ||
                !OptionalNumber(*proc, "industrialSectorAngle", p.industrialSectorAngle) ||
                !OptionalNumber(*proc, "parkFraction", p.parkFraction))
                return Failed(error, "layout recipe: invalid procedural city parameters");
            output = std::move(result);
            error.clear();
            return true;
        }

        const auto *nodes = Field(doc, "nodes"), *roads = Field(doc, "roads");
        if (!nodes || !nodes->IsArray() || nodes->Size() < 3 || !roads || !roads->IsArray() || roads->Size() < 3)
            return Failed(error, "layout recipe: invalid network capacity");
        result.nodes.reserve(nodes->Size());
        for (const auto &value : nodes->GetArray()) {
            NodeSource node;
            if (!Text(value, "id", node.id) || !Number(value, "x", node.x) || !Number(value, "z", node.z))
                return Failed(error, "layout recipe: invalid node");
            if (Field(value, "y") != nullptr && !Number(value, "y", node.y))
                return Failed(error, "layout recipe: invalid node elevation");
            result.nodes.push_back(std::move(node));
        }
        result.roads.reserve(roads->Size());
        for (const auto &value : roads->GetArray()) {
            RoadSource road;
            if (!Text(value, "id", road.id) || !Text(value, "start", road.start) || !Text(value, "end", road.end) ||
                !Text(value, "pathSource", road.pathSource) || !Number(value, "width", road.width) || !Number(value, "sidewalk", road.sidewalk) ||
                !Integer(value, "rank", road.rank))
                return Failed(error, "layout recipe: invalid road descriptor");
            result.roads.push_back(std::move(road));
        }
        output = std::move(result);
        error.clear();
        return true;
    }
    bool v2::DecodeProfileSource(std::string_view text, ProfileSource &output, std::string &error)
    {
        rapidjson::Document doc;
        if (!Parse(text, doc, error))
            return false;
        ProfileSource result;
        auto         &p = result.planning;
        if (!Integer(doc, "schema", result.schema) || result.schema != 2 || !Text(doc, "mode", result.mode) ||
            (result.mode != "masses" && result.mode != "modules") || !Number(doc, "frontage", p.frontage) || !Number(doc, "depth", p.depth) ||
            !Number(doc, "cornerWidth", p.cornerWidth) || !Number(doc, "setback", p.setback) || !Number(doc, "curbHeight", p.curbHeight) ||
            !OptionalInteger(doc, "maxParcels", p.maxParcels) || !Strings(doc, "selectedLots", result.selectedLots, true))
            return Failed(error, "layout profile: invalid version, rule mode or planning dimensions");
        if (Field(doc, "subdivision") != nullptr) {
            std::string mode;
            if (!Text(doc, "subdivision", mode))
                return Failed(error, "layout profile: invalid subdivision mode");
            if (mode == "perimeter")
                p.subdivision = SubdivisionMode::PERIMETER;
            else if (mode == "obb_recursive")
                p.subdivision = SubdivisionMode::OBB_RECURSIVE;
            else
                return Failed(error, "layout profile: unsupported subdivision mode");
        }
        if (Field(doc, "maxGrade") != nullptr) {
            if (!Number(doc, "maxGrade", p.maxGrade) || p.maxGrade < 0 || p.maxGrade > 0.35)
                return Failed(error, "layout profile: invalid maxGrade");
        }
        const auto *sampling = Field(doc, "sampling"), *families = Field(doc, "families"), *modules = Field(doc, "modules");
        if (!sampling || !Number(*sampling, "absoluteLengthError", p.sampling.absoluteLengthError) ||
            !Number(*sampling, "relativeLengthError", p.sampling.relativeLengthError) || !Number(*sampling, "chordError", p.sampling.chordError) ||
            !Number(*sampling, "maxTangentAngle", p.sampling.maxTangentAngle) || !Number(*sampling, "maxStep", p.sampling.maxStep) ||
            !Integer(*sampling, "maxSamples", p.sampling.maxSamples) || !Integer(*sampling, "maxDepth", p.sampling.maxDepth) || !families ||
            !families->IsArray() || families->Empty() || !modules || !modules->IsArray())
            return Failed(error, "layout profile: invalid sampling controls or catalog");
        for (const auto &value : families->GetArray()) {
            Family family;
            if (!Text(value, "id", family.id) || !Text(value, "wallMaterial", family.wallMaterial) ||
                !Integer(value, "minFloors", family.minFloors) || !Integer(value, "maxFloors", family.maxFloors) ||
                !Number(value, "floorHeight", family.floorHeight) || !Number(value, "groundHeight", family.groundHeight) ||
                !Number(value, "bay", family.bay) || !Number(value, "fillerMax", family.fillerMax))
                return Failed(error, "layout profile: invalid style family");
            if (Field(value, "district") != nullptr) {
                std::string distStr;
                if (!Text(value, "district", distStr) || !ParseDistrict(distStr, family.district))
                    return Failed(error, "layout profile: invalid family district");
            }
            if (Field(value, "roofStyle") != nullptr) {
                std::string roofStr;
                if (!Text(value, "roofStyle", roofStr) || !ParseRoofStyle(roofStr, family.roofStyle))
                    return Failed(error, "layout profile: invalid family roofStyle");
            }
            if (!OptionalBool(value, "allowSetbackTower", family.allowSetbackTower) ||
                !OptionalInteger(value, "podiumFloors", family.podiumFloors) ||
                !OptionalNumber(value, "towerInsetRatio", family.towerInsetRatio) ||
                !OptionalNumber(value, "parapetHeight", family.parapetHeight))
                return Failed(error, "layout profile: invalid family massing options");
            result.families.push_back(std::move(family));
        }
        for (const auto &value : modules->GetArray()) {
            ModuleSource module;
            auto        &d    = module.descriptor;
            uint32_t     role = 0;
            if (!Text(value, "token", d.token) || !Text(value, "family", d.family) || !Integer(value, "role", role) ||
                role >= static_cast<uint32_t>(ModuleRole::END) || !Number(value, "width", d.width) || !Number(value, "height", d.height) ||
                !Number(value, "depth", d.depth) || !Number(value, "weight", d.weight) || !Text(value, "source", module.source) ||
                !Text(value, "uuid", module.uuid) || !Text(value, "statistics", module.statistics))
                return Failed(error, "layout profile: invalid module descriptor or binding");
            d.role                  = static_cast<ModuleRole>(role);
            const auto matchesPoint = [&](const Value *point, double x) {
                return point && point->IsArray() && point->Size() == 3 && (*point)[0].IsNumber() && (*point)[1].IsNumber() &&
                       (*point)[2].IsNumber() && (*point)[0].GetDouble() == x && (*point)[1].GetDouble() == 0 && (*point)[2].GetDouble() == 0;
            };
            const auto *connectors = Field(value, "connectors");
            if (!matchesPoint(Field(value, "pivot"), 0) || !connectors || !matchesPoint(Field(*connectors, "left"), 0) ||
                !matchesPoint(Field(*connectors, "right"), d.width))
                return Failed(error, "layout profile: unsupported module pivot/connectors");
            result.modules.push_back(std::move(module));
        }
        if (const auto *sf = Field(doc, "streetFurniture")) {
            if (!sf->IsObject())
                return Failed(error, "layout profile: invalid streetFurniture section");
            auto &f = result.streetFurniture;
            if (!OptionalText(*sf, "lampToken", f.lampToken) || !OptionalText(*sf, "treeToken", f.treeToken) ||
                !OptionalText(*sf, "benchToken", f.benchToken) || !OptionalText(*sf, "signalToken", f.signalToken) ||
                !OptionalText(*sf, "parkTreeToken", f.parkTreeToken) || !OptionalNumber(*sf, "lampSpacing", f.lampSpacing) ||
                !OptionalNumber(*sf, "treeSpacing", f.treeSpacing) || !OptionalNumber(*sf, "benchSpacing", f.benchSpacing) ||
                !OptionalNumber(*sf, "parkTreeSpacing", f.parkTreeSpacing) || !OptionalNumber(*sf, "curbOffset", f.curbOffset) ||
                !OptionalNumber(*sf, "cornerClearance", f.cornerClearance))
                return Failed(error, "layout profile: invalid streetFurniture fields");
        }
        if (result.mode == "modules" && result.modules.empty())
            return Failed(error, "layout profile: module mode needs a catalog");
        if (result.mode == "masses" && !result.modules.empty())
            return Failed(error, "layout profile: mass-only mode cannot bind modules");
        output = std::move(result);
        error.clear();
        return true;
    }
} // namespace sky::pcg::city
