//
// Created on 2026/12/02.
//

#include <pcg/city/builder/CityBuilder.h>

#include "CitySources.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <content/assets/SpatialPathSource.h>
#include <fstream>
#include <pcg/city/CityProcedural.h>
#include <pcg/city/assets/CityAssets.h>
#include <set>
#include <sstream>
#include <unordered_set>

namespace sky::pcg::city {
    namespace fs = std::filesystem;
    namespace {
        using Clock = std::chrono::steady_clock;
        constexpr size_t kMaxTextInputBytes    = 64 * 1024 * 1024;
        constexpr size_t kMaxModuleBinaryBytes = 256 * 1024 * 1024;

        double ElapsedMs(Clock::time_point start)
        {
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        }
        bool Within(const fs::path &root, const fs::path &path)
        {
            const auto relative = path.lexically_relative(root);
            if (relative.empty() || relative.is_absolute())
                return false;
            return std::none_of(relative.begin(), relative.end(), [](const auto &part) { return part == ".."; });
        }
        bool Resolve(const fs::path &root, const fs::path &relative, fs::path &out)
        {
            if (relative.empty() || relative.is_absolute())
                return false;
            std::error_code ec;
            out = fs::weakly_canonical(root / relative, ec);
            return !ec && Within(root, out);
        }
        bool ReadFileBytes(const fs::path &path, std::string &bytes, bool optional, bool &exists, size_t maxBytes = kMaxTextInputBytes)
        {
            std::error_code ec;
            exists = fs::exists(path, ec);
            if (ec)
                return false;
            if (!exists) {
                bytes.clear();
                return optional;
            }
            const auto size = fs::file_size(path, ec);
            if (ec || size > maxBytes)
                return false;
            std::ifstream file(path, std::ios::binary);
            if (!file)
                return false;
            std::string result(static_cast<size_t>(size), '\0');
            if (size && !file.read(result.data(), static_cast<std::streamsize>(size)))
                return false;
            bytes = std::move(result);
            return true;
        }
        bool WriteFileBytes(const fs::path &path, std::span<const uint8_t> bytes)
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            if (!file)
                return false;
            for (size_t offset = 0; offset < bytes.size();) {
                const auto size = std::min<size_t>(bytes.size() - offset, 1024 * 1024);
                file.write(reinterpret_cast<const char *>(bytes.data() + offset), static_cast<std::streamsize>(size));
                if (!file)
                    return false;
                offset += size;
            }
            file.close();
            return !file.fail();
        }
        bool WorldFilename(const rapidjson::Value &value)
        {
            const std::string_view path(value.GetString(), value.GetStringLength());
            if (path.find('\0') != std::string_view::npos)
                return false;
            const auto name = path.substr(path.find_last_of("/\\") + 1);
            return name.size() > 6 && name.size() <= 128 && name.front() != '.' && name.ends_with(".world") &&
                   std::all_of(name.begin(), name.end(), [](char c) {
                       return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
                   });
        }
        bool ParseManifest(std::string_view text, rapidjson::Document &output)
        {
            output.SetArray();
            std::istringstream    lines{std::string(text)};
            std::string           line;
            std::set<std::string> files, identities;
            while (std::getline(lines, line)) {
                if (line.find_first_not_of(" \t\r\n") == std::string::npos)
                    continue;
                rapidjson::Document entry;
                if (!json::Parse(line, entry) || !entry.IsObject() || !entry.HasMember("file") || !entry["file"].IsString() ||
                    !entry.HasMember("id") || !entry["id"].IsString())
                    return false;
                const std::string name(entry["file"].GetString(), entry["file"].GetStringLength());
                const std::string id(entry["id"].GetString(), entry["id"].GetStringLength());
                if (name.empty() || name.size() > 256 || name.find_first_of("/\\\0", 0, 3) != std::string::npos || !UuidText(id) ||
                    !files.insert(name).second || !identities.insert(Uuid::CreateFromString(id).ToString()).second)
                    return false;
                output.PushBack(json::Copy(entry, output.GetAllocator()), output.GetAllocator());
            }
            return true;
        }
        ProductStatus Invalid(std::string text)
        {
            return {ProductError::InvalidData, std::move(text)};
        }
        bool Cancelled(const CityBuildRequest &request)
        {
            return request.cancelled && request.cancelled->load(std::memory_order_relaxed);
        }
        ProductStatus Cancel()
        {
            return {ProductError::Busy, "City generation cancelled before publication", AssetCommitState::NotCommitted, "cancelled"};
        }
        bool MatchesDigest(const std::string &bytes, const rapidjson::Value &hash)
        {
            std::string digest;
            const auto  span = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
            return DigestBytes(span, digest) && hash.IsString() && digest == hash.GetString();
        }

        class InputSnapshotStore {
        public:
            bool Snapshot(const fs::path &path, std::string &bytes, bool optional = false, size_t maxBytes = kMaxTextInputBytes)
            {
                if (const auto found = index_.find(path); found != index_.end()) {
                    auto &entry = entries_[found->second];
                    if (!optional && !entry.exists)
                        return false;
                    entry.maxBytes = std::max(entry.maxBytes, maxBytes);
                    bytes          = entry.bytes;
                    return true;
                }
                bool exists = false;
                if (!ReadFileBytes(path, bytes, optional, exists, maxBytes))
                    return false;
                index_.emplace(path, entries_.size());
                entries_.push_back({path, bytes, maxBytes, exists});
                return true;
            }
            ProductStatus VerifyUnchanged(const char *messagePrefix, bool includePath) const
            {
                for (const auto &entry : entries_) {
                    std::string current;
                    bool        exists = false;
                    if (!ReadFileBytes(entry.path, current, true, exists, entry.maxBytes) || exists != entry.exists || current != entry.bytes)
                        return {ProductError::Stale, includePath ? std::string(messagePrefix) + entry.path.string() : std::string(messagePrefix)};
                }
                return {};
            }
            ProductStatus BuildInputHashes(const fs::path &project, json::Value &hashes, json::Allocator &allocator) const
            {
                hashes.SetObject();
                for (const auto &entry : entries_) {
                    std::string current;
                    bool        exists = false;
                    if (!ReadFileBytes(entry.path, current, true, exists, entry.maxBytes) || exists != entry.exists || current != entry.bytes)
                        return {ProductError::Stale, "input changed during generation: " + entry.path.string()};
                    const auto  span = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(entry.bytes.data()), entry.bytes.size());
                    std::string hash;
                    if (!DigestBytes(span, hash))
                        return Invalid("input fingerprint failed");
                    hashes.AddMember(json::Text(entry.path.lexically_relative(project).generic_string(), allocator), json::Text(hash, allocator),
                                     allocator);
                }
                return {};
            }

        private:
            struct Entry {
                fs::path    path;
                std::string bytes;
                size_t      maxBytes = kMaxTextInputBytes;
                bool        exists   = false;
            };
            std::vector<Entry>         entries_;
            std::map<fs::path, size_t> index_;
        };

        ProductStatus ValidateModuleStatistics(const fs::path          &project,
                                               const fs::path          &assetRoot,
                                               const v2::ProfileSource &spatialProfile,
                                               InputSnapshotStore      &snapshots,
                                               SourceDocuments         &docs)
        {
            for (const auto &module : spatialProfile.modules) {
                if (!UuidText(module.uuid) || docs.modules.contains(module.descriptor.token))
                    return Invalid("invalid or duplicate module binding");
                fs::path            source, statisticsPath;
                std::string         sourceBytes, statisticsBytes, manifestBytes;
                rapidjson::Document statistics, moduleManifest;
                if (!Resolve(project, module.source, source) || !Within(assetRoot, source) || source.extension() != ".glb" ||
                    !Resolve(project, module.statistics, statisticsPath) ||
                    !snapshots.Snapshot(source, sourceBytes, false, kMaxModuleBinaryBytes) || !snapshots.Snapshot(statisticsPath, statisticsBytes) ||
                    !json::Parse(statisticsBytes, statistics) || !statistics.IsArray() ||
                    !snapshots.Snapshot(source.parent_path() / "assets.jsonl", manifestBytes) || !ParseManifest(manifestBytes, moduleManifest))
                    return Invalid("module source/statistics/manifest unavailable: " + module.descriptor.token);
                const rapidjson::Value *record = nullptr, *measure = nullptr;
                for (const auto &entry : moduleManifest.GetArray())
                    if (entry["file"].GetString() == source.filename().string())
                        record = &entry;
                if (!record || Uuid::CreateFromString((*record)["id"].GetString()) != Uuid::CreateFromString(module.uuid))
                    return Invalid("module identity differs from source manifest: " + module.descriptor.token);
                for (const auto &entry : statistics.GetArray()) {
                    const auto *id = json::Find(entry, {"sourceUuid"}), *target = json::Find(entry, {"target"});
                    if (id && id->IsString() && target && target->IsString() && std::string_view(target->GetString()) == "common" &&
                        Uuid::CreateFromString(id->GetString()) == Uuid::CreateFromString(module.uuid)) {
                        if (measure)
                            return Invalid("ambiguous module statistics: " + module.descriptor.token);
                        measure = &entry;
                    }
                }
                if (!measure || !measure->IsObject())
                    return Invalid("missing module statistics: " + module.descriptor.token);
                const auto &m = *measure;
                for (const auto *name : {"producer", "source", "mount", "sourceSha256", "product", "productSha256", "inputFingerprint"})
                    if (!m.HasMember(name) || !m[name].IsString() || !m[name].GetStringLength())
                        return Invalid("invalid module statistics strings");
                for (const auto *name : {"schema", "sourceBytes", "triangles", "indices", "vertices", "productBytes"})
                    if (!m.HasMember(name) || !m[name].IsUint64())
                        return Invalid("invalid module statistics integers");
                auto reportedSource = std::string(m["source"].GetString());
                std::replace(reportedSource.begin(), reportedSource.end(), '\\', '/');
                if (m["schema"].GetUint64() != 1 || std::string_view(m["producer"].GetString()) != "Aurora.MeshStatistics.v1" ||
                    std::string_view(m["mount"].GetString()) != "workspace" ||
                    reportedSource != source.lexically_relative(assetRoot).generic_string() || m["triangles"].GetUint64() == 0 ||
                    m["indices"].GetUint64() != m["triangles"].GetUint64() * 3)
                    return Invalid("unsupported or mismatched module statistics");
                if (m["sourceBytes"].GetUint64() != sourceBytes.size() || !MatchesDigest(sourceBytes, m["sourceSha256"]))
                    return {ProductError::Stale, "module source changed since cook: " + module.descriptor.token};
                fs::path    product;
                std::string productBytes;
                if (!Resolve(project, m["product"].GetString(), product) || !Within(project / "products", product))
                    return Invalid("module product escapes project ownership: " + module.descriptor.token);
                if (!snapshots.Snapshot(product, productBytes, false, kMaxModuleBinaryBytes)) {
                    std::error_code sizeEc;
                    if (fs::exists(product, sizeEc) && !sizeEc && fs::file_size(product, sizeEc) > kMaxModuleBinaryBytes && !sizeEc)
                        return Invalid("module product exceeds 64 MiB limit: " + module.descriptor.token);
                    return {ProductError::Stale, "module product changed since statistics export: " + module.descriptor.token};
                }
                if (productBytes.size() != m["productBytes"].GetUint64() || !MatchesDigest(productBytes, m["productSha256"]))
                    return {ProductError::Stale, "module product changed since statistics export: " + module.descriptor.token};
                const auto *configurations = json::Find(m, {"configurationFiles"});
                if (!configurations || !configurations->IsArray() || configurations->Empty() || configurations->Size() > 32)
                    return Invalid("missing module cook configuration hashes");
                for (const auto &configuration : configurations->GetArray()) {
                    const auto *path = json::Find(configuration, {"path"}), *hash = json::Find(configuration, {"sha256"});
                    fs::path    configPath;
                    std::string bytes;
                    if (!path || !path->IsString() || !hash || !Resolve(project, path->GetString(), configPath) ||
                        !snapshots.Snapshot(configPath, bytes) || !MatchesDigest(bytes, *hash))
                        return {ProductError::Stale, "module cook configuration changed or is not project-owned"};
                }
                const auto         *expectedBindings = json::Find(*record, {"cook", "settings", "common", "materialBindings"});
                const auto         *reportedBindings = json::Find(m, {"effectiveConfig", "materialBindings"});
                rapidjson::Document expected, reported;
                std::string         expectedDigest, reportedDigest;
                if (!expectedBindings || !expectedBindings->IsString() || !reportedBindings || !reportedBindings->IsString() ||
                    !json::Parse(expectedBindings->GetString(), expected) || !json::Parse(reportedBindings->GetString(), reported) ||
                    !DigestJson(expected, expectedDigest) || !DigestJson(reported, reportedDigest) || expectedDigest != reportedDigest)
                    return {ProductError::Stale, "module material bindings changed since cook"};
                const auto *bounds = json::Find(m, {"bounds"});
                if (!bounds || !bounds->IsArray() || bounds->Size() != 2)
                    return Invalid("missing measured module bounds");
                for (const auto &point : bounds->GetArray()) {
                    if (!point.IsArray() || point.Size() != 3)
                        return Invalid("invalid measured module bounds");
                    for (const auto &v : point.GetArray())
                        if (!v.IsNumber() || !std::isfinite(v.GetDouble()))
                            return Invalid("non-finite measured module bounds");
                }
                const auto &low = (*bounds)[0], &high = (*bounds)[1];
                if (std::abs(low[0].GetDouble()) > .001 || std::abs(low[1].GetDouble()) > .001 ||
                    std::abs(high[0].GetDouble() - module.descriptor.width) > .001 ||
                    std::abs(high[1].GetDouble() - module.descriptor.height) > .001 || low[2].GetDouble() < -module.descriptor.depth ||
                    high[2].GetDouble() > module.descriptor.depth)
                    return Invalid("module pivot/occupancy does not match measured bounds: " + module.descriptor.token);
                docs.modules.emplace(module.descriptor.token,
                                     SourceDocuments::ModuleMeasure{module.uuid, module.source, m["triangles"].GetUint64(), sourceBytes.size()});
            }
            return {};
        }

        ProductStatus RunSpatialPipeline(const CityBuildRequest       &request,
                                         const CityBuildDocument      &document,
                                         const CityInputs             &inputs,
                                         const v2::Network            &network,
                                         const v2::RecipeSource       &spatialRecipe,
                                         const v2::ProfileSource      &spatialProfile,
                                         SourceDocuments              &docs,
                                         Clock::time_point             started,
                                         json::Allocator              &allocator,
                                         std::string                  &planText,
                                         std::vector<SourceGroupFile> &files,
                                         CityBuildReport              &candidate)
        {
            v2::Layout         layout;
            v2::BuildingLayout buildings;
            v2::Diagnostic     diagnostic;
            std::string        error;
            if (!v2::BuildRoadLayout(network, layout, diagnostic))
                return Invalid(diagnostic.Describe());
            if (spatialRecipe.useProcedural) {
                auto procParams    = spatialRecipe.procedural;
                procParams.seed    = network.seed;
                procParams.profile = network.profile;
                v2::AssignProceduralDistricts(procParams, layout);
            }
            if (Cancelled(request))
                return Cancel();
            std::unordered_set<std::string> parkBlocks;
            for (const auto &block : layout.blocks)
                if (block.isPark)
                    parkBlocks.insert(block.id);
            std::vector<v2::Lot> selected;
            if (spatialProfile.selectedLots.empty()) {
                selected.reserve(layout.lots.size());
                for (const auto &lot : layout.lots)
                    if (!parkBlocks.contains(lot.block))
                        selected.push_back(lot);
            } else {
                std::set<std::string> seenLots;
                for (const auto &id : spatialProfile.selectedLots) {
                    if (!seenLots.insert(id).second)
                        return Invalid("duplicate selected lot: " + id);
                    const auto found = std::find_if(layout.lots.begin(), layout.lots.end(), [&](const auto &lot) { return lot.id == id; });
                    if (found == layout.lots.end())
                        return Invalid("unknown selected lot: " + id);
                    selected.push_back(*found);
                }
            }
            std::vector<v2::Module> modules;
            modules.reserve(spatialProfile.modules.size());
            for (const auto &module : spatialProfile.modules)
                modules.push_back(module.descriptor);
            v2::BuildingRuleVersion ruleVersion{};
            if (!v2::ResolveBuildingRuleVersion(document, ruleVersion, error))
                return Invalid(error);
            if (!selected.empty() &&
                !v2::BuildBuildingLayout(selected, modules, spatialProfile.families, network.seed, ruleVersion, buildings, diagnostic))
                return Invalid(diagnostic.Describe());
            const auto &sf = spatialProfile.streetFurniture;
            const bool  hasFurniture =
                !sf.lampToken.empty() || !sf.treeToken.empty() || !sf.benchToken.empty() || !sf.signalToken.empty() || !sf.parkTreeToken.empty();
            if (hasFurniture) {
                std::vector<v2::Placement> furniture;
                if (!v2::BuildStreetFurniture(layout, sf, network.seed, furniture, diagnostic))
                    return Invalid(diagnostic.Describe());
                buildings.placements.insert(buildings.placements.end(), std::make_move_iterator(furniture.begin()),
                                            std::make_move_iterator(furniture.end()));
            }
            candidate.planMilliseconds = ElapsedMs(started);
            auto planValue             = LayoutJson(layout, buildings, allocator);
            if (!json::Encode(planValue, planText) || !DigestJson(planValue, candidate.planningDigest))
                return Invalid("plan encoding failed");
            if (Cancelled(request))
                return Cancel();
            if (request.planOnly)
                return request.publish ? Invalid("plan-only cannot publish sources") : ProductStatus{};
            const auto                 geometryStart = Clock::now();
            v2::Assembly               assembly;
            const v2::SurfaceMaterials surfaceMaterials{inputs.materials.asphalt, inputs.materials.paving, inputs.materials.curb,
                                                        inputs.materials.grass, inputs.materials.roof,
                                                        inputs.materials.water.empty() ? inputs.materials.grass : inputs.materials.water};
            const v2::AssemblyOptions  assemblyOptions{inputs.streaming.enabled ? inputs.streaming.cellSize : 0.0, inputs.streaming.enabled, true};
            if (!v2::BuildAssembly(layout, buildings, network.profile.curbHeight, assembly, diagnostic, surfaceMaterials, assemblyOptions))
                return Invalid(diagnostic.Describe());
            candidate.geometryMilliseconds = ElapsedMs(geometryStart);
            if (Cancelled(request))
                return Cancel();
            const auto sourceStart = Clock::now();
            const auto encoded     = EncodeLayoutSources(inputs, assembly, docs, files, candidate);
            if (!encoded)
                return encoded;
            candidate.sourceMilliseconds = ElapsedMs(sourceStart);
            return {};
        }
    } // namespace

    ProductStatus BuildCity(const CityBuildRequest &request, CityBuildReport &report)
    {
        const auto started = Clock::now();
        if (Cancelled(request))
            return Cancel();
        std::error_code ec;
        auto            project = fs::weakly_canonical(request.project, ec);
        if (ec)
            return Invalid("invalid project path");
        if (fs::is_regular_file(project, ec))
            project = project.parent_path();
        if (ec || !fs::is_directory(project, ec) || ec)
            return Invalid("project directory does not exist");

        InputSnapshotStore snapshots;
        fs::path           documentPath;
        if (!Resolve(project, request.document, documentPath))
            return Invalid("build document must be project-relative");
        std::string documentBytes, error;
        if (!snapshots.Snapshot(documentPath, documentBytes))
            return {ProductError::IOError, "cannot read City build document"};
        CityBuildDocument document;
        if (!DecodeBuildDocument(documentBytes, document, error))
            return Invalid(error);

        SourceDocuments                                             docs;
        const std::pair<const std::string *, rapidjson::Document *> jsonInputs[] = {{&document.recipe, &docs.recipe},
                                                                                    {&document.profile, &docs.profile},
                                                                                    {&document.appearance, &docs.appearance},
                                                                                    {&document.integration, &docs.integration},
                                                                                    {&document.worldTemplate, &docs.worldTemplate}};
        std::string                                                 recipeBytes, profileBytes;
        for (const auto &[relative, doc] : jsonInputs) {
            fs::path    path;
            std::string bytes;
            if (!Resolve(project, *relative, path) || !snapshots.Snapshot(path, bytes) || !json::Parse(bytes, *doc) || !doc->IsObject())
                return Invalid("invalid project JSON: " + *relative);
            if (relative == &document.recipe)
                recipeBytes = bytes;
            if (relative == &document.profile)
                profileBytes = bytes;
        }

        CityInputs        inputs;
        inputs.materials = document.materials;
        v2::ProfileSource spatialProfile;
        v2::Network       network;
        v2::RecipeSource  spatialRecipe;
        if (!v2::DecodeRecipeSource(recipeBytes, spatialRecipe, error) || !v2::DecodeProfileSource(profileBytes, spatialProfile, error))
            return Invalid(error);
        network.seed    = spatialRecipe.seed;
        network.profile = spatialProfile.planning.ToCore();
        if (spatialRecipe.useProcedural) {
            auto           procParams = spatialRecipe.procedural;
            procParams.seed           = spatialRecipe.seed;
            procParams.profile        = network.profile;
            v2::Diagnostic procError;
            if (!v2::GenerateProceduralCityNetwork(procParams, network, procError))
                return Invalid(procError.Describe());
        } else {
            for (const auto &node : spatialRecipe.nodes)
                network.nodes.push_back({node.id, {node.x, node.z}, node.y});
            for (const auto &road : spatialRecipe.roads) {
                fs::path                   path;
                std::string                bytes;
                content::SpatialPathSource source;
                if (!Resolve(project, road.pathSource, path) || !snapshots.Snapshot(path, bytes) ||
                    !content::ParseSpatialPathSource(bytes, source, error))
                    return Invalid("road " + road.id + ": " + (error.empty() ? "invalid project path source" : error));
                network.roads.push_back({road.id, road.start, road.end, std::move(source.path), road.width, road.sidewalk, road.rank});
            }
        }

        auto &integration = docs.integration;
        if (!integration.HasMember("schema") || !integration["schema"].IsUint() || integration["schema"].GetUint() != 1 ||
            !integration.HasMember("namespace") || !integration["namespace"].IsString() ||
            !UuidText({integration["namespace"].GetString(), integration["namespace"].GetStringLength()}) || !integration.HasMember("world") ||
            !integration["world"].IsString() || !WorldFilename(integration["world"]) || !integration.HasMember("geometry_budget") ||
            !integration["geometry_budget"].IsObject())
            return Invalid("invalid native integration schema");
        docs.nameSpace     = Uuid::CreateFromString(integration["namespace"].GetString());
        const auto &budget = integration["geometry_budget"];
        for (const char *name : {"max_triangles", "max_glb_bytes"})
            if (!budget.HasMember(name) || !budget[name].IsUint64())
                return Invalid("invalid geometry budget");
        inputs.max_triangles = budget["max_triangles"].GetUint64();
        inputs.max_glb_bytes = budget["max_glb_bytes"].GetUint64();
        if (budget.HasMember("max_placements")) {
            if (!budget["max_placements"].IsUint64())
                return Invalid("invalid max_placements budget");
            inputs.max_placements = budget["max_placements"].GetUint64();
        }
        if (budget.HasMember("max_collision_pieces")) {
            if (!budget["max_collision_pieces"].IsUint64())
                return Invalid("invalid max_collision_pieces budget");
            inputs.max_collision_pieces = budget["max_collision_pieces"].GetUint64();
        }
        if (budget.HasMember("max_actors")) {
            if (!budget["max_actors"].IsUint64())
                return Invalid("invalid max_actors budget");
            inputs.max_actors = budget["max_actors"].GetUint64();
        }
        if (integration.HasMember("streaming")) {
            const auto &st = integration["streaming"];
            if (!st.IsObject())
                return Invalid("invalid streaming configuration");
            auto readBool = [&](const char *key, bool &out) -> bool {
                if (!st.HasMember(key))
                    return true;
                if (!st[key].IsBool())
                    return false;
                out = st[key].GetBool();
                return true;
            };
            auto readNum = [&](const char *key, double &out) -> bool {
                if (!st.HasMember(key))
                    return true;
                if (!st[key].IsNumber() || !std::isfinite(st[key].GetDouble()))
                    return false;
                out = st[key].GetDouble();
                return true;
            };
            if (!readBool("enabled", inputs.streaming.enabled) || !readNum("cellSize", inputs.streaming.cellSize) ||
                !readNum("loadRadius", inputs.streaming.loadRadius) || !readNum("unloadRadius", inputs.streaming.unloadRadius) ||
                !readBool("useInstancing", inputs.streaming.useInstancing) || !readBool("generateHlod", inputs.streaming.generateHlod) ||
                !readNum("hlodClusterSize", inputs.streaming.hlodClusterSize) ||
                !readNum("hlodLoadRadius", inputs.streaming.hlodLoadRadius) ||
                !readNum("hlodUnloadRadius", inputs.streaming.hlodUnloadRadius) ||
                !readNum("hlodTargetRatio", inputs.streaming.hlodTargetRatio) ||
                !readBool("generateL2Skyline", inputs.streaming.generateL2Skyline) ||
                !readNum("l2ClusterSize", inputs.streaming.l2ClusterSize) ||
                !readNum("l2LoadRadius", inputs.streaming.l2LoadRadius) ||
                !readNum("l2UnloadRadius", inputs.streaming.l2UnloadRadius) ||
                !readNum("l2MinBuildingHeight", inputs.streaming.l2MinBuildingHeight) ||
                !readBool("emitLayeredWorld", inputs.streaming.emitLayeredWorld))
                return Invalid("invalid streaming configuration values");
            if (inputs.streaming.enabled &&
                (inputs.streaming.cellSize <= 0.0 || inputs.streaming.loadRadius <= 0.0 ||
                 inputs.streaming.unloadRadius < inputs.streaming.loadRadius ||
                 (inputs.streaming.generateHlod &&
                  (inputs.streaming.hlodClusterSize < inputs.streaming.cellSize || inputs.streaming.hlodTargetRatio <= 0.0 ||
                   inputs.streaming.hlodTargetRatio > 1.0)) ||
                 (inputs.streaming.generateL2Skyline &&
                  (!inputs.streaming.generateHlod || inputs.streaming.l2ClusterSize < inputs.streaming.hlodClusterSize ||
                   inputs.streaming.l2LoadRadius <= 0.0 || inputs.streaming.l2UnloadRadius < inputs.streaming.l2LoadRadius ||
                   inputs.streaming.l2MinBuildingHeight < 0.0))))
                return Invalid("invalid streaming cell or HLOD parameters");
        }

        fs::path output, assetRoot, worldPath, materialPath;
        if (!Resolve(project, "assets", assetRoot) || !Resolve(project, document.output, output) || !Within(assetRoot, output) ||
            !Resolve(assetRoot, integration["world"].GetString(), worldPath) || worldPath.parent_path() != output ||
            !Resolve(project, document.materialManifest, materialPath))
            return Invalid("output/World/material references escape project ownership");
        docs.sourcePrefix = output.lexically_relative(assetRoot).generic_string() + "/";
        docs.worldFile    = worldPath.filename().string();
        fs::path stage    = fs::weakly_canonical(request.stage, ec);
        if (request.stage.empty() || ec || Within(assetRoot, stage) || Within(stage, output) || fs::exists(stage, ec) || ec)
            return Invalid("stage must be a new directory outside active assets");
        std::string expectedManifest, expectedRevision, materialManifest;
        if (!snapshots.Snapshot(output / "assets.jsonl", expectedManifest, true) ||
            !snapshots.Snapshot(output / "source-group.revision", expectedRevision, true) || !snapshots.Snapshot(materialPath, materialManifest) ||
            !ParseManifest(expectedManifest, docs.manifest) || !ParseManifest(materialManifest, docs.materials))
            return Invalid("invalid or unreadable source manifest");
        if (fs::exists(output / SOURCE_GROUP_PENDING, ec) || ec)
            return {ProductError::Busy, "recover the pending Framework source group before generation"};
        for (const auto &record : docs.materials.GetArray()) {
            fs::path    path;
            std::string bytes;
            if (!Resolve(materialPath.parent_path(), record["file"].GetString(), path) || !snapshots.Snapshot(path, bytes))
                return Invalid("material source missing");
        }
        if (const auto status = ValidateModuleStatistics(project, assetRoot, spatialProfile, snapshots, docs); !status)
            return status;

        CityBuildReport              candidate;
        rapidjson::Document          scratch;
        auto                        &allocator = scratch.GetAllocator();
        std::string                  planText;
        std::vector<SourceGroupFile> files;
        const auto                   pipelineStatus =
            RunSpatialPipeline(request, document, inputs, network, spatialRecipe, spatialProfile, docs, started, allocator, planText, files, candidate);
        if (!pipelineStatus)
            return pipelineStatus;

        json::Value inputHashes(rapidjson::kObjectType);
        if (const auto status = snapshots.BuildInputHashes(project, inputHashes, allocator); !status)
            return status;
        auto        provenance = json::Object({{"schema", json::Value(1)},
                                               {"producer", json::Text("PCG.City.Native.v2", allocator)},
                                               {"numericProfile", json::Text(document.numericProfile, allocator)},
                                               {"inputs", std::move(inputHashes)}},
                                              allocator);
        std::string provenanceText;
        if (!json::Encode(provenance, provenanceText, true))
            return Invalid("provenance encoding failed");
        if (!request.planOnly)
            files.push_back({"city-provenance.json", std::vector<uint8_t>(provenanceText.begin(), provenanceText.end())});
        if (Cancelled(request))
            return Cancel();

        fs::create_directories(stage.parent_path(), ec);
        if (ec || !fs::create_directory(stage, ec) || ec)
            return {ProductError::IOError, "cannot create unique staging directory"};
        for (const auto &file : files)
            if (!WriteFileBytes(stage / file.name, file.bytes))
                return {ProductError::IOError, "stage write failed: " + file.name};
        const std::vector<uint8_t> planBytes(planText.begin(), planText.end());
        if (!WriteFileBytes(stage / "city-plan.json", planBytes))
            return {ProductError::IOError, "plan stage write failed"};
        if (Cancelled(request))
            return Cancel();

        if (request.publish) {
            fs::create_directories(output, ec);
            if (ec)
                return {ProductError::IOError, "cannot create output directory"};
            if (const auto status = snapshots.VerifyUnchanged("input changed before publication", false); !status)
                return status;
            FileSystemPtr filesystem = new NativeFileSystem(FilePath(output));
            const auto    published  = PublishSourceGroup(filesystem, files, expectedManifest, expectedRevision);
            if (published)
                report = candidate;
            return published;
        }
        report = candidate;
        return {};
    }
} // namespace sky::pcg::city
