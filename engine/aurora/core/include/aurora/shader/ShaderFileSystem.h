#pragma once

#include <aurora/rhi/Core.h>
#include <aurora/rhi/ShaderArtifact.h>
#include <aurora/shader/ShaderSourceBundle.h>
#include <core/file/MultiFileSystem.h>

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace sky::aurora {

    class ShaderLocalCache;

    uint64_t HashShaderContent(std::string_view content);

    class ShaderFileSystem : public sky::MultiFileSystem {
    public:
        // Register/snapshot on the owner thread; workers only read their independent snapshots.
        ShaderFileSystem() = default;
        ~ShaderFileSystem() override;

        ShaderFileSystem(const ShaderFileSystem &)            = delete;
        ShaderFileSystem &operator=(const ShaderFileSystem &) = delete;

        // Convenience: mount an on-disk search directory.
        void AddSearchPath(std::string directory);

        // Unowned legacy inputs cannot replace registered bundle paths.
        bool AddVirtualFile(std::string path, std::string content);

        // Registration is transactional; registered bundles cannot be overwritten by legacy virtual files.
        bool                              AddBundles(std::span<const ShaderSourceBundle> incoming, std::string *error = nullptr);
        bool                              RemoveBundle(const std::string &owner, std::string *error = nullptr);
        bool                              LoadBundles(sky::IFileSystem &root, const std::string &owner, std::string *error = nullptr);
        std::shared_ptr<ShaderFileSystem> Snapshot(const std::string &rootPath) const;
        // Captures both stage roots and loose include closures before a graphics program is compiled on a worker.
        std::shared_ptr<ShaderFileSystem> SnapshotProgram(std::span<const std::string> stagePaths);
        uint64_t                          BundleFingerprint() const;
        std::vector<std::string>          IncludeRoots() const;
        bool                              IsBundlePath(const std::string &path) const;

        // Read an exact canonical path; bundle contents precede unowned loose sources.
        bool ReadFile(const std::string &path, std::string &content);
        bool ReadFileWithHash(const std::string &path, std::string &content, uint64_t &outHash);
        bool FileHash(const std::string &path, uint64_t &outHash);

    private:
        struct IndexedBundleFile {
            std::shared_ptr<const ShaderSourceBundle> bundle;
            size_t                                    fileIndex   = 0;
            uint64_t                                  contentHash = 0;
        };

        void RebuildBundleIndex();
        bool Resolve(const std::string &path, std::string *content, uint64_t *hash);

        std::unordered_map<std::string, std::string>                               mFiles;
        std::unordered_map<std::string, std::shared_ptr<const ShaderSourceBundle>> bundles;
        std::unordered_map<std::string, IndexedBundleFile>                         mBundleFileIndex;
    };

    enum class ShaderResourceMode : uint8_t { DEVELOPMENT, PRODUCTS, END };

    struct ShaderResources {
        ShaderResourceMode                mode = ShaderResourceMode::DEVELOPMENT;
        std::shared_ptr<ShaderFileSystem> sources;
        FileSystemPtr                     products;
        std::shared_ptr<ShaderLocalCache> localCache;

        bool IsReady() const noexcept
        {
            return (mode == ShaderResourceMode::DEVELOPMENT && sources != nullptr) ||
                   (mode == ShaderResourceMode::PRODUCTS && products.Get() != nullptr);
        }

        bool HasSameProviders(const ShaderResources &other) const noexcept
        {
            return mode == other.mode && sources == other.sources && products.Get() == other.products.Get();
        }
    };

    bool LoadShaderProductEnvironment(IFileSystem &products, ShaderTarget target, ShaderTargetEnvironment &out, std::string &error);

    // Select one provider explicitly; opening a child filesystem does not prove its contents exist.
    std::variant<std::string, ShaderResources>
    LoadShaderResources(IFileSystem &bundle, API backend, ShaderResourceMode mode, std::shared_ptr<ShaderLocalCache> localCache = {});

} // namespace sky::aurora
