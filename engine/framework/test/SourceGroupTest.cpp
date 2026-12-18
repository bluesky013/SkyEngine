//
// Created on 2026/12/01.
//

#include "asset/SourceManifestTransaction.h"
#include <filesystem>
#include <framework/asset/AssetIndexFile.h>
#include <framework/asset/SourceGroup.h>
#include <gtest/gtest.h>

using namespace sky;

namespace {
    class GroupFileSystem final : public NativeFileSystem {
    public:
        explicit GroupFileSystem(const FilePath &path) : NativeFileSystem(path)
        {
        }
        mutable int         replaceCount = 0;
        int                 failReplace  = 0;
        bool                failJournal  = false;
        bool                failCleanup  = false;
        FileOperationStatus ReplaceFileAtomic(const FilePath &from, const FilePath &to) const override
        {
            if (to.GetStr() == SOURCE_GROUP_PENDING) {
                if (failJournal)
                    return {FileOperationError::IOError, "injected journal publish failure"};
                return NativeFileSystem::ReplaceFileAtomic(from, to);
            }
            if (++replaceCount == failReplace)
                return {FileOperationError::IOError, "injected replacement failure"};
            return NativeFileSystem::ReplaceFileAtomic(from, to);
        }
        FileOperationStatus RemoveFile(const FilePath &path) const override
        {
            if (failCleanup && path.GetStr().ends_with(".old"))
                return {FileOperationError::IOError, "injected cleanup failure"};
            return NativeFileSystem::RemoveFile(path);
        }
    };
    class SourceGroupTest : public testing::Test {
    protected:
        void SetUp() override
        {
            root = std::filesystem::temp_directory_path() / ("sky-source-group-" + Uuid::Create().ToString());
            std::error_code error;
            std::filesystem::create_directories(root, error);
            ASSERT_FALSE(error);
            native = new GroupFileSystem(FilePath(root));
            fs     = native;
            AssetIndexFile manifest("file", "cook");
            manifest.Set({"first.mat", Uuid::Create(), {}, {}});
            before = manifest.Serialize();
            ASSERT_TRUE(SaveAtomic(fs, "assets.jsonl", before));
            ASSERT_TRUE(SaveAtomic(fs, "first.mat", "old"));
            manifest.Set({"second.mat", Uuid::Create(), {}, {}});
            const auto next = manifest.Serialize();
            files           = {{"first.mat", {'n', 'e', 'w'}}, {"second.mat", {'t', 'w', 'o'}}, {"assets.jsonl", {next.begin(), next.end()}}};
        }
        void TearDown() override
        {
            fs.Reset(nullptr);
            std::error_code error;
            std::filesystem::remove_all(root, error);
            EXPECT_FALSE(error);
        }
        std::string Read(const char *name)
        {
            std::string text;
            const auto  file = fs->OpenFile(name);
            if (file)
                EXPECT_TRUE(file->ReadString(text));
            return text;
        }
        std::filesystem::path        root;
        GroupFileSystem             *native = nullptr;
        FileSystemPtr                fs;
        std::string                  before;
        std::vector<SourceGroupFile> files;
    };
} // namespace

TEST_F(SourceGroupTest, CommitPreservesIdentityAndRejectsStaleInput)
{
    EXPECT_EQ(PublishSourceGroup(fs, files, "stale").error, ProductError::InvalidData);
    auto stale = before + "\n";
    EXPECT_EQ(PublishSourceGroup(fs, files, stale).error, ProductError::Stale);
    EXPECT_EQ(Read("first.mat"), "old");
    const auto result = PublishSourceGroup(fs, files, before);
    EXPECT_TRUE(result) << result.Describe();
    EXPECT_EQ(result.state, AssetCommitState::Committed);
    EXPECT_EQ(Read("first.mat"), "new");
    EXPECT_EQ(Read("second.mat"), "two");
    EXPECT_FALSE(fs->FileExist(SOURCE_GROUP_PENDING));
    EXPECT_TRUE(RecoverSourceGroup(fs));
    const auto next     = Read("assets.jsonl");
    const auto revision = Read("source-group.revision");
    EXPECT_FALSE(revision.empty());
    EXPECT_EQ(PublishSourceGroup(fs, files, next).error, ProductError::Stale);
    EXPECT_TRUE(PublishSourceGroup(fs, files, next, revision));
    EXPECT_NE(Read("source-group.revision"), revision);
    EXPECT_EQ(PublishSourceGroup(fs, files, next, revision).error, ProductError::Stale);
}

TEST_F(SourceGroupTest, InterruptedGroupBlocksCookAndRepeatedRecoveryRestoresOriginals)
{
    native->replaceCount = 0;
    native->failReplace  = 2;
    EXPECT_FALSE(PublishSourceGroup(fs, files, before));
    EXPECT_TRUE(fs->FileExist(SOURCE_GROUP_PENDING));
    EXPECT_EQ(Read("first.mat"), "new");
    AssetIndexFileCache       cache("assets.jsonl", "file", "cook");
    SourceManifestTransaction transaction(cache, fs, {});
    EXPECT_EQ(transaction.Open().error, FileOperationError::Busy);
    EXPECT_EQ(transaction.Open(false).error, FileOperationError::Busy);
    EXPECT_EQ(PublishSourceGroup(fs, files, before).error, ProductError::Busy);
    native->failReplace = native->replaceCount + 1;
    EXPECT_FALSE(RecoverSourceGroup(fs));
    EXPECT_TRUE(fs->FileExist(SOURCE_GROUP_PENDING));
    native->failReplace = 0;
    EXPECT_TRUE(RecoverSourceGroup(fs));
    EXPECT_EQ(Read("first.mat"), "old");
    EXPECT_EQ(Read("assets.jsonl"), before);
    EXPECT_FALSE(fs->FileExist("second.mat"));
    EXPECT_TRUE(RecoverSourceGroup(fs));
    EXPECT_TRUE(transaction.Open());
}

TEST_F(SourceGroupTest, InvalidPathsDuplicateNamesAndIdentityChangesDoNotMutateSources)
{
    for (const auto &name : {"../escape.mat", "FIRST.mat", ".source-group.pending", "bad:stream", "SOURCE-GROUP.REVISION", "assets.jsonl.lock"}) {
        auto candidate = files;
        candidate.push_back({name, {'x'}});
        EXPECT_FALSE(PublishSourceGroup(fs, candidate, before));
        EXPECT_EQ(Read("first.mat"), "old");
    }
    auto           candidate = files;
    AssetIndexFile changed("file", "cook");
    changed.Set({"first.mat", Uuid::Create(), {}, {}});
    const auto text = changed.Serialize();
    candidate.back().bytes.assign(text.begin(), text.end());
    EXPECT_EQ(PublishSourceGroup(fs, candidate, before).error, ProductError::OwnerConflict);
    EXPECT_EQ(Read("assets.jsonl"), before);
}

TEST_F(SourceGroupTest, EveryInterruptedReplacementRestoresTheCompletePreviousGeneration)
{
    for (int position = 1; position <= 4; ++position) {
        native->replaceCount = 0;
        native->failReplace  = position;
        ASSERT_FALSE(PublishSourceGroup(fs, files, before));
        ASSERT_TRUE(fs->FileExist(SOURCE_GROUP_PENDING));
        native->failReplace = 0;
        ASSERT_TRUE(RecoverSourceGroup(fs));
        EXPECT_EQ(Read("first.mat"), "old");
        EXPECT_EQ(Read("assets.jsonl"), before);
        EXPECT_FALSE(fs->FileExist("second.mat"));
        EXPECT_FALSE(fs->FileExist("source-group.revision"));
    }
}

TEST_F(SourceGroupTest, InvalidRecoveryJournalDoesNotTouchActiveSources)
{
    ASSERT_TRUE(
        SaveAtomic(fs, SOURCE_GROUP_PENDING, R"([{"name":"../escape","backup":".source-group-old","staged":".source-group-new","existed":false}])"));
    EXPECT_FALSE(RecoverSourceGroup(fs));
    EXPECT_TRUE(fs->FileExist(SOURCE_GROUP_PENDING));
    EXPECT_EQ(Read("first.mat"), "old");
    EXPECT_EQ(Read("assets.jsonl"), before);
}

TEST_F(SourceGroupTest, ManifestLockPreventsCompetingPublisher)
{
    FileLockPtr lock;
    ASSERT_TRUE(AcquireManifestLock(fs, {}, lock));
    EXPECT_EQ(PublishSourceGroup(fs, files, before).error, ProductError::Busy);
    EXPECT_EQ(Read("first.mat"), "old");
}

TEST_F(SourceGroupTest, CommittedCleanupFailureDoesNotUndoSuccessfulPublication)
{
    native->failCleanup = true;
    const auto result   = PublishSourceGroup(fs, files, before);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.state, AssetCommitState::CommittedNeedsRepair);
    EXPECT_FALSE(result.recovery.empty());
    EXPECT_EQ(Read("first.mat"), "new");
    EXPECT_FALSE(fs->FileExist(SOURCE_GROUP_PENDING));
}

TEST_F(SourceGroupTest, JournalPublishFailureAbortsWithoutLeavingPendingState)
{
    native->failJournal = true;
    const auto result   = PublishSourceGroup(fs, files, before);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.state, AssetCommitState::NotCommitted);
    EXPECT_FALSE(fs->FileExist(SOURCE_GROUP_PENDING));
    EXPECT_EQ(Read("first.mat"), "old");
    EXPECT_EQ(Read("assets.jsonl"), before);
    EXPECT_FALSE(fs->FileExist("second.mat"));
}
