//
// Created on 2026/12/01.
//

#include <framework/asset/SourceGroup.h>

#include "SourceManifestTransaction.h"
#include <algorithm>
#include <framework/asset/JsonLines.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <set>

namespace sky {
    namespace {
        constexpr uint64_t MAX_BYTES = 2ull * 1024 * 1024 * 1024;
        bool             NameValid(std::string_view name)
        {
            if (name.empty() || name.size() > 128 || name.front() == '.' || name.back() == '.')
                return false;
            for (const char c : name)
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
                    return false;
            return true;
        }
        std::string Lower(std::string value)
        {
            for (auto &c : value)
                if (c >= 'A' && c <= 'Z')
                    c += 'a' - 'A';
            return value;
        }
        ProductStatus Failure(std::string message, AssetCommitState state = AssetCommitState::NotCommitted)
        {
            ProductStatus result{ProductError::IOError, std::move(message)};
            result.state = state;
            return result;
        }
        bool Read(const FileSystemPtr &fs, const FilePath &name, std::vector<uint8_t> &bytes)
        {
            const auto file = fs->OpenFile(name);
            return file && file->ReadBin(bytes) && bytes.size() <= MAX_BYTES;
        }
        std::string Text(std::span<const uint8_t> bytes)
        {
            return std::string(bytes.begin(), bytes.end());
        }
        struct Member {
            std::string name, backup, staged;
            bool        existed     = false;
            bool        backupOwned = false, stagedOwned = false;
        };
        ProductStatus Cleanup(const FileSystemPtr &fs, std::span<const Member> members, AssetCommitState state)
        {
            ProductStatus result;
            result.state = state;
            for (const auto &member : members) {
                for (const auto &[path, owned] : {std::pair{member.backup, member.backupOwned}, std::pair{member.staged, member.stagedOwned}}) {
                    if (!owned || !fs->FileExist(path))
                        continue;
                    if (const auto status = fs->RemoveFile(path); !status) {
                        result.error   = ProductError::IOError;
                        result.message = "Source group cleanup requires repair";
                        if (state == AssetCommitState::Committed)
                            result.state = AssetCommitState::CommittedNeedsRepair;
                        result.recovery.push_back({"cleanup", fs->GetPath() / FilePath(path), status});
                    }
                }
            }
            return result;
        }
        std::string Journal(std::span<const Member> members)
        {
            rapidjson::StringBuffer                    buffer;
            rapidjson::Writer<rapidjson::StringBuffer> w(buffer);
            w.StartArray();
            for (const auto &m : members) {
                w.StartObject();
                w.Key("name");
                w.String(m.name.c_str());
                w.Key("backup");
                w.String(m.backup.c_str());
                w.Key("staged");
                w.String(m.staged.c_str());
                w.Key("existed");
                w.Bool(m.existed);
                w.EndObject();
            }
            w.EndArray();
            return buffer.GetString();
        }
    } // namespace

    ProductStatus PublishSourceGroup(const FileSystemPtr             &fs,
                                     std::span<const SourceGroupFile> files,
                                     std::string_view                 expectedManifest,
                                     std::string_view                 expectedRevision)
    {
        if (!fs || files.empty() || expectedManifest.size() > MAX_BYTES || expectedRevision.size() > 128)
            return {ProductError::InvalidData, "Invalid source group bounds"};
        uint64_t               total = 0;
        std::set<std::string>  names;
        const SourceGroupFile *manifest = nullptr;
        for (const auto &file : files) {
            if (!NameValid(file.name) || Lower(file.name) == "source-group.revision" || Lower(file.name) == "assets.jsonl.lock" ||
                !names.insert(Lower(file.name)).second || file.bytes.size() > MAX_BYTES - total)
                return {ProductError::InvalidData, "Invalid, duplicate or oversized source group member"};
            total += file.bytes.size();
            if (file.name == "assets.jsonl")
                manifest = &file;
        }
        if (!manifest)
            return {ProductError::InvalidData, "Source group requires assets.jsonl"};
        AssetIndexFile before("file", "cook"), after("file", "cook");
        if (!before.ParseChecked(std::string(expectedManifest)) || !after.ParseChecked(Text(manifest->bytes)))
            return {ProductError::InvalidData, "Source group manifest is invalid"};
        for (const auto &entry : before.Entries()) {
            const auto *next = after.Find(entry.key);
            if (!next || next->id != entry.id ||
                (!names.contains(Lower(entry.key)) && (next->extra != entry.extra || next->generated != entry.generated)))
                return {ProductError::OwnerConflict, "Source group must preserve existing identities and unrelated entries"};
        }
        FileLockPtr lock;
        if (const auto status = AcquireManifestLock(fs, {}, lock); !status)
            return {status.error == FileOperationError::Busy ? ProductError::Busy : ProductError::IOError, status.message};
        std::vector<uint8_t> current;
        if (fs->FileExist("assets.jsonl") && !Read(fs, "assets.jsonl", current))
            return Failure("Cannot read current source manifest");
        if (Text(current) != expectedManifest)
            return {ProductError::Stale, "Source group manifest changed since generation started"};
        current.clear();
        if (fs->FileExist("source-group.revision") && !Read(fs, "source-group.revision", current))
            return Failure("Cannot read current source revision");
        if (Text(current) != expectedRevision)
            return {ProductError::Stale, "Source group revision changed since generation started"};
        const auto            token = Uuid::Create().ToString();
        const SourceGroupFile revision{"source-group.revision", {token.begin(), token.end()}};
        std::vector<Member>   members;
        for (size_t i = 0; i <= files.size(); ++i) {
            const auto &file = i == files.size() ? revision : files[i];
            Member      member{file.name, ".source-group-" + token + "-" + std::to_string(i) + ".old",
                          ".source-group-" + token + "-" + std::to_string(i) + ".new", fs->FileExist(file.name)};
            members.push_back(member);
            std::vector<uint8_t> original;
            auto                &owned = members.back();
            if (member.existed && Read(fs, file.name, original))
                owned.backupOwned = static_cast<bool>(fs->WriteFileExclusive(member.backup, original));
            if (!member.existed || owned.backupOwned)
                owned.stagedOwned = static_cast<bool>(fs->WriteFileExclusive(member.staged, file.bytes));
            if ((member.existed && !owned.backupOwned) || !owned.stagedOwned) {
                auto result    = Cleanup(fs, members, AssetCommitState::NotCommitted);
                result.error   = ProductError::IOError;
                result.message = "Could not stage complete source group";
                return result;
            }
        }
        const auto journal     = Journal(members);
        const auto journalTemp = ".source-group-" + token + ".pending.new";
        if (const auto status = fs->WriteFileExclusive(journalTemp, {reinterpret_cast<const uint8_t *>(journal.data()), journal.size()}); !status) {
            if (status.error != FileOperationError::AlreadyExists && fs->FileExist(journalTemp))
                (void)fs->RemoveFile(journalTemp);
            auto result    = Cleanup(fs, members, AssetCommitState::NotCommitted);
            result.error   = ProductError::IOError;
            result.message = status.message;
            return result;
        }
        if (const auto status = fs->ReplaceFileAtomic(journalTemp, SOURCE_GROUP_PENDING); !status) {
            if (fs->FileExist(SOURCE_GROUP_PENDING))
                return Failure("Pending journal write failed; retain backups for repair");
            (void)fs->RemoveFile(journalTemp);
            auto result    = Cleanup(fs, members, AssetCommitState::NotCommitted);
            result.error   = ProductError::IOError;
            result.message = status.message;
            return result;
        }
        for (const auto &member : members)
            if (const auto status = fs->ReplaceFileAtomic(member.staged, member.name); !status)
                return Failure("Source group pending; run AssetTool --recover-source-group <directory>: " + status.message,
                               AssetCommitState::RollbackFailed);
        if (const auto status = fs->RemoveFile(SOURCE_GROUP_PENDING); !status)
            return Failure("Source group pending; recovery required before cook: " + status.message, AssetCommitState::RollbackFailed);
        return Cleanup(fs, members, AssetCommitState::Committed);
    }

    ProductStatus RecoverSourceGroup(const FileSystemPtr &fs)
    {
        if (!fs)
            return {ProductError::InvalidData, "Recovery requires a filesystem"};
        FileLockPtr lock;
        if (const auto status = AcquireManifestLock(fs, {}, lock, {}, true); !status)
            return Failure(status.message);
        if (!fs->FileExist(SOURCE_GROUP_PENDING))
            return {};
        std::vector<uint8_t> bytes;
        if (!Read(fs, SOURCE_GROUP_PENDING, bytes))
            return Failure("Cannot read pending source journal");
        rapidjson::Document doc;
        doc.Parse(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        if (doc.HasParseError() || !doc.IsArray() || doc.Empty())
            return Failure("Invalid pending source journal; retain files for repair");
        std::vector<Member>   members;
        std::set<std::string> names, backups;
        for (const auto &v : doc.GetArray()) {
            if (!v.IsObject() || !v.HasMember("name") || !v["name"].IsString() || !v.HasMember("backup") || !v["backup"].IsString() ||
                !v.HasMember("staged") || !v["staged"].IsString() || !v.HasMember("existed") || !v["existed"].IsBool())
                return Failure("Invalid recovery member");
            Member     m{{v["name"].GetString(), v["name"].GetStringLength()},
                         {v["backup"].GetString(), v["backup"].GetStringLength()},
                         {v["staged"].GetString(), v["staged"].GetStringLength()},
                     v["existed"].GetBool(),
                     v["existed"].GetBool(),
                     true};
            const auto validPrivate = [](const std::string &s) { return s.starts_with(".source-group-") && NameValid(s.substr(1)); };
            if (!NameValid(m.name) || Lower(m.name) == "assets.jsonl.lock" || !validPrivate(m.backup) || !validPrivate(m.staged) ||
                !names.insert(Lower(m.name)).second || !backups.insert(Lower(m.backup)).second || !backups.insert(Lower(m.staged)).second ||
                (m.existed && !fs->FileExist(m.backup)))
                return Failure("Unsafe or incomplete recovery journal");
            members.push_back(std::move(m));
        }
        for (const auto &m : members) {
            if (m.existed) {
                std::vector<uint8_t> original;
                if (!Read(fs, m.backup, original))
                    return Failure("Cannot read source backup");
                const auto restored = SaveAtomic(fs, m.name, Text(original));
                if (!restored)
                    return Failure("Source restoration failed; journal and backups retained", AssetCommitState::RollbackFailed);
            } else if (fs->FileExist(m.name) && !fs->RemoveFile(m.name))
                return Failure("Cannot remove uncommitted source", AssetCommitState::RollbackFailed);
        }
        if (!fs->RemoveFile(SOURCE_GROUP_PENDING))
            return Failure("Restored sources remain blocked until journal removal succeeds", AssetCommitState::RollbackFailed);
        return Cleanup(fs, members, AssetCommitState::NotCommitted);
    }

    ProductStatus PublishSourceGroupRequest(const FilePath &request)
    {
        FileSystemPtr        staging = new NativeFileSystem(request.Parent());
        std::vector<uint8_t> bytes;
        if (!Read(staging, request.FileName(), bytes))
            return Failure("Cannot read source group request");
        rapidjson::Document doc;
        doc.Parse(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("destination") || !doc["destination"].IsString() || !doc.HasMember("files") ||
            !doc["files"].IsArray() || !doc.HasMember("revision") || !doc["revision"].IsString() ||
            doc["revision"].GetStringLength() > 128)
            return Failure("Invalid source group request");
        std::vector<SourceGroupFile> files;
        uint64_t                     total = 0;
        for (const auto &name : doc["files"].GetArray()) {
            if (!name.IsString() || !NameValid({name.GetString(), name.GetStringLength()}))
                return Failure("Unsafe staged source filename");
            SourceGroupFile file{name.GetString(), {}};
            if (!Read(staging, file.name, file.bytes) || file.bytes.size() > MAX_BYTES - total)
                return Failure("Missing or oversized staged source");
            total += file.bytes.size();
            files.push_back(std::move(file));
        }
        if (!Read(staging, "expected-assets.jsonl", bytes))
            return Failure("Missing expected source manifest");
        FileSystemPtr destination = new NativeFileSystem(FilePath(doc["destination"].GetString()));
        return PublishSourceGroup(destination, files, Text(bytes), {doc["revision"].GetString(), doc["revision"].GetStringLength()});
    }
} // namespace sky
