//
// Builds the runtime bundle filesystem: loose native directory or `.pkg` volumes.
//

#include <framework/platform/BundleFileSystem.h>

#include <core/logger/Logger.h>

#include <rapidjson/document.h>

#include <string>
#include <string_view>
#include <vector>

static const char *TAG = "BundleFileSystem";

namespace sky {

    namespace {

        constexpr const char *GROUP_MANIFESTS[] = {"resource.meta", "shader.meta"};

        bool IsPlainFileName(std::string_view name)
        {
            return !name.empty() && name != "." && name != ".." &&
                   name.find_first_of("/\\:") == std::string_view::npos &&
                   name.find('\0') == std::string_view::npos;
        }

        bool ParseHexU64(std::string_view hex, uint64_t &out)
        {
            if (hex.size() != 16u) {
                return false;
            }
            uint64_t value = 0;
            for (const char ch : hex) {
                uint64_t digit = 0;
                if (ch >= '0' && ch <= '9') {
                    digit = static_cast<uint64_t>(ch - '0');
                } else if (ch >= 'a' && ch <= 'f') {
                    digit = static_cast<uint64_t>(ch - 'a' + 10);
                } else {
                    return false;
                }
                value = (value << 4) | digit;
            }
            out = value;
            return true;
        }

        // Parses one optional group manifest into `groups`; missing manifest is a no-op.
        bool ParseGroupManifest(const FileSystemPtr &base, const char *metaPath, std::vector<PackageGroupSpec> &groups)
        {
            if (!base->FileExist(FilePath(metaPath))) {
                return true;
            }
            const auto metaFile = base->OpenFile(FilePath(metaPath));
            std::string text;
            if (metaFile == nullptr || !metaFile->ReadString(text)) {
                LOG_E(TAG, "cannot read %s", metaPath);
                return false;
            }

            rapidjson::Document document;
            document.Parse(text.c_str(), text.size());
            if (document.HasParseError() || !document.IsObject() || !document.HasMember("formatVersion") ||
                !document["formatVersion"].IsUint() || document["formatVersion"].GetUint() != PackageFileSystem::FORMAT_VERSION ||
                !document.HasMember("packageId") || !document["packageId"].IsString() ||
                !document.HasMember("volumeCount") || !document["volumeCount"].IsUint() ||
                !document.HasMember("volumes") || !document["volumes"].IsArray()) {
                LOG_E(TAG, "invalid %s", metaPath);
                return false;
            }

            PackageGroupSpec group;
            group.name           = metaPath;
            group.checkPackageId = true;
            const std::string_view idStr(document["packageId"].GetString(), document["packageId"].GetStringLength());
            if (!ParseHexU64(idStr, group.expectedPackageId)) {
                LOG_E(TAG, "invalid packageId in %s", metaPath);
                return false;
            }

            const auto     volumesValue  = document["volumes"].GetArray();
            const uint32_t expectedCount = document["volumeCount"].GetUint();
            if (expectedCount == 0 || expectedCount > PackageFileSystem::MAX_VOLUMES || volumesValue.Size() != expectedCount) {
                LOG_E(TAG, "%s volumeCount mismatch", metaPath);
                return false;
            }

            group.volumes.reserve(volumesValue.Size());
            for (const auto &value : volumesValue) {
                if (!value.IsObject() || !value.HasMember("file") || !value["file"].IsString() ||
                    !value.HasMember("size") || !value["size"].IsUint64()) {
                    LOG_E(TAG, "invalid volume entry in %s", metaPath);
                    return false;
                }
                const std::string_view fileName(value["file"].GetString(), value["file"].GetStringLength());
                const uint64_t         expectedSize = value["size"].GetUint64();
                if (!IsPlainFileName(fileName) || expectedSize == 0) {
                    LOG_E(TAG, "invalid volume filename or size in %s", metaPath);
                    return false;
                }
                group.volumes.push_back({std::string(fileName), expectedSize});
            }

            groups.push_back(std::move(group));
            return true;
        }

    } // namespace

    FileSystemPtr CreateBundleFileSystem(const FileSystemPtr &base)
    {
        if (base == nullptr) {
            return nullptr;
        }

        std::vector<PackageGroupSpec> groups;
        for (const char *manifest : GROUP_MANIFESTS) {
            if (!ParseGroupManifest(base, manifest, groups)) {
                return nullptr;
            }
        }
        if (groups.empty()) {
            return base;
        }
        return PackageFileSystem::Create(base, groups);
    }

} // namespace sky
