//
// Created on 2026/12/03.
//

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>

#include <array>
#include <barrier>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <thread>

namespace sky {
    namespace {
        class FileTransactionTest : public testing::Test {
        protected:
            void SetUp() override
            {
                std::error_code error;
                const auto      temporary = std::filesystem::temp_directory_path(error);
                ASSERT_FALSE(error);
                root = temporary / ("sky-file-transaction-" + Uuid::Create().ToString());
                ASSERT_TRUE(std::filesystem::create_directory(root, error));
                ASSERT_FALSE(error);
            }
            void TearDown() override
            {
                if (root.empty())
                    return;
                std::error_code error;
                std::filesystem::remove_all(root, error);
                EXPECT_FALSE(error);
            }
            std::string Read(const char *path) const
            {
                std::ifstream input(root / path, std::ios::binary);
                return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            }
            std::filesystem::path root;
        };

        TEST_F(FileTransactionTest, ExclusiveInstallationNeverReplacesAnExistingFinal)
        {
            NativeFileSystem                 files{FilePath(root)};
            constexpr std::array<uint8_t, 3> first{1, 2, 3}, second{4, 5, 6};
            ASSERT_TRUE(files.WriteFileExclusive("staging/first", first));
            ASSERT_TRUE(files.InstallFileNoReplace("staging/first", "versions/nested/final"));
            EXPECT_FALSE(files.FileExist("staging/first"));
            EXPECT_EQ(Read("versions/nested/final"), std::string("\1\2\3", 3));
            ASSERT_TRUE(files.WriteFileExclusive("staging/second", second));
            EXPECT_EQ(files.InstallFileNoReplace("staging/second", "versions/nested/final").error, FileOperationError::AlreadyExists);
            EXPECT_EQ(Read("versions/nested/final"), std::string("\1\2\3", 3));
            EXPECT_EQ(Read("staging/second"), std::string("\4\5\6", 3));
        }

        TEST_F(FileTransactionTest, ConcurrentInstallersHaveExactlyOneWinner)
        {
            NativeFileSystem                 files{FilePath(root)};
            constexpr std::array<uint8_t, 1> first{1}, second{2};
            ASSERT_TRUE(files.WriteFileExclusive("first", first));
            ASSERT_TRUE(files.WriteFileExclusive("second", second));
            std::barrier        start(3);
            FileOperationStatus a, b;
            std::thread         one([&]() {
                start.arrive_and_wait();
                a = files.InstallFileNoReplace("first", "final");
            });
            std::thread         two([&]() {
                start.arrive_and_wait();
                b = files.InstallFileNoReplace("second", "final");
            });
            start.arrive_and_wait();
            one.join();
            two.join();
            EXPECT_NE(static_cast<bool>(a), static_cast<bool>(b));
            EXPECT_EQ(a ? b.error : a.error, FileOperationError::AlreadyExists);
            EXPECT_EQ(Read("final"), std::string(1, a ? '\1' : '\2'));
            EXPECT_EQ(files.FileExist("first"), !a);
            EXPECT_EQ(files.FileExist("second"), !b);
        }

        TEST_F(FileTransactionTest, InvalidStagingDoesNotPublishOrCreateFinalParents)
        {
            NativeFileSystem             files{FilePath(root)};
            const std::array<uint8_t, 1> bytes{1};
            ASSERT_TRUE(files.WriteFileExclusive("staging", bytes));
            EXPECT_EQ(files.InstallFileNoReplace("staging", "staging").error, FileOperationError::InvalidPath);
            EXPECT_EQ(files.InstallFileNoReplace("../outside", "final").error, FileOperationError::InvalidPath);
            EXPECT_EQ(files.InstallFileNoReplace("staging", "../outside").error, FileOperationError::InvalidPath);
            EXPECT_EQ(files.InstallFileNoReplace(".", "final").error, FileOperationError::InvalidPath);
            EXPECT_FALSE(files.InstallFileNoReplace("missing", "new/nested/final"));
            EXPECT_FALSE(files.FileExist("new"));
            EXPECT_EQ(Read("staging"), std::string(1, '\1'));
            EXPECT_FALSE(files.FileExist("final"));
        }

        TEST_F(FileTransactionTest, SymbolicStagingAndExistingSymbolicFinalCannotPublish)
        {
            NativeFileSystem             files{FilePath(root)};
            const std::array<uint8_t, 1> bytes{1};
            ASSERT_TRUE(files.WriteFileExclusive("staging", bytes));
            std::error_code error;
            std::filesystem::create_symlink("staging", root / "link", error);
#if defined(_WIN32)
            if (error)
                GTEST_SKIP() << "File symlinks are unavailable: " << error.message();
#endif
            ASSERT_FALSE(error);
            EXPECT_EQ(files.InstallFileNoReplace("link", "final").error, FileOperationError::InvalidPath);
            FileLockPtr lock;
            EXPECT_EQ(files.AcquireFileLock("link", lock).error, FileOperationError::InvalidPath);
            EXPECT_FALSE(lock);
            EXPECT_FALSE(files.FileExist("final"));
            EXPECT_EQ(files.InstallFileNoReplace("staging", "link").error, FileOperationError::AlreadyExists);
            EXPECT_EQ(Read("staging"), std::string(1, '\1'));
            EXPECT_TRUE(std::filesystem::is_symlink(std::filesystem::symlink_status(root / "link", error)));
            EXPECT_FALSE(error);
        }

        TEST_F(FileTransactionTest, DirectoryFlushIsExplicitAndRejectsFilesAndEscapes)
        {
            NativeFileSystem             files{FilePath(root)};
            const std::array<uint8_t, 1> bytes{1};
            ASSERT_TRUE(files.WriteFileExclusive("nested/file", bytes));
            EXPECT_EQ(files.FlushDirectory("../outside").error, FileOperationError::InvalidPath);
            EXPECT_EQ(files.FlushDirectory("nested/file").error, FileOperationError::InvalidPath);
            EXPECT_FALSE(files.FlushDirectory("missing"));
#if defined(__unix__) || defined(__APPLE__)
            ASSERT_TRUE(files.FlushDirectory("nested"));
            ASSERT_TRUE(files.FlushDirectory("."));
            ASSERT_TRUE(files.FlushDirectory(FilePath(root)));
            std::error_code error;
            std::filesystem::create_directory_symlink("nested", root / "link", error);
            ASSERT_FALSE(error);
            EXPECT_EQ(files.FlushDirectory("link").error, FileOperationError::InvalidPath);
#else
            EXPECT_EQ(files.FlushDirectory("nested").error, FileOperationError::Unsupported);
            EXPECT_EQ(files.FlushDirectory(".").error, FileOperationError::Unsupported);
#endif
        }

        TEST_F(FileTransactionTest, AncestorSymlinksCannotRedirectInstallationOrDirectoryFlush)
        {
            NativeFileSystem             files{FilePath(root)};
            const std::array<uint8_t, 1> bytes{1};
            ASSERT_TRUE(files.WriteFileExclusive("outside/staging", bytes));
            ASSERT_TRUE(files.WriteFileExclusive("owned/staging", bytes));
            NativeFileSystem owned{FilePath(root / "owned")};
            std::error_code  error;
            std::filesystem::create_directory_symlink(root / "outside", root / "owned/alias", error);
#if defined(_WIN32)
            if (error)
                GTEST_SKIP() << "Directory symlinks are unavailable: " << error.message();
#endif
            ASSERT_FALSE(error);
            EXPECT_EQ(owned.WriteFileExclusive("alias/new/staging", bytes).error, FileOperationError::InvalidPath);
            FileLockPtr lock;
            EXPECT_EQ(owned.AcquireFileLock("alias/new/lock", lock).error, FileOperationError::InvalidPath);
            EXPECT_FALSE(lock);
            EXPECT_EQ(owned.InstallFileNoReplace("staging", "alias/new/final").error, FileOperationError::InvalidPath);
            EXPECT_EQ(owned.InstallFileNoReplace("alias/staging", "final").error, FileOperationError::InvalidPath);
            EXPECT_EQ(owned.FlushDirectory("alias/new").error, FileOperationError::InvalidPath);
            EXPECT_EQ(owned.FlushFile("alias/staging").error, FileOperationError::InvalidPath);
            EXPECT_FALSE(files.FileExist("outside/new"));
            EXPECT_FALSE(files.FileExist("owned/final"));
            EXPECT_EQ(Read("outside/staging"), std::string(1, '\1'));
            EXPECT_EQ(Read("owned/staging"), std::string(1, '\1'));
        }

        TEST_F(FileTransactionTest, ExistingFileFlushPreservesContentAndRejectsLinksDirectoriesAndEscapes)
        {
            NativeFileSystem             files{FilePath(root)};
            const std::array<uint8_t, 1> bytes{9};
            ASSERT_TRUE(files.WriteFileExclusive("nested/file", bytes));
            ASSERT_TRUE(files.FlushFile("nested/file"));
            EXPECT_EQ(Read("nested/file"), std::string(1, '\11'));
            EXPECT_EQ(files.FlushFile(".").error, FileOperationError::InvalidPath);
            EXPECT_EQ(files.FlushFile("nested").error, FileOperationError::InvalidPath);
            EXPECT_EQ(files.FlushFile("../outside").error, FileOperationError::InvalidPath);
            EXPECT_FALSE(files.FlushFile("missing"));
            std::error_code error;
            std::filesystem::create_symlink("nested/file", root / "link", error);
#if defined(_WIN32)
            if (error)
                GTEST_SKIP() << "File symlinks are unavailable: " << error.message();
#endif
            ASSERT_FALSE(error);
            EXPECT_EQ(files.FlushFile("link").error, FileOperationError::InvalidPath);
        }

        TEST_F(FileTransactionTest, FailedStagingCleanupPreservesTheAlreadyPublishedFile)
        {
#if defined(__unix__) || defined(__APPLE__)
            NativeFileSystem             files{FilePath(root)};
            const std::array<uint8_t, 1> bytes{7};
            ASSERT_TRUE(files.WriteFileExclusive("locked/staging", bytes));
            std::error_code error;
            const auto      original = std::filesystem::status(root / "locked", error).permissions();
            ASSERT_FALSE(error);
            std::filesystem::permissions(root / "locked", std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec, error);
            ASSERT_FALSE(error);
            const auto status = files.InstallFileNoReplace("locked/staging", "published/final");
            std::filesystem::permissions(root / "locked", original, error);
            ASSERT_FALSE(error);
            if (status)
                GTEST_SKIP() << "Host permissions did not prevent staging cleanup";
            EXPECT_EQ(status.error, FileOperationError::IOError);
            EXPECT_EQ(Read("locked/staging"), std::string(1, '\7'));
            EXPECT_EQ(Read("published/final"), std::string(1, '\7'));
            EXPECT_EQ(files.InstallFileNoReplace("locked/staging", "published/final").error, FileOperationError::AlreadyExists);
            EXPECT_TRUE(files.FlushDirectory("published"));
            EXPECT_TRUE(files.FlushDirectory("."));
            EXPECT_TRUE(files.RemoveFile("locked/staging"));
            EXPECT_EQ(Read("published/final"), std::string(1, '\7'));
#else
            GTEST_SKIP() << "Requires POSIX directory permissions";
#endif
        }
    } // namespace
} // namespace sky
