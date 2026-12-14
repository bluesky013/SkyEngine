#pragma once

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sky {
    inline constexpr uint32_t ASSET_PRODUCT_MAGIC                  = 0x44525053;
    inline constexpr uint32_t ASSET_PRODUCT_VERSION                = 2;
    inline constexpr uint64_t ASSET_PRODUCT_HEADER_BYTES           = 64;
    inline constexpr uint32_t ASSET_PRODUCT_FLAG_HEADER_COMPRESSED = 1u << 0;

    enum class ProductError : uint32_t {
        None = 0,
        NotFound,
        InvalidData,
        Unsupported,
        IOError,
        Busy,
        OwnerConflict,
        Stale,
        END,
    };

    enum class AssetCommitState : uint32_t {
        NotCommitted = 0,
        Committed,
        CommittedNeedsRepair,
        RollbackFailed,
        END,
    };

    struct AssetProductInspection {
        std::string       type;
        std::vector<Uuid> dependencies;
        IStreamArchivePtr payload;
        uint32_t          formatVersion = 0;
        uint64_t          checksum      = 0;
        uint64_t          bulkChecksum  = 0;
        uint64_t          bulkSize      = 0;
        uint64_t          bulkOffset    = 0;
    };

    struct AssetRecoveryIssue {
        std::string         stage;
        FilePath            path;
        FileOperationStatus status;
    };

    std::string
    DescribeAssetOperation(std::string_view message, AssetCommitState state, std::string_view stage, std::span<const AssetRecoveryIssue> recovery);

    struct ProductStatus {
        ProductError                    error = ProductError::None;
        std::string                     message;
        AssetCommitState                state = AssetCommitState::NotCommitted;
        std::string                     stage;
        std::vector<AssetRecoveryIssue> recovery;
        std::string                     Describe() const
        {
            return DescribeAssetOperation(message, state, stage, recovery);
        }
        explicit operator bool() const
        {
            return error == ProductError::None;
        }
    };

    struct AssetProductReference {
        Uuid        uuid;
        std::string type;
    };

    class AssetPublicationScope {
    public:
        virtual ~AssetPublicationScope() = default;
    };

    class AssetPublicationGuard {
    public:
        virtual ~AssetPublicationGuard()                                                 = default;
        virtual ProductStatus Acquire(std::unique_ptr<AssetPublicationScope> &out) const = 0;
        // The source transaction already owns this directory lock; validation must not acquire it again.
        virtual ProductStatus CheckSource(const Uuid &, const FileSystemPtr &, const FilePath &) const
        {
            return {ProductError::Unsupported, "Publication guard does not validate source mutations"};
        }
    };

    FilePath ProductFilePath(const Uuid &uuid);
} // namespace sky
