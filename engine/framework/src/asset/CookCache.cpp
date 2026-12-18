//
// Created on 2026/12/14.
//

#include <framework/asset/CookCache.h>

#include <core/hash/Sha256.h>
#include <framework/asset/AssetProduct.h>
#include <framework/asset/ProductCodec.h>
#include <framework/asset/ProductIndex.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <thread>

namespace sky {

    namespace {

        void AppendU32(std::vector<uint8_t> &dst, uint32_t value)
        {
            dst.push_back(static_cast<uint8_t>(value & 0xFFu));
            dst.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
            dst.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
            dst.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
        }

        void AppendLengthPrefixed(std::vector<uint8_t> &dst, std::string_view value)
        {
            AppendU32(dst, static_cast<uint32_t>(value.size()));
            dst.insert(dst.end(), value.begin(), value.end());
        }

        FileOperationStatus AcquireBundleLock(const FileSystemPtr &fs, FileLockPtr &out)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
            uint32_t   sleepMs  = 2;
            for (;;) {
                const auto status = fs->AcquireFileLock(FilePath("product.lock"), out);
                if (status || status.error != FileOperationError::Busy) {
                    return status;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    return status;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
                sleepMs = std::min<uint32_t>(sleepMs * 2u, 25u);
            }
        }

    } // namespace

    CookCache::CookCache(NativeFileSystemPtr workspaceRoot, NativeFileSystemPtr sharedDdcRoot)
        : workspace(std::move(workspaceRoot)), sharedDdc(std::move(sharedDdcRoot))
    {
    }

    void CookCache::SetWorkspaceRoot(NativeFileSystemPtr workspaceRoot)
    {
        std::lock_guard<std::mutex> lock(mutex);
        workspace = std::move(workspaceRoot);
        states.clear();
    }

    void CookCache::SetSharedDdcRoot(NativeFileSystemPtr sharedDdcRoot)
    {
        std::lock_guard<std::mutex> lock(mutex);
        sharedDdc = std::move(sharedDdcRoot);
    }

    NativeFileSystemPtr CookCache::GetSharedDdcRoot() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return sharedDdc;
    }

    std::string CookCache::Sha256Hex(std::span<const uint8_t> bytes)
    {
        static constexpr char kHex[] = "0123456789abcdef";
        const auto            digest = Sha256(bytes);
        std::string           out;
        out.reserve(64);
        for (uint8_t b : digest) {
            out.push_back(kHex[(b >> 4) & 0x0Fu]);
            out.push_back(kHex[b & 0x0Fu]);
        }
        return out;
    }

    std::string CookCache::ComputeCookKey(const CookKeyInput &input)
    {
        std::vector<uint8_t> buf;
        buf.reserve(512);
        AppendLengthPrefixed(buf, "SKY_COOK_V2");
        AppendLengthPrefixed(buf, input.sourceUuid.ToString());
        AppendLengthPrefixed(buf, input.builderId);
        AppendU32(buf, input.builderVersion);
        AppendLengthPrefixed(buf, input.isPlatformDependent ? input.target : std::string_view("<portable>"));

        AppendU32(buf, static_cast<uint32_t>(input.effectiveSettings.size()));
        for (const auto &[k, v] : input.effectiveSettings) {
            AppendLengthPrefixed(buf, k);
            AppendLengthPrefixed(buf, v);
        }

        AppendLengthPrefixed(buf, Sha256Hex(input.sourceBytes));

        auto extra = input.extraInputSha256;
        std::sort(extra.begin(), extra.end());
        AppendU32(buf, static_cast<uint32_t>(extra.size()));
        for (const auto &[path, digest] : extra) {
            AppendLengthPrefixed(buf, path);
            AppendLengthPrefixed(buf, digest);
        }

        std::vector<std::pair<std::string, std::string>> deps;
        deps.reserve(input.directDepCookKeys.size());
        for (const auto &[uuid, key] : input.directDepCookKeys) {
            if (uuid) {
                deps.emplace_back(uuid.ToString(), key);
            }
        }
        std::sort(deps.begin(), deps.end());
        AppendU32(buf, static_cast<uint32_t>(deps.size()));
        for (const auto &[uuidStr, key] : deps) {
            AppendLengthPrefixed(buf, uuidStr);
            AppendLengthPrefixed(buf, key);
        }

        return Sha256Hex(std::span<const uint8_t>(buf.data(), buf.size()));
    }

    std::string CookCache::StateKey(const std::string &target, const std::string &bundle)
    {
        std::string key = target;
        key.push_back('\0');
        key.append(bundle);
        return key;
    }

    std::string CookCache::SanitizeToken(std::string_view token)
    {
        std::string out;
        out.reserve(token.size());
        for (unsigned char c : token) {
            if (std::isalnum(c) || c == '-' || c == '_') {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('_');
            }
        }
        return out.empty() ? std::string("default") : out;
    }

    FilePath CookCache::StateRelPath(const std::string &target, const std::string &bundle)
    {
        std::string key = target;
        key.push_back('\0');
        key.append(bundle);
        const auto disambiguator = Sha256Hex(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(key.data()), key.size())).substr(0, 8);
        return FilePath("cache/cook_state/" + SanitizeToken(target) + "__" + SanitizeToken(bundle) + "_" + disambiguator + ".cookstate");
    }

    FilePath CookCache::ManifestRelPath(std::string_view objectsDir, const std::string &cookKey)
    {
        const std::string prefix = cookKey.size() >= 2 ? cookKey.substr(0, 2) : std::string("00");
        return FilePath(std::string(objectsDir) + "/" + prefix + "/" + cookKey + ".manifest");
    }

    FilePath CookCache::ObjectRelPath(std::string_view objectsDir, const std::string &cookKey, const Uuid &productUuid)
    {
        const std::string prefix = cookKey.size() >= 2 ? cookKey.substr(0, 2) : std::string("00");
        return FilePath(std::string(objectsDir) + "/" + prefix + "/" + cookKey + "_" + productUuid.ToString() + ".bin");
    }

    FilePath CookCache::PortableManifestRelPath(const std::string &cookKey)
    {
        return ManifestRelPath("cache/cook_objects", cookKey);
    }

    FilePath CookCache::PortableObjectRelPath(const std::string &cookKey, const Uuid &productUuid)
    {
        return ObjectRelPath("cache/cook_objects", cookKey, productUuid);
    }

    bool CookCache::VerifyProductFast(const FileSystemPtr &bundleFs, const Uuid &productUuid)
    {
        if (!bundleFs || !productUuid) {
            return false;
        }
        const auto file = bundleFs->OpenFile(ProductFilePath(productUuid));
        if (!file) {
            return false;
        }
        AssetProductInspection inspection{};
        return static_cast<bool>(ProductCodec::ReadPrefixAndHeader(file, productUuid, inspection));
    }

    bool CookCache::SaveTextAtomic(const FileSystemPtr &fs, const FilePath &relPath, std::string_view content)
    {
        if (!fs || fs->IsReadOnly()) {
            return false;
        }
        const auto           tmpPath = FilePath(relPath.GetStr() + "." + Uuid::Create().ToString() + ".tmp");
        const auto           bytes   = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(content.data()), content.size());
        if (const auto written = fs->WriteFileExclusive(tmpPath, bytes); !written) {
            if (written.error != FileOperationError::AlreadyExists && fs->FileExist(tmpPath)) {
                fs->RemoveFile(tmpPath);
            }
            return false;
        }
        if (!fs->ReplaceFileAtomic(tmpPath, relPath)) {
            fs->RemoveFile(tmpPath);
            return false;
        }
        return true;
    }

    bool CookCache::InstallObjectIntoBundle(const NativeFileSystemPtr &workspaceFs,
                                            const FilePath            &srcRelPath,
                                            const FileSystemPtr       &destBundleFs,
                                            const FilePath            &destRelPath)
    {
        if (!workspaceFs || !destBundleFs || destBundleFs->IsReadOnly()) {
            return false;
        }
        const FilePath tmpRel(destRelPath.GetStr() + "." + Uuid::Create().ToString() + ".tmp");

        // Fast path: hardlink into a temporary sibling only when both roots exist on the native filesystem.
        const std::filesystem::path srcFull((workspaceFs->GetPath() / srcRelPath).FullPath().GetStr());
        const std::filesystem::path destRoot(destBundleFs->GetPath().FullPath().GetStr());
        const std::filesystem::path destFull((destBundleFs->GetPath() / destRelPath).FullPath().GetStr());
        const std::filesystem::path tmpFull((destBundleFs->GetPath() / tmpRel).FullPath().GetStr());
        std::error_code             ec;
        if (!srcFull.empty() && !destRoot.empty() && !destFull.empty() && !tmpFull.empty() && std::filesystem::is_directory(destRoot, ec) && !ec) {
            std::error_code eqEc;
            if (std::filesystem::equivalent(srcFull, destFull, eqEc) && !eqEc) {
                return true;
            }
            const auto parent = tmpFull.parent_path();
            if (!parent.empty()) {
                std::filesystem::create_directories(parent, ec);
            }
            if (!ec) {
                std::filesystem::create_hard_link(srcFull, tmpFull, ec);
                if (!ec) {
                    if (destBundleFs->ReplaceFileAtomic(tmpRel, destRelPath)) {
                        // POSIX rename() is a no-op if tmp and dest resolve to the same inode; remove any leftover tmp.
                        if (destBundleFs->FileExist(tmpRel)) {
                            destBundleFs->RemoveFile(tmpRel);
                        }
                        return true;
                    }
                    destBundleFs->RemoveFile(tmpRel);
                }
            }
        }

        // Cross-device or non-native fallback: copy bytes atomically.
        const auto srcFile = workspaceFs->OpenFile(srcRelPath);
        if (!srcFile) {
            return false;
        }
        std::vector<uint8_t> bytes;
        if (!srcFile->ReadBin(bytes) || bytes.empty()) {
            return false;
        }
        if (!destBundleFs->WriteFileExclusive(tmpRel, bytes)) {
            return false;
        }
        if (!destBundleFs->ReplaceFileAtomic(tmpRel, destRelPath)) {
            destBundleFs->RemoveFile(tmpRel);
            return false;
        }
        return true;
    }

    bool CookCache::LoadState(const std::string &target, const std::string &bundle)
    {
        NativeFileSystemPtr fs;
        {
            std::lock_guard<std::mutex> lock(mutex);
            fs = workspace;
        }
        if (!fs) {
            return false;
        }
        const auto file = fs->OpenFile(StateRelPath(target, bundle));
        if (!file) {
            std::lock_guard<std::mutex> lock(mutex);
            states[StateKey(target, bundle)].clear();
            return true;
        }
        std::string content;
        if (!file->ReadString(content)) {
            return false;
        }

        std::unordered_map<Uuid, CookStateEntry> parsed;
        size_t                                   pos = 0;
        while (pos < content.size()) {
            size_t end = content.find('\n', pos);
            if (end == std::string::npos) {
                end = content.size();
            }
            std::string_view line(content.data() + pos, end - pos);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                line.remove_suffix(1);
            }
            pos = end + 1;
            if (line.empty()) {
                continue;
            }
            rapidjson::Document doc;
            doc.Parse(line.data(), line.size());
            if (doc.HasParseError() || !doc.IsObject()) {
                continue;
            }
            if (!doc.HasMember("id") || !doc["id"].IsString() || !doc.HasMember("key") || !doc["key"].IsString()) {
                continue;
            }
            CookStateEntry entry;
            entry.sourceUuid = Uuid::CreateFromString(doc["id"].GetString());
            entry.cookKey    = doc["key"].GetString();
            if (!entry.sourceUuid || entry.cookKey.empty()) {
                continue;
            }
            if (doc.HasMember("products") && doc["products"].IsArray()) {
                for (const auto &v : doc["products"].GetArray()) {
                    if (v.IsString()) {
                        const auto pid = Uuid::CreateFromString(v.GetString());
                        if (pid) {
                            entry.productUuids.push_back(pid);
                        }
                    }
                }
            }
            parsed[entry.sourceUuid] = std::move(entry);
        }

        std::lock_guard<std::mutex> lock(mutex);
        states[StateKey(target, bundle)] = std::move(parsed);
        return true;
    }

    bool CookCache::SaveState(const std::string &target, const std::string &bundle) const
    {
        NativeFileSystemPtr         fs;
        std::vector<CookStateEntry> sorted;
        {
            std::lock_guard<std::mutex> lock(mutex);
            fs = workspace;
            if (!fs) {
                return false;
            }
            const auto it = states.find(StateKey(target, bundle));
            if (it != states.end()) {
                sorted.reserve(it->second.size());
                for (const auto &[id, entry] : it->second) {
                    sorted.push_back(entry);
                }
            }
        }
        std::sort(sorted.begin(), sorted.end(), [](const CookStateEntry &a, const CookStateEntry &b) {
            return a.sourceUuid.ToString() < b.sourceUuid.ToString();
        });

        std::string out;
        for (const auto &entry : sorted) {
            rapidjson::StringBuffer                    sb;
            rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
            writer.StartObject();
            writer.Key("id");
            const auto idStr = entry.sourceUuid.ToString();
            writer.String(idStr.c_str(), static_cast<rapidjson::SizeType>(idStr.size()));
            writer.Key("key");
            writer.String(entry.cookKey.c_str(), static_cast<rapidjson::SizeType>(entry.cookKey.size()));
            writer.Key("products");
            writer.StartArray();
            for (const auto &pid : entry.productUuids) {
                const auto pStr = pid.ToString();
                writer.String(pStr.c_str(), static_cast<rapidjson::SizeType>(pStr.size()));
            }
            writer.EndArray();
            writer.EndObject();
            out.append(sb.GetString(), sb.GetSize());
            out.push_back('\n');
        }

        return SaveTextAtomic(fs, StateRelPath(target, bundle), out);
    }

    bool CookCache::GetEntry(const std::string &target, const std::string &bundle, const Uuid &sourceUuid, CookStateEntry &out) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  stateIt = states.find(StateKey(target, bundle));
        if (stateIt == states.end()) {
            return false;
        }
        const auto entryIt = stateIt->second.find(sourceUuid);
        if (entryIt == stateIt->second.end()) {
            return false;
        }
        out = entryIt->second;
        return true;
    }

    void CookCache::PutEntry(const std::string &target, const std::string &bundle, CookStateEntry entry)
    {
        if (!entry.sourceUuid) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        states[StateKey(target, bundle)][entry.sourceUuid] = std::move(entry);
    }

    void CookCache::RemoveEntry(const std::string &target, const std::string &bundle, const Uuid &sourceUuid)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  stateIt = states.find(StateKey(target, bundle));
        if (stateIt != states.end()) {
            stateIt->second.erase(sourceUuid);
        }
    }

    bool CookCache::CanSkip(const std::string   &target,
                            const std::string   &bundle,
                            const Uuid          &sourceUuid,
                            const std::string   &cookKey,
                            const FileSystemPtr &destBundleFs) const
    {
        if (!sourceUuid || cookKey.empty() || !destBundleFs) {
            return false;
        }
        CookStateEntry entry;
        if (!GetEntry(target, bundle, sourceUuid, entry)) {
            return false;
        }
        if (entry.cookKey != cookKey || entry.productUuids.empty()) {
            return false;
        }
        for (const auto &pid : entry.productUuids) {
            if (!VerifyProductFast(destBundleFs, pid)) {
                return false;
            }
        }
        return true;
    }

    bool CookCache::StoreObjectsInRoot(const NativeFileSystemPtr &rootFs,
                                       std::string_view           objectsDir,
                                       const std::string         &cookKey,
                                       const std::vector<Uuid>   &sortedProducts,
                                       const FileSystemPtr       &sourceBundleFs)
    {
        if (!rootFs || rootFs->IsReadOnly() || !sourceBundleFs || cookKey.size() < 2 || sortedProducts.empty()) {
            return false;
        }
        for (const auto &pid : sortedProducts) {
            if (!pid) {
                return false;
            }
            const auto objRel        = ObjectRelPath(objectsDir, cookKey, pid);
            bool       validExisting = false;
            if (const auto existingFile = rootFs->OpenFile(objRel)) {
                AssetProductInspection inspection{};
                validExisting = static_cast<bool>(ProductCodec::ReadPrefixAndHeader(existingFile, pid, inspection));
            }
            if (!validExisting) {
                const auto srcFile = sourceBundleFs->OpenFile(ProductFilePath(pid));
                if (!srcFile) {
                    return false;
                }
                std::vector<uint8_t> bytes;
                if (!srcFile->ReadBin(bytes) || bytes.empty()) {
                    return false;
                }
                const auto tmpRel = FilePath(objRel.GetStr() + "." + Uuid::Create().ToString() + ".tmp");
                if (const auto written = rootFs->WriteFileExclusive(tmpRel, bytes); !written) {
                    if (written.error != FileOperationError::AlreadyExists && rootFs->FileExist(tmpRel)) {
                        rootFs->RemoveFile(tmpRel);
                    }
                    return false;
                }
                if (!rootFs->ReplaceFileAtomic(tmpRel, objRel)) {
                    rootFs->RemoveFile(tmpRel);
                    return false;
                }
            }
        }

        rapidjson::StringBuffer                    sb;
        rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
        writer.StartObject();
        writer.Key("products");
        writer.StartArray();
        for (const auto &pid : sortedProducts) {
            const auto s = pid.ToString();
            writer.String(s.c_str(), static_cast<rapidjson::SizeType>(s.size()));
        }
        writer.EndArray();
        writer.EndObject();
        return SaveTextAtomic(rootFs, ManifestRelPath(objectsDir, cookKey), std::string_view(sb.GetString(), sb.GetSize()));
    }

    bool CookCache::TryReuseObjectsFromRoot(const NativeFileSystemPtr                 &rootFs,
                                            std::string_view                           objectsDir,
                                            const std::string                         &cookKey,
                                            const FileSystemPtr                       &destBundleFs,
                                            std::vector<Uuid>                         &outProductUuids,
                                            std::string_view                           logicalPath,
                                            const Uuid                                &primaryUuid,
                                            std::vector<std::pair<std::string, Uuid>> *deferredIndexBatch)
    {
        outProductUuids.clear();
        if (!rootFs || !destBundleFs || destBundleFs->IsReadOnly() || cookKey.size() < 2) {
            return false;
        }
        const auto manifestRel  = ManifestRelPath(objectsDir, cookKey);
        const auto manifestFile = rootFs->OpenFile(manifestRel);
        if (!manifestFile) {
            return false;
        }
        std::string manifestText;
        if (!manifestFile->ReadString(manifestText)) {
            return false;
        }
        rapidjson::Document doc;
        doc.Parse(manifestText.c_str(), manifestText.size());
        if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("products") || !doc["products"].IsArray()) {
            return false;
        }

        std::vector<Uuid> products;
        for (const auto &v : doc["products"].GetArray()) {
            if (!v.IsString()) {
                return false;
            }
            const auto pid = Uuid::CreateFromString(v.GetString());
            if (!pid) {
                return false;
            }
            products.push_back(pid);
        }
        if (products.empty()) {
            return false;
        }

        FileLockPtr lock;
        if (!AcquireBundleLock(destBundleFs, lock)) {
            return false;
        }
        for (const auto &pid : products) {
            const auto objRel  = ObjectRelPath(objectsDir, cookKey, pid);
            const auto destRel = ProductFilePath(pid);
            if (!rootFs->FileExist(objRel)) {
                return false;
            }
            if (!InstallObjectIntoBundle(rootFs, objRel, destBundleFs, destRel) || !VerifyProductFast(destBundleFs, pid)) {
                return false;
            }
        }

        if (!logicalPath.empty() && primaryUuid) {
            std::string canonical;
            if (NormalizeLogicalPath(logicalPath, canonical)) {
                if (deferredIndexBatch != nullptr) {
                    deferredIndexBatch->emplace_back(std::move(canonical), primaryUuid);
                } else {
                    ProductIndex index;
                    bool         existed = false;
                    if (!ProductIndex::Load(destBundleFs, index, &existed) && existed) {
                        return false;
                    }
                    index.Upsert(canonical, primaryUuid);
                    if (!ProductIndex::SaveAtomic(destBundleFs, index)) {
                        return false;
                    }
                }
            }
        }

        // Best-effort touch manifest mtime to keep hot DDC entries fresh under LRU pruning.
        std::error_code             ec;
        const std::filesystem::path manifestFull((rootFs->GetPath() / manifestRel).FullPath().GetStr());
        if (!manifestFull.empty()) {
            std::filesystem::last_write_time(manifestFull, std::filesystem::file_time_type::clock::now(), ec);
        }

        outProductUuids = std::move(products);
        return true;
    }

    bool CookCache::StoreObjects(const std::string &cookKey, const std::vector<Uuid> &productUuids, const FileSystemPtr &sourceBundleFs) const
    {
        NativeFileSystemPtr localFs;
        NativeFileSystemPtr sharedFs;
        {
            std::lock_guard<std::mutex> lock(mutex);
            localFs  = workspace;
            sharedFs = sharedDdc;
        }
        if (!sourceBundleFs || cookKey.size() < 2 || productUuids.empty()) {
            return false;
        }

        std::vector<Uuid> sorted = productUuids;
        std::sort(sorted.begin(), sorted.end(), [](const Uuid &a, const Uuid &b) { return a.ToString() < b.ToString(); });
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

        const bool localOk = localFs ? StoreObjectsInRoot(localFs, "cache/cook_objects", cookKey, sorted, sourceBundleFs) : false;
        bool       sharedOk = false;
        if (sharedFs) {
            // Write-back to shared DDC is best-effort so read-only shared mirrors do not fail local cooks.
            sharedOk = StoreObjectsInRoot(sharedFs, "cook_objects", cookKey, sorted, sourceBundleFs);
        }
        return localFs ? localOk : sharedOk;
    }

    bool CookCache::TryReuseObjects(const std::string                         &cookKey,
                                    const FileSystemPtr                       &destBundleFs,
                                    std::vector<Uuid>                         &outProductUuids,
                                    std::string_view                           logicalPath,
                                    const Uuid                                &primaryUuid,
                                    CookCacheHitTier                          *outHitTier,
                                    std::vector<std::pair<std::string, Uuid>> *deferredIndexBatch) const
    {
        if (outHitTier) {
            *outHitTier = CookCacheHitTier::NONE;
        }
        NativeFileSystemPtr localFs;
        NativeFileSystemPtr sharedFs;
        {
            std::lock_guard<std::mutex> lock(mutex);
            localFs  = workspace;
            sharedFs = sharedDdc;
        }
        if (localFs && TryReuseObjectsFromRoot(localFs, "cache/cook_objects", cookKey, destBundleFs, outProductUuids, logicalPath, primaryUuid,
                                               deferredIndexBatch)) {
            if (outHitTier) {
                *outHitTier = CookCacheHitTier::LOCAL;
            }
            return true;
        }
        if (sharedFs && TryReuseObjectsFromRoot(sharedFs, "cook_objects", cookKey, destBundleFs, outProductUuids, logicalPath, primaryUuid,
                                                deferredIndexBatch)) {
            if (outHitTier) {
                *outHitTier = CookCacheHitTier::SHARED;
            }
            // Read-through populate local cache so subsequent incremental builds hit local disk directly.
            if (localFs) {
                StoreObjectsInRoot(localFs, "cache/cook_objects", cookKey, outProductUuids, destBundleFs);
            }
            return true;
        }
        return false;
    }

    bool CookCache::StorePortableObjects(const std::string &cookKey, const std::vector<Uuid> &productUuids, const FileSystemPtr &sourceBundleFs) const
    {
        return StoreObjects(cookKey, productUuids, sourceBundleFs);
    }

    bool CookCache::TryReusePortableObjects(const std::string   &cookKey,
                                            const FileSystemPtr &destBundleFs,
                                            std::vector<Uuid>   &outProductUuids,
                                            std::string_view     logicalPath,
                                            const Uuid          &primaryUuid) const
    {
        return TryReuseObjects(cookKey, destBundleFs, outProductUuids, logicalPath, primaryUuid);
    }

    bool CookCache::CommitIndexBatch(const FileSystemPtr &destBundleFs, std::span<const std::pair<std::string, Uuid>> entries)
    {
        if (!destBundleFs || destBundleFs->IsReadOnly()) {
            return false;
        }
        if (entries.empty()) {
            return true;
        }
        FileLockPtr lock;
        if (!AcquireBundleLock(destBundleFs, lock)) {
            return false;
        }
        ProductIndex index;
        bool         existed = false;
        if (!ProductIndex::Load(destBundleFs, index, &existed) && existed) {
            return false;
        }
        for (const auto &[canonicalPath, uuid] : entries) {
            if (!canonicalPath.empty() && uuid) {
                index.Upsert(canonicalPath, uuid);
            }
        }
        return static_cast<bool>(ProductIndex::SaveAtomic(destBundleFs, index));
    }

    CachePruneReport CookCache::PruneLocalCacheLru(uint64_t maxBytes) const
    {
        NativeFileSystemPtr localFs;
        {
            std::lock_guard<std::mutex> lock(mutex);
            localFs = workspace;
        }
        return PruneObjectStoreLru(localFs, FilePath("cache/cook_objects"), maxBytes);
    }

    CachePruneReport CookCache::PruneObjectStoreLru(const NativeFileSystemPtr &rootFs, const FilePath &objectsDirRel, uint64_t maxBytes)
    {
        CachePruneReport report;
        if (!rootFs || rootFs->IsReadOnly()) {
            report.succeeded = false;
            return report;
        }
        const std::filesystem::path objectsRoot((rootFs->GetPath() / objectsDirRel).FullPath().GetStr());
        std::error_code             ec;
        if (objectsRoot.empty() || !std::filesystem::exists(objectsRoot, ec) || ec) {
            return report;
        }

        struct DdcEntry {
            std::filesystem::path                  manifestPath;
            std::vector<std::filesystem::path>     files;
            uint64_t                               bytes = 0;
            std::filesystem::file_time_type        mtime{};
        };

        std::vector<DdcEntry> entries;
        uint64_t              totalBytes = 0;
        for (std::filesystem::recursive_directory_iterator it(objectsRoot, ec), end; it != end && !ec; it.increment(ec)) {
            std::error_code entryEc;
            if (!it->is_regular_file(entryEc) || entryEc) {
                continue;
            }
            const auto &p = it->path();
            if (p.extension() != ".manifest") {
                continue;
            }
            DdcEntry entry;
            entry.manifestPath = p;
            entry.mtime        = std::filesystem::last_write_time(p, entryEc);
            if (entryEc) {
                report.succeeded = false;
                continue;
            }
            const uint64_t mSize = std::filesystem::file_size(p, entryEc);
            if (!entryEc) {
                entry.bytes += mSize;
            }
            entry.files.push_back(p);

            const auto relManifest = std::filesystem::relative(p, rootFs->GetPath().FullPath().GetStr(), entryEc);
            if (!entryEc) {
                if (const auto mf = rootFs->OpenFile(FilePath(relManifest.generic_string()))) {
                    std::string text;
                    if (mf->ReadString(text)) {
                        rapidjson::Document doc;
                        doc.Parse(text.c_str(), text.size());
                        if (!doc.HasParseError() && doc.IsObject() && doc.HasMember("products") && doc["products"].IsArray()) {
                            const std::string cookKey = p.stem().string();
                            const auto        dir     = p.parent_path();
                            for (const auto &v : doc["products"].GetArray()) {
                                if (!v.IsString()) {
                                    continue;
                                }
                                const auto binPath = dir / (cookKey + "_" + std::string(v.GetString()) + ".bin");
                                if (std::filesystem::exists(binPath, entryEc) && !entryEc) {
                                    const uint64_t bSize = std::filesystem::file_size(binPath, entryEc);
                                    if (!entryEc) {
                                        entry.bytes += bSize;
                                    }
                                    entry.files.push_back(binPath);
                                }
                            }
                        }
                    }
                }
            }
            totalBytes += entry.bytes;
            entries.push_back(std::move(entry));
        }
        if (ec) {
            report.succeeded = false;
            return report;
        }

        report.remainingBytes = totalBytes;
        if (maxBytes == 0 || totalBytes <= maxBytes) {
            return report;
        }

        // Oldest last-write-time first (LRU).
        std::sort(entries.begin(), entries.end(), [](const DdcEntry &a, const DdcEntry &b) {
            if (a.mtime != b.mtime) {
                return a.mtime < b.mtime;
            }
            return a.manifestPath.generic_string() < b.manifestPath.generic_string();
        });

        for (const auto &entry : entries) {
            if (report.remainingBytes <= maxBytes) {
                break;
            }
            bool entryRemoved = true;
            for (const auto &f : entry.files) {
                std::error_code rmEc;
                if (!std::filesystem::remove(f, rmEc) && rmEc) {
                    entryRemoved     = false;
                    report.succeeded = false;
                }
            }
            if (entryRemoved) {
                ++report.removedEntries;
                report.reclaimedBytes += entry.bytes;
                report.remainingBytes = (report.remainingBytes >= entry.bytes) ? (report.remainingBytes - entry.bytes) : 0;
            }
        }
        return report;
    }

    OrphanReclaimReport CookCache::ReclaimOrphanProducts(const FileSystemPtr &destBundleFs, const std::unordered_set<Uuid> &activeProductUuids)
    {
        OrphanReclaimReport report;
        if (!destBundleFs || destBundleFs->IsReadOnly()) {
            report.succeeded = false;
            return report;
        }

        FileLockPtr lock;
        if (!AcquireBundleLock(destBundleFs, lock)) {
            report.succeeded = false;
            return report;
        }

        const std::filesystem::path rootPath(destBundleFs->GetPath().FullPath().GetStr());
        if (!rootPath.empty()) {
            std::error_code ec;
            if (std::filesystem::exists(rootPath, ec) && !ec) {
                std::vector<FilePath> orphans;
                for (std::filesystem::recursive_directory_iterator it(rootPath, ec), end; it != end && !ec; it.increment(ec)) {
                    std::error_code entryEc;
                    const bool      isReg = it->is_regular_file(entryEc);
                    if (entryEc) {
                        report.succeeded = false;
                        continue;
                    }
                    if (!isReg) {
                        continue;
                    }
                    const auto &p = it->path();
                    if (p.extension() != ".bin") {
                        continue;
                    }
                    const auto stem = p.stem().string();
                    const auto id   = Uuid::CreateFromString(stem);
                    if (!id) {
                        continue;
                    }
                    if (!activeProductUuids.contains(id)) {
                        const auto rel = std::filesystem::relative(p, rootPath, entryEc);
                        if (entryEc) {
                            report.succeeded = false;
                        } else {
                            orphans.emplace_back(rel.generic_string());
                        }
                    }
                }
                if (ec) {
                    report.succeeded = false;
                }
                for (const auto &rel : orphans) {
                    if (destBundleFs->RemoveFile(rel)) {
                        ++report.removedProductFiles;
                    } else {
                        report.succeeded = false;
                    }
                }
            }
        }

        ProductIndex index;
        bool         existed = false;
        const bool   loaded  = ProductIndex::Load(destBundleFs, index, &existed);
        if (!loaded && existed) {
            report.succeeded = false;
        } else if (loaded && existed) {
            const auto                      records = index.ToRecords();
            std::vector<ProductIndexRecord> kept;
            kept.reserve(records.size());
            for (const auto &rec : records) {
                if (activeProductUuids.contains(rec.uuid)) {
                    kept.push_back(rec);
                } else {
                    ++report.removedIndexEntries;
                }
            }
            if (report.removedIndexEntries > 0) {
                const auto rebuilt = ProductIndex::FromRecords(kept);
                if (!ProductIndex::SaveAtomic(destBundleFs, rebuilt)) {
                    report.succeeded = false;
                }
            }
        }

        return report;
    }

} // namespace sky
