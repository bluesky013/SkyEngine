//
// Created on 2026/09/21.
//

#include <audio/AudioClipAsset.h>

#include <framework/serialization/BinaryArchive.h>

#include <limits>
#include <utility>

namespace sky {

    namespace {

        bool CanRead(BinaryInputArchive &archive, uint64_t bytes)
        {
            auto &stream = archive.GetStream().GetStream();
            if (!archive.IsValid() || !stream) {
                return false;
            }
            const auto position = stream.tellg();
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(position);
            return stream && position >= 0 && end >= position && bytes <= static_cast<uint64_t>(end - position);
        }

        bool ReadString(BinaryInputArchive &archive, std::string &value)
        {
            uint32_t size = 0;
            archive.LoadValue(size);
            if (!CanRead(archive, size)) {
                archive.Invalidate();
                return false;
            }
            value.resize(size);
            archive.LoadValue(value.data(), size);
            return archive.IsValid();
        }

    } // namespace

    void AudioClipData::Load(BinaryInputArchive &archive)
    {
        AudioClipData candidate;
        if (!ReadString(archive, candidate.desc.source)) {
            return;
        }
        uint32_t loadMode = 0;
        archive.LoadValue(loadMode);
        if (!archive.IsValid() || loadMode >= static_cast<uint32_t>(AudioLoadMode::END)) {
            archive.Invalidate();
            return;
        }
        candidate.desc.loadMode = static_cast<AudioLoadMode>(loadMode);
        if (!ReadString(archive, candidate.desc.defaultBus)) {
            return;
        }
        archive.LoadValue(candidate.desc.loop);
        archive.LoadValue(candidate.desc.duration);
        archive.LoadValue(candidate.desc.channels);
        archive.LoadValue(candidate.desc.sampleRate);

        uint32_t size = 0;
        archive.LoadValue(size);
        if (!CanRead(archive, size)) {
            archive.Invalidate();
            return;
        }
        candidate.rawData.storage.resize(size);
        if (size > 0) {
            archive.LoadValue(reinterpret_cast<char *>(candidate.rawData.storage.data()), size);
        }
        if (archive.IsValid()) {
            *this = std::move(candidate);
        }
    }

    void AudioClipData::Save(BinaryOutputArchive &archive) const
    {
        if (static_cast<uint32_t>(desc.loadMode) >= static_cast<uint32_t>(AudioLoadMode::END) ||
            desc.source.size() > std::numeric_limits<uint32_t>::max() || desc.defaultBus.size() > std::numeric_limits<uint32_t>::max() ||
            rawData.storage.size() > std::numeric_limits<uint32_t>::max()) {
            archive.Invalidate();
            return;
        }
        archive.SaveValue(desc.source);
        archive.SaveValue(desc.loadMode);
        archive.SaveValue(desc.defaultBus);
        archive.SaveValue(desc.loop);
        archive.SaveValue(desc.duration);
        archive.SaveValue(desc.channels);
        archive.SaveValue(desc.sampleRate);

        const auto size = static_cast<uint32_t>(rawData.storage.size());
        archive.SaveValue(size);
        if (size > 0) {
            archive.SaveValue(reinterpret_cast<const char *>(rawData.storage.data()), size);
        }
    }

} // namespace sky
