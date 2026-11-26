//
// Created on 2026/11/26.
//

#include <audio/AudioClipAsset.h>
#include <audio/AudioComponentData.h>
#include <audio/AudioImport.h>
#include <audio/AudioRegistry.h>
#include <core/archive/MemoryStreamArchive.h>
#include <core/hash/Fnv1a.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/WorldAsset.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>

#include <limits>
#include <sstream>
#include <vector>

using namespace sky;

namespace {

    std::vector<uint8_t> LegacyClip(uint32_t mode, uint32_t payloadSize = 3)
    {
        OMemoryArchive      bytes;
        BinaryOutputArchive writer(bytes);
        writer.SaveValue(std::string("sound.wav"));
        writer.SaveValue(mode);
        writer.SaveValue(std::string(audio::MUSIC_BUS));
        writer.SaveValue(true);
        writer.SaveValue(2.5f);
        writer.SaveValue(2U);
        writer.SaveValue(48000U);
        writer.SaveValue(payloadSize);
        const uint8_t payload[] = {1, 2, 3};
        writer.SaveValue(reinterpret_cast<const char *>(payload), sizeof(payload));
        return {bytes.Data(), bytes.Data() + bytes.Size()};
    }

    void ExpectRejectedWithoutMutation(const std::vector<uint8_t> &bytes)
    {
        AudioClipData data;
        data.desc.source         = "keep.wav";
        data.desc.loadMode       = AudioLoadMode::Streaming;
        data.rawData.storage     = {4, 5, 6};
        const uint8_t      empty = 0;
        IMemoryArchive     stream(bytes.empty() ? &empty : bytes.data(), bytes.size());
        BinaryInputArchive reader(stream);
        data.Load(reader);
        EXPECT_FALSE(reader.IsValid());
        EXPECT_EQ(data.desc.source, "keep.wav");
        EXPECT_EQ(data.desc.loadMode, AudioLoadMode::Streaming);
        EXPECT_EQ(data.rawData.storage, (std::vector<uint8_t>{4, 5, 6}));
    }

} // namespace

TEST(AudioAssetTest, LegacyFormatRoundTripsWithoutBackend)
{
    ASSERT_FALSE(AudioRegistry::Get()->HasBackend());
    for (const auto mode : {AudioLoadMode::InMemory, AudioLoadMode::Streaming}) {
        const auto         bytes = LegacyClip(static_cast<uint32_t>(mode));
        IMemoryArchive     stream(bytes.data(), bytes.size());
        BinaryInputArchive reader(stream);
        AudioClipData      data;
        data.Load(reader);
        ASSERT_TRUE(reader.IsValid());
        EXPECT_EQ(data.desc.source, "sound.wav");
        EXPECT_EQ(data.desc.loadMode, mode);
        EXPECT_EQ(data.desc.defaultBus, audio::MUSIC_BUS);
        EXPECT_TRUE(data.desc.loop);
        EXPECT_FLOAT_EQ(data.desc.duration, 2.5f);
        EXPECT_EQ(data.desc.channels, 2U);
        EXPECT_EQ(data.desc.sampleRate, 48000U);
        EXPECT_EQ(data.rawData.storage, (std::vector<uint8_t>{1, 2, 3}));

        OMemoryArchive      output;
        BinaryOutputArchive writer(output);
        data.Save(writer);
        ASSERT_TRUE(writer.IsValid());
        EXPECT_EQ((std::vector<uint8_t>{output.Data(), output.Data() + output.Size()}), bytes);
    }
    EXPECT_EQ(AudioRegistry::Get()->GetEngine(), nullptr);
}

TEST(AudioAssetTest, InvalidEnumAndTruncatedPayloadPreserveDestination)
{
    ExpectRejectedWithoutMutation(LegacyClip(static_cast<uint32_t>(AudioLoadMode::END)));
    ExpectRejectedWithoutMutation(LegacyClip(static_cast<uint32_t>(AudioLoadMode::END) + 1U));
    ExpectRejectedWithoutMutation(LegacyClip(std::numeric_limits<uint32_t>::max()));
    ExpectRejectedWithoutMutation(LegacyClip(0, std::numeric_limits<uint32_t>::max()));
    const auto valid = LegacyClip(0);
    for (size_t size = 0; size < valid.size(); ++size) {
        SCOPED_TRACE(size);
        ExpectRejectedWithoutMutation({valid.begin(), valid.begin() + size});
    }
}

TEST(AudioAssetTest, InvalidStringLengthFailsBeforeAllocation)
{
    OMemoryArchive      bytes;
    BinaryOutputArchive writer(bytes);
    writer.SaveValue(std::numeric_limits<uint32_t>::max());
    ExpectRejectedWithoutMutation({bytes.Data(), bytes.Data() + bytes.Size()});
}

TEST(AudioAssetTest, InvalidEnumCannotBeSaved)
{
    for (const auto mode : {AudioLoadMode::END, static_cast<AudioLoadMode>(std::numeric_limits<uint32_t>::max())}) {
        AudioClipData data;
        data.desc.loadMode = mode;
        OMemoryArchive      bytes;
        BinaryOutputArchive writer(bytes);
        data.Save(writer);
        EXPECT_FALSE(writer.IsValid());
        EXPECT_EQ(bytes.Size(), 0U);
    }
}

TEST(AudioAssetTest, MetadataProvidesCookSchemasWithoutRuntimeFactories)
{
    auto      *factory    = ComponentFactory::Get();
    const auto sourceId   = Uuid::CreateWithSeed(Fnv1a32("AudioSourceComponent"));
    const auto listenerId = Uuid::CreateWithSeed(Fnv1a32("AudioListenerComponent"));
    EXPECT_EQ(factory->GetPersistentDataType(sourceId), TypeInfoObj<AudioSourceData>::Get()->RtInfo());
    EXPECT_EQ(factory->GetPersistentDataType(listenerId), TypeInfoObj<AudioListenerData>::Get()->RtInfo());
    EXPECT_EQ(factory->Create(sourceId), nullptr);
    EXPECT_EQ(factory->Create(listenerId), nullptr);
    EXPECT_NE(WorldSubSystemRegistry::Get().GetPersistentSchema(Name("Audio")), nullptr);
    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name("Audio")));
    EXPECT_NE(AssetManager::Get()->CreateBuildAsset(Uuid::Create(), Name(AssetTraits<AudioClip>::ASSET_TYPE.data())), nullptr);
    EXPECT_FALSE(AudioRegistry::Get()->HasBackend());
    EXPECT_EQ(AudioRegistry::Get()->GetEngine(), nullptr);
}

TEST(AudioAssetTest, WorldCookRoundTripsAudioSchemasWithoutRuntimeOrDevice)
{
    const auto sourceId   = Uuid::CreateWithSeed(Fnv1a32("AudioSourceComponent"));
    const auto listenerId = Uuid::CreateWithSeed(Fnv1a32("AudioListenerComponent"));
    const auto clipId     = Uuid::Create();
    const auto actorId    = Uuid::Create();
    auto      *factory    = ComponentFactory::Get();
    ASSERT_EQ(factory->Find(sourceId), nullptr);
    ASSERT_EQ(factory->Find(listenerId), nullptr);
    ASSERT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name("Audio")));
    ASSERT_FALSE(AudioRegistry::Get()->HasBackend());

    std::ostringstream json;
    json
        << R"({"assetRoots":[{"uuid":")" << clipId.ToString()
        << R"(","type":"AudioClip"}],"subSystems":[{"name":"Audio","enabled":true}],"actors":[{"uuid":")" << actorId.ToString()
        << R"(","name":"Cooked Audio","components":[{"type":")" << sourceId.ToString() << R"(","data":{"classId":")"
        << TypeInfo<AudioSourceData>::RegisteredId().ToString() << R"(","elements":{"clip":")" << clipId.ToString()
        << R"(","volume":0.25,"pitch":1.5,"loop":true,"playOnStart":false,"spatialBlend":0.75,"minDistance":2.0,"maxDistance":80.0,"bus":"music"}}},{"type":")"
        << listenerId.ToString() << R"(","data":{"classId":")" << TypeInfo<AudioListenerData>::RegisteredId().ToString()
        << R"(","elements":{"active":false}}}]}]})";
    const auto     text = json.str();
    IMemoryArchive source(text.data(), text.size());
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(CookWorldJson(source, cooked, error)) << error;
    ASSERT_TRUE(cooked.Validate(error)) << error;
    ASSERT_EQ(cooked.actors.size(), 1U);
    ASSERT_EQ(cooked.actors.front().components.size(), 2U);
    EXPECT_EQ(cooked.actors.front().components[0].dataType, TypeInfo<AudioSourceData>::RegisteredId());
    EXPECT_EQ(cooked.actors.front().components[1].dataType, TypeInfo<AudioListenerData>::RegisteredId());

    OMemoryArchive      bytes;
    BinaryOutputArchive writer(bytes);
    cooked.Save(writer);
    ASSERT_TRUE(writer.IsValid());
    IMemoryArchive     stream(bytes.Data(), bytes.Size());
    BinaryInputArchive reader(stream);
    WorldAssetData     restored;
    restored.Load(reader);
    ASSERT_TRUE(reader.IsValid());
    ASSERT_TRUE(restored.IsLoadValid()) << restored.GetLoadError();
    ASSERT_TRUE(restored.Validate(error)) << error;
    ASSERT_EQ(restored.actors.size(), 1U);
    EXPECT_EQ(restored.actors.front().uuid, actorId);
    EXPECT_EQ(restored.actors.front().name, "Cooked Audio");
    ASSERT_EQ(restored.actors.front().components.size(), 2U);
    for (size_t index = 0; index < cooked.actors.front().components.size(); ++index) {
        const auto &expected = cooked.actors.front().components[index];
        const auto &actual   = restored.actors.front().components[index];
        EXPECT_EQ(actual.componentType, expected.componentType);
        EXPECT_EQ(actual.dataType, expected.dataType);
        EXPECT_FALSE(actual.payload.empty());
        EXPECT_EQ(actual.payload, expected.payload);
    }
    ASSERT_EQ(restored.subSystems.size(), 1U);
    EXPECT_EQ(restored.subSystems.front().name, "Audio");
    EXPECT_TRUE(restored.subSystems.front().enabled);
    EXPECT_FALSE(restored.subSystems.front().configType);
    EXPECT_TRUE(restored.subSystems.front().payload.empty());
    ASSERT_EQ(restored.roots.size(), 1U);
    EXPECT_EQ(restored.roots.front().uuid, clipId);
    EXPECT_EQ(restored.roots.front().type, "AudioClip");
    EXPECT_EQ(factory->Find(sourceId), nullptr);
    EXPECT_EQ(factory->Find(listenerId), nullptr);
    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name("Audio")));
    EXPECT_FALSE(AudioRegistry::Get()->HasBackend());
    EXPECT_EQ(AudioRegistry::Get()->GetEngine(), nullptr);
}

TEST(AudioAssetTest, SourceFormatValidation)
{
    EXPECT_TRUE(audio::IsSupportedSourceFormat("shot.wav"));
    EXPECT_TRUE(audio::IsSupportedSourceFormat("music.OGG"));
    EXPECT_TRUE(audio::IsSupportedSourceFormat("a/b/theme.Flac"));
    EXPECT_FALSE(audio::IsSupportedSourceFormat("clip.aiff"));
    EXPECT_FALSE(audio::IsSupportedSourceFormat("noext"));
}
