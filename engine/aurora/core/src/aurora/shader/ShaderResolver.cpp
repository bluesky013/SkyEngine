//
// ShaderResolver implementation.
//

#include <aurora/shader/ShaderResolver.h>

#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderCacheWriter.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderUsage.h>

#include <core/file/FileSystem.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <unordered_set>

namespace sky::aurora {

    namespace {

        std::string DirOf(const std::string &path)
        {
            const auto pos = path.find_last_of('/');
            return pos == std::string::npos ? std::string() : path.substr(0, pos + 1);
        }

        std::string TrimLeft(std::string_view line)
        {
            size_t pos = 0;
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t' || line[pos] == '\r')) {
                ++pos;
            }
            return std::string(line.substr(pos));
        }

        bool ParseInclude(const std::string &line, std::string &out, bool &rootRelative, bool &macroInclude)
        {
            macroInclude       = false;
            const auto trimmed = TrimLeft(line);
            if (!trimmed.starts_with("#")) {
                return false;
            }
            size_t pos = 1;
            while (pos < trimmed.size() && (trimmed[pos] == ' ' || trimmed[pos] == '\t')) {
                ++pos;
            }
            if (trimmed.compare(pos, 7, "include") != 0) {
                return false;
            }
            pos += 7;
            if (pos >= trimmed.size() || (trimmed[pos] != ' ' && trimmed[pos] != '\t' && trimmed[pos] != '"' && trimmed[pos] != '<')) {
                return false;
            }
            const auto q1 = trimmed.find_first_not_of(" \t", pos);
            if (q1 == std::string::npos) {
                return false;
            }
            if (trimmed[q1] != '"' && trimmed[q1] != '<') {
                macroInclude = true;
                return false;
            }
            rootRelative  = trimmed[q1] == '<';
            const auto q2 = trimmed.find(rootRelative ? '>' : '"', q1 + 1);
            if (q2 == std::string::npos || q2 <= q1 + 1) {
                return false;
            }
            out = trimmed.substr(q1 + 1, q2 - q1 - 1);
            return true;
        }

        bool ParseSlangImport(const std::string &line, std::string &outModulePath)
        {
            std::string trimmed = TrimLeft(line);
            if (trimmed.starts_with("__exported")) {
                size_t p = 10;
                if (p >= trimmed.size() || (trimmed[p] != ' ' && trimmed[p] != '\t')) {
                    return false;
                }
                trimmed = TrimLeft(std::string_view(trimmed).substr(p));
            }
            if (!trimmed.starts_with("import")) {
                return false;
            }
            size_t pos = 6;
            if (pos >= trimmed.size() || (trimmed[pos] != ' ' && trimmed[pos] != '\t')) {
                return false;
            }
            while (pos < trimmed.size() && (trimmed[pos] == ' ' || trimmed[pos] == '\t')) {
                ++pos;
            }
            const size_t start = pos;
            while (pos < trimmed.size()) {
                const unsigned char ch = static_cast<unsigned char>(trimmed[pos]);
                if (std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.') {
                    ++pos;
                } else {
                    break;
                }
            }
            if (pos == start) {
                return false;
            }
            const size_t after = trimmed.find_first_not_of(" \t", pos);
            if (after == std::string::npos || trimmed[after] != ';') {
                return false;
            }
            std::string mod = trimmed.substr(start, pos - start);
            for (char &ch : mod) {
                if (ch == '.') {
                    ch = '/';
                }
            }
            outModulePath = mod + ".slang";
            return true;
        }

        bool ResolveDepPath(ShaderFileSystem               &fs,
                            const std::string              &fromPath,
                            const std::string              &spec,
                            bool                            rootRelative,
                            const std::vector<std::string> &includeRoots,
                            std::string                    &resolvedPath,
                            std::string                    &content,
                            uint64_t                       &contentHash)
        {
            const auto tryCandidate = [&](const std::string &candidate) {
                if (fs.ReadFileWithHash(candidate, content, contentHash)) {
                    resolvedPath = candidate;
                    return true;
                }
                return false;
            };
            if (!rootRelative && tryCandidate(DirOf(fromPath) + spec)) {
                return true;
            }
            for (const auto &root : includeRoots) {
                const std::string candidate = root.empty() ? spec : (root + "/" + spec);
                if (tryCandidate(candidate)) {
                    return true;
                }
            }
            if (rootRelative && tryCandidate(DirOf(fromPath) + spec)) {
                return true;
            }
            return false;
        }

        bool CollectStaticClosureRec(ShaderFileSystem               &fs,
                                     const std::string              &path,
                                     const std::vector<std::string> &includeRoots,
                                     std::map<std::string, uint64_t> &collected,
                                     std::set<std::string>          &unresolved,
                                     bool                           &hasMacroInclude,
                                     std::string                    *rootContent,
                                     ShaderFileSystem               &snapshot)
        {
            if (collected.contains(path)) {
                return true;
            }
            std::string content;
            uint64_t    contentHash = 0;
            if (!fs.ReadFileWithHash(path, content, contentHash)) {
                return false;
            }
            collected.emplace(path, contentHash);
            if (!snapshot.IsBundlePath(path)) {
                snapshot.AddVirtualFile(path, content);
            }
            if (rootContent != nullptr) {
                *rootContent = content;
            }

            size_t start = 0;
            while (start < content.size()) {
                const auto        end  = content.find('\n', start);
                const std::string line = content.substr(start, end == std::string::npos ? std::string::npos : end - start);
                std::string       inc;
                bool              rootRelative = false;
                bool              macroInc     = false;
                // Conservative scan covers static #include and Slang import directives; dynamic macro includes are captured via SlangFileSystemAdapter.
                if (ParseInclude(line, inc, rootRelative, macroInc)) {
                    std::string resolvedPath, depContent;
                    uint64_t    depHash = 0;
                    if (ResolveDepPath(fs, path, inc, rootRelative, includeRoots, resolvedPath, depContent, depHash)) {
                        if (!collected.contains(resolvedPath)) {
                            CollectStaticClosureRec(fs, resolvedPath, includeRoots, collected, unresolved, hasMacroInclude, nullptr, snapshot);
                        }
                    } else {
                        unresolved.insert("unresolved:" + inc);
                    }
                } else if (macroInc) {
                    hasMacroInclude = true;
                } else if (ParseSlangImport(line, inc)) {
                    std::string resolvedPath, depContent;
                    uint64_t    depHash = 0;
                    if (ResolveDepPath(fs, path, inc, true, includeRoots, resolvedPath, depContent, depHash)) {
                        if (!collected.contains(resolvedPath)) {
                            CollectStaticClosureRec(fs, resolvedPath, includeRoots, collected, unresolved, hasMacroInclude, nullptr, snapshot);
                        }
                    }
                }
                if (end == std::string::npos) {
                    break;
                }
                start = end + 1;
            }
            return true;
        }

        bool CaptureSources(ShaderFileSystem                  &sourceFs,
                            const std::string                 &relativePath,
                            const std::vector<std::string>    &extraDeps,
                            uint64_t                          &outHash,
                            std::string                       &outSource,
                            std::shared_ptr<ShaderFileSystem> &snapshot,
                            std::vector<ShaderSourceDepHash>  *outDeps = nullptr)
        {
            snapshot                = sourceFs.Snapshot(relativePath);
            ShaderFileSystem &scope = sourceFs.IsBundlePath(relativePath) ? *snapshot : sourceFs;
            const auto        roots = scope.IncludeRoots();

            std::map<std::string, uint64_t> collected;
            std::set<std::string>           unresolved;
            std::string                     root;
            bool                            hasMacroInclude = false;
            if (!CollectStaticClosureRec(scope, relativePath, roots, collected, unresolved, hasMacroInclude, &root, *snapshot)) {
                return false;
            }
            outSource = std::move(root);

            uint64_t companionHash = 0;
            const std::string companionPath = relativePath + ".json";
            if (scope.FileHash(companionPath, companionHash)) {
                collected[companionPath] = companionHash;
            }
            for (const auto &dep : extraDeps) {
                uint64_t depHash = 0;
                if (scope.FileHash(dep, depHash)) {
                    collected[dep] = depHash;
                }
            }

            uint64_t hash = kFnv1aBasis;
            hash          = HashMixBytes(HashMixU64(hash, relativePath.size()), relativePath);
            for (const auto &[depPath, depHash] : collected) {
                hash = HashMixBytes(HashMixU64(hash, depPath.size()), depPath);
                hash = HashMixU64(hash, depHash);
            }
            for (const auto &missing : unresolved) {
                hash = HashMixBytes(HashMixU64(hash, missing.size()), missing);
            }
            if (hasMacroInclude && sourceFs.IsBundlePath(relativePath)) {
                // Conservative fallback only for shaders using preprocessor-macro #include in a bundle.
                hash = HashMixU64(hash, snapshot->BundleFingerprint());
            }
            outHash = hash;
            if (outDeps != nullptr) {
                outDeps->clear();
                outDeps->reserve(collected.size());
                for (const auto &[depPath, depHash] : collected) {
                    outDeps->push_back({depPath, depHash});
                }
            }
            return true;
        }

        std::vector<ShaderSourceDepHash> MergeDepHashes(const std::vector<ShaderSourceDepHash> &left,
                                                        const std::vector<ShaderSourceDepHash> &right)
        {
            std::map<std::string, uint64_t> merged;
            for (const auto &dep : left) {
                merged[dep.path] = dep.hash;
            }
            for (const auto &dep : right) {
                merged[dep.path] = dep.hash;
            }
            std::vector<ShaderSourceDepHash> result;
            result.reserve(merged.size());
            for (const auto &[path, hash] : merged) {
                result.push_back({path, hash});
            }
            return result;
        }

        bool IndexSelectionContains(const ShaderCacheArtifact &record, const std::vector<ShaderVariantValue> &selection)
        {
            return std::ranges::find(record.selections, selection) != record.selections.end();
        }
    } // namespace

    std::shared_ptr<ShaderFileSystem> ShaderFileSystem::SnapshotProgram(std::span<const std::string> stagePaths)
    {
        auto snapshot              = std::make_shared<ShaderFileSystem>();
        snapshot->bundles          = bundles;
        snapshot->mFiles           = mFiles;
        snapshot->mBundleFileIndex = mBundleFileIndex;
        const auto                      roots = IncludeRoots();
        std::map<std::string, uint64_t> collected;
        std::set<std::string>           unresolved;
        bool                            hasMacroInclude = false;
        for (const auto &path : stagePaths) {
            if (IsBundlePath(path))
                continue;
            CollectStaticClosureRec(*this, path, roots, collected, unresolved, hasMacroInclude, nullptr, *snapshot);
            std::string companion;
            if (ReadFile(path + ".json", companion))
                snapshot->AddVirtualFile(path + ".json", std::move(companion));
        }
        return snapshot;
    }

    ShaderResolver::ShaderResolver(sky::IFileSystem                          *offlineRoot,
                                   sky::IFileSystem                          *localRoot,
                                   ShaderFileSystem                          &sourceFs,
                                   uint64_t                                   layoutFp,
                                   uint64_t,
                                   ShaderResolveMode                          mode,
                                   std::shared_ptr<const ShaderCompilerLease> compiler,
                                   std::shared_ptr<ShaderLocalCache>          localCache)
        : mCompiler(std::move(compiler))
        , mLocalCache(std::move(localCache))
        , mOffline(offlineRoot)
        , mLocal(localRoot)
        , mSourceFs(sourceFs)
        , mLayoutFp(layoutFp)
        , mMode(mode)
    {
    }
    bool ShaderResolver::HashSourceClosure(
        ShaderFileSystem &fs, const std::string &relativePath, const std::vector<std::string> &extraDeps, uint64_t &outHash, std::string &outSource)
    {
        std::shared_ptr<ShaderFileSystem> snapshot;
        return CaptureSources(fs, relativePath, extraDeps, outHash, outSource, snapshot);
    }
    bool ShaderResolver::SetAsyncCacheOwners(FileSystemPtr local, std::shared_ptr<ShaderCacheWriter> writer)
    {
        if (writer && writer->GetRoot() != local.Get())
            return false;
        mLocal      = local.Get();
        mWriter     = writer.get();
        mAsyncCache = std::make_shared<AsyncCacheOwners>(AsyncCacheOwners{std::move(local), std::move(writer), mLocalCache});
        return true;
    }
    bool ShaderResolver::ResolveSchema(
        const std::string &relativePath, uint32_t target, ShaderVariantSchema &outSchema, uint64_t &outSchemaFp, std::string *error)
    {
        if (mMode == ShaderResolveMode::DEVELOPMENT) {
            ShaderCompanion companion;
            if (LoadShaderCompanion(mSourceFs, relativePath, companion, nullptr)) {
                outSchema   = companion.schema;
                outSchemaFp = HashSchema(companion.schema);
                return true;
            }
        }
        for (auto *root : {mOffline, mMode == ShaderResolveMode::DEVELOPMENT ? mLocal : nullptr}) {
            if (root == nullptr) {
                continue;
            }
            if (root == mLocal && mWriter != nullptr) {
                if (mWriter->LookupSchema(target, relativePath, outSchema, outSchemaFp)) {
                    return true;
                }
                continue;
            }
            const auto lookup = ShaderCacheService::Get().GetOrLoadProductIndex(*root, target);
            const auto *entry = lookup != nullptr ? lookup->FindPath(relativePath) : nullptr;
            if (entry != nullptr) {
                outSchema   = entry->schema;
                outSchemaFp = entry->schemaFp;
                return true;
            }
        }
        if (error != nullptr) {
            *error = "shader schema absent or requires recook: " + relativePath;
        }
        return false;
    }
    ShaderResolveStatus
    ShaderResolver::PrepareShader(const Request &request, ShaderCompileResult &outResult, ShaderCompileTask &outTask, std::string *error)
    {
        auto fail = [error](const std::string &message) {
            if (error != nullptr) {
                *error = message;
            }
            return ShaderResolveStatus::Failed;
        };
        if (mMode >= ShaderResolveMode::END || request.target >= static_cast<uint32_t>(ShaderTarget::END) || request.relativePath.empty() ||
            request.entry.empty()) {
            return fail("invalid shader request");
        }
        ShaderVariantSchema localSchema;
        const auto         *schema   = request.schema;
        uint64_t            schemaFp = request.schemaFp;
        if (schema == nullptr) {
            if (!ResolveSchema(request.relativePath, request.target, localSchema, schemaFp, error)) {
                return ShaderResolveStatus::Failed;
            }
            schema = &localSchema;
        }
        ShaderVariantSchema mergedSchema;
        if (request.pipelineSchema != nullptr) {
            mergedSchema = MergeVariantSchemas(*schema, request.pipelineSchema);
            schema       = &mergedSchema;
            schemaFp     = 0;
        }
        std::string validation;
        if (!schema->Validate(&validation)) {
            return fail(validation);
        }
        const auto actualSchemaFp = HashSchema(*schema);
        if (schemaFp != 0 && schemaFp != actualSchemaFp) {
            return fail("shader schema fingerprint mismatch");
        }
        schemaFp         = actualSchemaFp;
        auto environment = request.environment;
        if (environment == ShaderTargetEnvironment{}) {
            if (mMode == ShaderResolveMode::PRODUCTS) {
                if (mOffline == nullptr ||
                    !LoadShaderProductEnvironment(*mOffline, static_cast<ShaderTarget>(request.target), environment, validation)) {
                    return fail(validation.empty() ? "PRODUCTS shader resolver has no published root" : validation);
                }
            } else {
                environment = DefaultShaderEnvironment(static_cast<ShaderTarget>(request.target));
            }
        }
        if (environment.target != static_cast<ShaderTarget>(request.target) || !NormalizeShaderEnvironment(environment, validation)) {
            return fail(validation.empty() ? "shader request target/environment mismatch" : validation);
        }
        ShaderCacheKey key;
        key.layoutFp    = mLayoutFp;
        key.schemaFp    = schemaFp;
        key.target      = request.target;
        key.stage       = static_cast<uint32_t>(request.stage);
        key.entryHash   = HashEntryName(request.entry);
        key.sourcePath  = request.relativePath;
        key.sourceEntry = request.entry;
        key.environment = environment;
        if (!CanonicalShaderVariants(request.variant, *schema, environment.target, key.variants, error)) {
            return ShaderResolveStatus::Failed;
        }
        key.variantHash = HashShaderVariants(key.variants);
        if (ShaderUsageStore::Enabled()) {
            ShaderUsageEntry usage;
            usage.relativePath  = request.relativePath;
            usage.entry         = request.entry;
            usage.stage         = static_cast<uint32_t>(request.stage);
            usage.target        = request.target;
            usage.variantHash   = request.variantHash != 0 ? request.variantHash : key.variantHash;
            usage.variantKey[0] = request.variantKey[0];
            usage.variantKey[1] = request.variantKey[1];
            usage.variantDump   = request.variantDump;
            usage.environment   = environment;
            if (request.variant != nullptr) {
                usage.variant = *request.variant;
            }
            ShaderUsageStore::Record(usage);
        }
        auto &cacheService = ShaderCacheService::Get();
        if (mMode == ShaderResolveMode::PRODUCTS) {
            if (mOffline == nullptr) {
                return fail("PRODUCTS shader resolver has no published root");
            }
            const auto selection = key.variants;
            const auto pubReq    = PublishedRequest(key);
            if (cacheService.LookupProductMemory(*mOffline, request.relativePath, pubReq, selection, outResult)) {
                cacheService.RecordMemoryHit();
                return ShaderResolveStatus::Ready;
            }
            const auto lookup = cacheService.GetOrLoadProductIndex(*mOffline, request.target);
            if (!lookup || !lookup->index) {
                return fail("published shader index absent, corrupt or requires recook");
            }
            const auto                *entry  = lookup->FindPath(request.relativePath);
            const ShaderCacheArtifact *record = nullptr;
            if (entry)
                for (const auto &published : entry->artifacts) {
                    const auto &candidate = published.second;
                    if (candidate.key.sourceEntry == key.sourceEntry && candidate.key.stage == key.stage &&
                        candidate.key.schemaFp == key.schemaFp && candidate.key.layoutFp == key.layoutFp &&
                        candidate.key.environment == key.environment && IndexSelectionContains(candidate, selection)) {
                        if (record && record->artifactId != candidate.artifactId)
                            return fail("Published selection maps to multiple stage artifacts");
                        record = &candidate;
                    }
                }
            if (record == nullptr) {
                return fail("published shader request/environment not found: " + request.relativePath + ":" + request.entry);
            }
            ShaderBlobStore store(mOffline, nullptr);
            if (!store.LoadArtifact(*record, outResult)) {
                return fail(store.LastError());
            }
            outResult.selection = selection;
            cacheService.StoreProductMemory(*mOffline, request.relativePath, pubReq, selection, outResult);
            cacheService.RecordOfflineHit();
            return ShaderResolveStatus::Ready;
        }

        const auto                        selection = key.variants;
        uint64_t                          sourceHash = 0;
        std::string                       source;
        std::shared_ptr<ShaderFileSystem> snapshot;
        std::vector<ShaderSourceDepHash>  staticDeps;
        if (!CaptureSources(mSourceFs, request.relativePath, request.depends, sourceHash, source, snapshot, &staticDeps)) {
            return fail("DEVELOPMENT shader source not found: " + request.relativePath);
        }
        const auto owner    = mCompiler ? mCompiler : ShaderCompilerFactory::Get().Acquire(true);
        auto      *compiler = owner ? owner->compiler.get() : nullptr;
        if (compiler == nullptr) {
            return fail("DEVELOPMENT shader resolution requires a compiler producer identity");
        }
        key.sourceHash = sourceHash;
        key.producer   = compiler->GetProducerIdentity(static_cast<ShaderTarget>(request.target));
        if (key.producer.compiler.empty() || key.producer.version.empty() || !key.producer.adapterVersion ||
            key.producer.reflectionVersion != ShaderReflection::kProtocolVersion) {
            return fail("DEVELOPMENT shader target has no valid compiler producer identity");
        }
        key.toolchainFp = ShaderProducerFingerprint(key.producer);

        const ShaderLocalMetaKey metaKey{request.relativePath, request.entry, request.stage, sourceHash, schemaFp, environment, key.producer};

        // Publish into Cook/product output root (mLocal/mWriter) only when mLocal is explicitly attached
        // and either this artifact is not yet in mLocal or selection is newly authorized.
        const auto publishCookSelection = [&](const ShaderCacheKey &artifactKey, bool alreadyInLocalWithSelection) {
            outResult.selection = selection;
            if (alreadyInLocalWithSelection) {
                return true;
            }
            if (mWriter != nullptr) {
                ShaderCacheWriter::Pending pending;
                pending.key          = artifactKey;
                pending.result       = outResult;
                pending.schema       = *schema;
                pending.schemaFp     = schemaFp;
                pending.sourceHash   = sourceHash;
                pending.relativePath = request.relativePath;
                pending.deps         = request.depends;
                return mWriter->Submit(std::move(pending), error);
            }
            if (mLocal == nullptr) {
                return true;
            }
            ShaderBlobStore store(mLocal, mLocal);
            // Skip rewriting immutable content-addressed blobs already present in Cook output.
            const auto dir = std::string(ShaderTargetDirName(artifactKey.target));
            constexpr char hex[] = "0123456789abcdef";
            std::string    blobName(16, '0');
            uint64_t       id = outResult.artifactId;
            for (int i = 15; i >= 0; --i) {
                blobName[static_cast<size_t>(i)] = hex[id & 15u];
                id >>= 4;
            }
            const std::string blobPath = dir + "/blobs/" + blobName + ".bin";
            if (!mLocal->FileExist(sky::FilePath(blobPath)) && !store.Store(artifactKey, outResult)) {
                if (error != nullptr) {
                    *error = store.LastError();
                }
                return false;
            }
            return UpsertLocalArtifact(*mLocal, dir, request.relativePath, *schema, schemaFp, artifactKey, outResult, request.depends, error);
        };

        auto probeWithBindings = [&](const std::vector<ShaderVariantBinding> &bindings, ShaderCacheKey &projectedKey) -> ShaderResolveStatus {
            projectedKey = key;
            if (!CanonicalShaderVariants(request.variant, *schema, environment.target, projectedKey.variants, &validation, &bindings)) {
                return fail(validation);
            }
            projectedKey.variantHash = HashShaderVariants(projectedKey.variants);

            // L0: process-wide RAM artifact cache (scoped to active DDC, offline root, or opt-in memory-only pool).
            sky::IFileSystem *l0Root = mLocalCache && mLocalCache->GetRoot() ? mLocalCache->GetRoot() : mOffline;
            const bool        l0Hit  = l0Root != nullptr ? cacheService.LookupMemory(*l0Root, projectedKey, *snapshot, outResult)
                                                         : (cacheService.IsMemoryOnlyCacheEnabled() &&
                                                            cacheService.LookupMemoryDefault(projectedKey, *snapshot, outResult));
            if (l0Hit) {
                cacheService.RecordMemoryHit();
                bool alreadyInCook = false;
                if (mLocal != nullptr) {
                    if (mWriter != nullptr) {
                        ShaderCacheArtifact existing;
                        alreadyInCook = mWriter->LookupArtifact(projectedKey, existing) && IndexSelectionContains(existing, selection);
                    } else {
                        const auto  lookup = cacheService.GetOrLoadProductIndex(*mLocal, projectedKey.target);
                        const auto *entry  = lookup != nullptr ? lookup->FindPath(projectedKey.sourcePath) : nullptr;
                        const auto *rec    = entry != nullptr ? FindArtifact(*entry, projectedKey) : nullptr;
                        alreadyInCook      = rec != nullptr && IndexSelectionContains(*rec, selection);
                    }
                }
                return publishCookSelection(projectedKey, alreadyInCook) ? ShaderResolveStatus::Ready : ShaderResolveStatus::Failed;
            }

            // L2: optional read-only offline / pre-cooked products seed.
            if (mOffline != nullptr) {
                const auto  lookup = cacheService.GetOrLoadProductIndex(*mOffline, projectedKey.target);
                const auto *entry  = lookup != nullptr ? lookup->FindPath(projectedKey.sourcePath) : nullptr;
                const auto *record = entry != nullptr ? FindArtifact(*entry, projectedKey) : nullptr;
                if (record != nullptr) {
                    ShaderBlobStore store(mOffline, nullptr);
                    if (store.LoadArtifact(*record, outResult)) {
                        cacheService.StoreMemory(*mOffline, projectedKey, outResult, staticDeps);
                        if (!outResult.variantBindings.empty()) {
                            cacheService.StoreMetaMemory(*mOffline, metaKey, outResult.variantBindings, staticDeps);
                        }
                        cacheService.RecordOfflineHit();
                        return publishCookSelection(projectedKey, false) ? ShaderResolveStatus::Ready : ShaderResolveStatus::Failed;
                    }
                }
            }

            // L1: decoupled content-addressed development / incremental-cook DDC.
            if (mLocalCache != nullptr) {
                std::vector<ShaderSourceDepHash> hitDeps;
                if (mLocalCache->LoadArtifact(projectedKey, *snapshot, outResult, &hitDeps)) {
                    if (auto *ddcRoot = mLocalCache->GetRoot()) {
                        cacheService.StoreMemory(*ddcRoot, projectedKey, outResult, hitDeps);
                        if (!outResult.variantBindings.empty()) {
                            cacheService.StoreMetaMemory(*ddcRoot, metaKey, outResult.variantBindings, hitDeps);
                        }
                    }
                    cacheService.RecordLocalHit();
                    return publishCookSelection(projectedKey, false) ? ShaderResolveStatus::Ready : ShaderResolveStatus::Failed;
                }
            }

            // Legacy / Cook output index lookup when mLocal is attached.
            if (mLocal != nullptr) {
                ShaderBlobStore     store(mLocal, nullptr);
                ShaderCacheArtifact record;
                bool                found = false;
                if (mWriter != nullptr) {
                    found = mWriter->LookupArtifact(projectedKey, record);
                } else {
                    const auto  lookup = cacheService.GetOrLoadProductIndex(*mLocal, projectedKey.target);
                    const auto *entry  = lookup != nullptr ? lookup->FindPath(projectedKey.sourcePath) : nullptr;
                    const auto *rec    = entry != nullptr ? FindArtifact(*entry, projectedKey) : nullptr;
                    if (rec != nullptr) {
                        record = *rec;
                        found  = true;
                    }
                }
                if (found && store.LoadArtifact(record, outResult)) {
                    cacheService.RecordLocalHit();
                    const bool alreadyRecorded = IndexSelectionContains(record, selection);
                    return publishCookSelection(projectedKey, alreadyRecorded) ? ShaderResolveStatus::Ready : ShaderResolveStatus::Failed;
                }
            }
            return ShaderResolveStatus::Compile;
        };

        // Zero-Slang fast path: synthesize COMPILE bindings directly when no schema entry declares a source symbol.
        sky::IFileSystem                 *metaCacheRoot    = mLocalCache && mLocalCache->GetRoot() ? mLocalCache->GetRoot() : mOffline;
        const bool                        schemaHasSymbols = std::ranges::any_of(schema->entries, [](const auto &entry) { return !entry.symbol.Empty(); });
        std::vector<ShaderVariantBinding> bindings;
        bool                              haveBindings = false;
        if (!schemaHasSymbols) {
            bindings.reserve(schema->entries.size());
            for (const auto &entry : schema->entries) {
                bindings.push_back({std::string(entry.key.GetStr()), {}, entry.type, ShaderVariantLowering::COMPILE, 0, entry.defaultValue});
            }
            std::sort(bindings.begin(), bindings.end(), [](const auto &a, const auto &b) { return a.key < b.key; });
            haveBindings = true;
        }
        if (!haveBindings) {
            std::vector<ShaderSourceDepHash> metaDeps;
            const bool metaMemHit = metaCacheRoot != nullptr
                                        ? cacheService.LookupMetaMemory(*metaCacheRoot, metaKey, *snapshot, bindings, metaDeps)
                                        : (cacheService.IsMemoryOnlyCacheEnabled() &&
                                           cacheService.LookupMetaMemoryDefault(metaKey, *snapshot, bindings, metaDeps));
            if (metaMemHit) {
                haveBindings = true;
            } else if (mLocalCache && mLocalCache->LoadMeta(metaKey, *snapshot, bindings, metaDeps)) {
                if (auto *ddcRoot = mLocalCache->GetRoot()) {
                    cacheService.StoreMetaMemory(*ddcRoot, metaKey, bindings, metaDeps);
                }
                haveBindings = true;
            } else {
                // Recover bindings from an existing offline or cook index entry without invoking Slang.
                auto recoverBindingsFromRoot = [&](sky::IFileSystem *root) -> bool {
                    if (root == nullptr) {
                        return false;
                    }
                    std::shared_ptr<const ShaderCacheIndexLookup> lookup;
                    if (root == mLocal && mWriter != nullptr) {
                        lookup = mWriter->Snapshot(key.target);
                    } else {
                        lookup = cacheService.GetOrLoadProductIndex(*root, key.target);
                    }
                    const auto *entry = lookup != nullptr ? lookup->FindPath(key.sourcePath) : nullptr;
                    if (entry == nullptr) {
                        return false;
                    }
                    const ShaderCacheArtifact *candidate = nullptr;
                    for (const auto &item : entry->artifacts) {
                        const auto &rec = item.second;
                        if (rec.key.sourceEntry == key.sourceEntry && rec.key.stage == key.stage && rec.key.sourceHash == key.sourceHash &&
                            rec.key.schemaFp == key.schemaFp && rec.key.layoutFp == key.layoutFp && rec.key.environment == key.environment &&
                            rec.key.producer == key.producer) {
                            candidate = &rec;
                            if (IndexSelectionContains(rec, selection)) {
                                break;
                            }
                        }
                    }
                    if (candidate == nullptr) {
                        return false;
                    }
                    ShaderBlobStore     store(root, nullptr);
                    ShaderCompileResult loaded;
                    if (!store.LoadArtifact(*candidate, loaded)) {
                        return false;
                    }
                    bindings = std::move(loaded.variantBindings);
                    if (root == mOffline) {
                        cacheService.StoreMetaMemory(*root, metaKey, bindings, staticDeps);
                    }
                    return true;
                };
                if (recoverBindingsFromRoot(mOffline) || recoverBindingsFromRoot(mLocal)) {
                    haveBindings = true;
                }
            }
        }

        ShaderCacheKey projectedKey = key;
        if (haveBindings) {
            const auto status = probeWithBindings(bindings, projectedKey);
            if (status != ShaderResolveStatus::Compile) {
                return status;
            }
        } else {
            ShaderCompileDesc inspection;
            inspection.source      = source;
            inspection.sourcePath  = request.relativePath;
            inspection.entry       = request.entry;
            inspection.stage       = request.stage;
            inspection.target      = environment.target;
            inspection.environment = environment;
            inspection.schema      = schema;
            inspection.variant     = request.variant;
            inspection.fileSystem  = snapshot.get();
            cacheService.RecordInspectCall();
            if (!compiler->InspectVariants(inspection, bindings, validation)) {
                return fail(validation);
            }
            if (metaCacheRoot != nullptr) {
                cacheService.StoreMetaMemory(*metaCacheRoot, metaKey, bindings, staticDeps);
            } else if (cacheService.IsMemoryOnlyCacheEnabled()) {
                cacheService.StoreMetaMemoryDefault(metaKey, bindings, staticDeps);
            }
            const auto status = probeWithBindings(bindings, projectedKey);
            if (status != ShaderResolveStatus::Compile) {
                return status;
            }
        }

        ShaderCompileTask task;
        task.key             = std::move(projectedKey);
        task.source          = std::move(source);
        task.entry           = request.entry;
        task.stage           = request.stage;
        task.target          = static_cast<ShaderTarget>(request.target);
        task.schema          = *schema;
        task.variantBindings = std::move(bindings);
        task.fileSystem      = std::move(snapshot);
        task.relativePath    = request.relativePath;
        task.deps            = request.depends;
        task.staticDepHashes = std::move(staticDeps);
        task.schemaFp        = schemaFp;
        task.sourceHash      = sourceHash;
        // The compiler receives effective macro values; runtime specialization is applied by the pipeline.
        ShaderVariant compileVariant;
        for (const auto &entry : selection) {
            compileVariant.entries.push_back({Name(entry.name.c_str()), entry.value, entry.type});
        }
        task.variant = std::move(compileVariant);
        outTask      = std::move(task);
        return ShaderResolveStatus::Compile;
    }
    static bool CommitArtifact(sky::IFileSystem                 *local,
                               ShaderCacheWriter                *writer,
                               const ShaderLocalCache           *localCache,
                               const ShaderCompileTask          &task,
                               const ShaderCompileResult        &result,
                               std::string                      *error)
    {
        const auto mergedDeps = MergeDepHashes(task.staticDepHashes, result.depHashes);
        auto      &service    = ShaderCacheService::Get();
        service.RecordCompile();

        if (localCache != nullptr) {
            if (!localCache->StoreArtifact(task.key, result, mergedDeps, error)) {
                return false;
            }
            if (auto *ddcRoot = localCache->GetRoot()) {
                service.StoreMemory(*ddcRoot, task.key, result, mergedDeps);
                if (!result.variantBindings.empty()) {
                    const ShaderLocalMetaKey metaKey{task.key.sourcePath, task.key.sourceEntry, static_cast<ShaderStageFlagBit>(task.key.stage),
                                                     task.key.sourceHash, task.key.schemaFp,    task.key.environment,
                                                     task.key.producer};
                    service.StoreMetaMemory(*ddcRoot, metaKey, result.variantBindings, mergedDeps);
                }
            }
        } else if (service.IsMemoryOnlyCacheEnabled()) {
            service.StoreMemoryDefault(task.key, result, mergedDeps);
            if (!result.variantBindings.empty()) {
                const ShaderLocalMetaKey metaKey{task.key.sourcePath, task.key.sourceEntry, static_cast<ShaderStageFlagBit>(task.key.stage),
                                                 task.key.sourceHash, task.key.schemaFp,    task.key.environment,
                                                 task.key.producer};
                service.StoreMetaMemoryDefault(metaKey, result.variantBindings, mergedDeps);
            }
        }

        if (writer != nullptr) {
            ShaderCacheWriter::Pending pending;
            pending.key          = task.key;
            pending.result       = result;
            pending.schema       = task.schema;
            pending.schemaFp     = task.schemaFp;
            pending.sourceHash   = task.sourceHash;
            pending.relativePath = task.relativePath;
            pending.deps         = task.deps;
            return writer->Submit(std::move(pending), error);
        }
        if (local == nullptr) {
            return true;
        }
        ShaderBlobStore store(local, local);
        if (!store.Store(task.key, result)) {
            if (error != nullptr) {
                *error = store.LastError();
            }
            return false;
        }
        return UpsertLocalArtifact(*local, ShaderTargetDirName(task.key.target), task.relativePath, task.schema, task.schemaFp, task.key, result,
                                   task.deps, error);
    }
    bool ShaderResolver::CommitCompile(const ShaderCompileTask &task, const ShaderCompileResult &result, std::string *error)
    {
        if (mMode == ShaderResolveMode::PRODUCTS) {
            if (error != nullptr) {
                *error = "PRODUCTS shader resolver cannot publish compiles";
            }
            return false;
        }
        return CommitArtifact(mLocal, mWriter, mLocalCache.get(), task, result, error);
    }
    bool ShaderResolver::ResolveShader(const Request &request, ShaderCompileResult &out, std::string *error)
    {
        ShaderCompileTask task;
        const auto        status = PrepareShader(request, out, task, error);
        if (status != ShaderResolveStatus::Compile) {
            return status == ShaderResolveStatus::Ready;
        }
        const auto          owner    = mCompiler ? mCompiler : ShaderCompilerFactory::Get().Acquire(true);
        auto               *compiler = owner ? owner->compiler.get() : nullptr;
        ShaderCompileResult result;
        if (compiler == nullptr || !task.Run(*compiler, result, error) || !CommitCompile(task, result, error)) {
            return false;
        }
        out = std::move(result);
        return true;
    }
    ShaderResolveStatus
    ShaderResolver::ResolveShaderAsync(const Request &request, ShaderCompileResult &outResult, ShaderCompileFuture &outFuture, std::string *error)
    {
        outFuture                  = {};
        const auto        compiler = mCompiler ? mCompiler : ShaderCompilerFactory::Get().Acquire();
        ShaderCompileTask task;
        const auto        status = PrepareShader(request, outResult, task, error);
        if (status != ShaderResolveStatus::Compile) {
            return status;
        }
        if (!compiler || ((mLocal || mWriter) && (!mAsyncCache || mAsyncCache->root.Get() != mLocal || mAsyncCache->writer.get() != mWriter))) {
            if (error)
                *error = "Async shader compilation requires compiler and cache lifetime owners";
            return ShaderResolveStatus::Failed;
        }
        if (compiler->compiler->GetProducerIdentity(task.target) != task.key.producer) {
            if (error)
                *error = "Shader compiler registration changed while preparing an async task";
            return ShaderResolveStatus::Failed;
        }
        auto owners = mAsyncCache;
        if (!owners && mLocalCache) {
            owners = std::make_shared<AsyncCacheOwners>(AsyncCacheOwners{{}, {}, mLocalCache});
        }
        auto state      = std::make_shared<ShaderCompileFuture::State>();
        state->task     = std::move(task);
        state->compiler = compiler;
        state->commit   = [owners](const ShaderCompileTask &task, const ShaderCompileResult &result, std::string *error) {
            return CommitArtifact(owners ? owners->root.Get() : nullptr, owners ? owners->writer.get() : nullptr,
                                  owners ? owners->localCache.get() : nullptr, task, result, error);
        };
        outFuture.mState = std::move(state);
        return ShaderResolveStatus::Compile;
    }
} // namespace sky::aurora
