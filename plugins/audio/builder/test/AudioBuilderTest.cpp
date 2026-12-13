//
// Created on 2026/11/26.
//

#include <audio/AudioClipAsset.h>
#include <audio/AudioRegistry.h>
#include <core/file/FileSystem.h>
#include <framework/application/ModuleManager.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/BinaryArchive.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

using namespace sky;

#if defined(SKY_AUDIO_TEST_STATIC_MODULES)
extern "C" bool SkyEngineRegisterStaticModules(sky::ModuleManager &manager);
#endif

namespace {
    class AudioCookSession final : public ISystemNotify {
    public:
        AudioCookSession()
        {
#if defined(SKY_AUDIO_TEST_STATIC_MODULES)
            EXPECT_TRUE(SkyEngineRegisterStaticModules(manager));
#endif
            Interface<ISystemNotify>::Get()->Register(*this);
        }
        ~AudioCookSession() override
        {
            AssetExecutor::Get()->WaitForAll();
            EXPECT_TRUE(manager.UnLoadModules());
            if (Interface<ISystemNotify>::Get()->GetApi() == this) {
                Interface<ISystemNotify>::Get()->UnRegister();
            }
        }
        ModuleManager *GetModuleManager() const override
        {
            return &manager;
        }
        void SetExit() override
        {
        }
        bool Start(bool metadata = true, bool builder = true)
        {
            if (metadata && !manager.RegisterModule({"Audio.Metadata", {}})) {
                return false;
            }
            if (builder &&
                !manager.RegisterModule({"SkyAudio.Builder", metadata ? std::vector<std::string>{"Audio.Metadata"} : std::vector<std::string>{}})) {
                return false;
            }
            StartArguments arguments;
            arguments.args = {"AudioBuilderTest"};
            return manager.TopoSort() && manager.LoadModules(arguments) && manager.StartModules();
        }

        mutable ModuleManager manager;
    };

    class AudioCookFileSystem final : public NativeFileSystem {
    public:
        using NativeFileSystem::NativeFileSystem;
        FileOperationStatus ReplaceFileAtomic(const FilePath &from, const FilePath &to) const override
        {
            if (failCommit && to.FileName().ends_with(".bin")) {
                return {FileOperationError::IOError, "injected audio publish failure"};
            }
            return NativeFileSystem::ReplaceFileAtomic(from, to);
        }
        bool failCommit = false;
    };

    class AudioCookProducts {
    public:
        ~AudioCookProducts()
        {
            AssetExecutor::Get()->WaitForAll();
            EXPECT_TRUE(AssetManager::Get()->ResetRuntimeState());
            files.Reset(nullptr);
            if (!directory.empty()) {
                std::error_code error;
                std::filesystem::remove_all(directory, error);
                EXPECT_FALSE(error) << error.message();
            }
        }
        bool Init()
        {
            if (!AssetManager::Get()->ResetRuntimeState()) {
                return false;
            }
            std::error_code error;
            const auto      temporary = std::filesystem::temp_directory_path(error);
            if (error) {
                return false;
            }
            directory = temporary / ("sky-audio-cook-" + Uuid::Create().ToString());
            files     = new AudioCookFileSystem(FilePath(directory));
            AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(files, bundle));
            return true;
        }
        AssetBuildRequest Request(std::span<const uint8_t> source) const
        {
            AssetBuildRequest request;
            request.bundle          = bundle;
            request.target          = bundle;
            request.assetInfo       = new AssetSourceInfo;
            request.assetInfo->uuid = id;
            request.assetInfo->path = "tone.wav";
            request.assetInfo->ext  = ".wav";
            request.file            = files->CreateOrOpenFile("tone.wav");
            if (request.file) {
                const auto output = request.file->WriteAsArchive();
                if (output) {
                    EXPECT_TRUE(output->SaveRaw(reinterpret_cast<const char *>(source.data()), source.size()));
                    output->Flush();
                } else {
                    ADD_FAILURE() << "Could not open audio source output";
                }
            }
            return request;
        }

        std::filesystem::path           directory;
        CounterPtr<AudioCookFileSystem> files;
        const std::string               bundle = Uuid::Create().ToString();
        const Uuid                      id     = Uuid::Create();
    };

    std::vector<uint8_t> MakePcmWav()
    {
        constexpr uint32_t   sampleRate = 8000;
        constexpr uint32_t   frameCount = 800;
        constexpr uint32_t   dataSize   = frameCount * sizeof(int16_t);
        std::vector<uint8_t> data(44 + dataSize, 0);
        std::memcpy(data.data(), "RIFF", 4);
        std::memcpy(data.data() + 8, "WAVEfmt ", 8);
        std::memcpy(data.data() + 36, "data", 4);
        const auto write = [&data](size_t offset, uint32_t value, size_t size) {
            for (size_t index = 0; index < size; ++index) {
                data[offset + index] = static_cast<uint8_t>(value >> (8 * index));
            }
        };
        write(4, 36 + dataSize, 4);
        write(16, 16, 4);
        write(20, 1, 2);
        write(22, 1, 2);
        write(24, sampleRate, 4);
        write(28, sampleRate * sizeof(int16_t), 4);
        write(32, sizeof(int16_t), 2);
        write(34, 16, 2);
        write(40, dataSize, 4);
        return data;
    }

    void ExpectNoPlaybackSession(const AudioCookSession &session)
    {
        EXPECT_FALSE(session.manager.IsModuleInitialized("Audio.World"));
        EXPECT_FALSE(session.manager.IsModuleInitialized("AudioModule"));
        EXPECT_FALSE(AudioRegistry::Get()->HasBackend());
        EXPECT_EQ(AudioRegistry::Get()->GetEngine(), nullptr);
    }
} // namespace

TEST(AudioBuilderTest, MetadataAloneSupportsAssetsAndSessionRestart)
{
    for (uint32_t iteration = 0; iteration < 2; ++iteration) {
        AudioCookSession session;
        ASSERT_TRUE(session.Start(true, false));
        const auto asset = AssetManager::Get()->CreateBuildAsset(Uuid::Create(), Name("AudioClip"));
        ASSERT_NE(asset, nullptr);
        EXPECT_EQ(asset->GetType(), Name("AudioClip"));
        ExpectNoPlaybackSession(session);
    }
}

TEST(AudioBuilderTest, MissingActiveMetadataRejectsBuilderSession)
{
    AudioCookSession session;
    EXPECT_FALSE(session.Start(false, true));
    EXPECT_FALSE(session.manager.IsModuleInitialized("SkyAudio.Builder"));
    ExpectNoPlaybackSession(session);
}

TEST(AudioBuilderTest, CooksAndReloadsWavWithMetadataAndDecoderOnly)
{
    for (uint32_t iteration = 0; iteration < 2; ++iteration) {
        AudioCookSession session;
        ASSERT_TRUE(session.Start());
        AudioCookProducts products;
        ASSERT_TRUE(products.Init());
        auto *builder = AssetBuilderManager::Get()->QueryBuilder(".wav");
        ASSERT_NE(builder, nullptr);
        const auto       source  = MakePcmWav();
        const auto       request = products.Request(source);
        AssetBuildResult result{};
        builder->Request(request, result);
        ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
        AssetProductInspection inspection;
        ASSERT_TRUE(AssetManager::Get()->InspectProduct(products.id, products.bundle, inspection));
        EXPECT_EQ(inspection.type, "AudioClip");
        ASSERT_NE(inspection.payload, nullptr);
        BinaryInputArchive archive(*inspection.payload);
        AudioClipData      cooked;
        cooked.Load(archive);
        ASSERT_TRUE(archive.IsValid());
        EXPECT_EQ(cooked.rawData.storage, source);
        EXPECT_EQ(cooked.desc.channels, 1U);
        EXPECT_EQ(cooked.desc.sampleRate, 8000U);
        EXPECT_FLOAT_EQ(cooked.desc.duration, 0.1f);
        EXPECT_EQ(cooked.desc.source, "tone.wav");
        EXPECT_EQ(cooked.desc.defaultBus, audio::SFX_BUS);
        EXPECT_EQ(cooked.desc.loadMode, AudioLoadMode::InMemory);
        EXPECT_FALSE(cooked.desc.loop);
        const auto loaded = AssetManager::Get()->LoadAsset<AudioClip>(products.id, AssetLoadPolicy::ProductsOnly);
        ASSERT_NE(loaded, nullptr);
        loaded->BlockUntilLoaded();
        ASSERT_TRUE(loaded->IsLoaded());
        EXPECT_EQ(loaded->Data().rawData.storage, source);
        ExpectNoPlaybackSession(session);
    }
}

TEST(AudioBuilderTest, FailedCookPreservesPublishedClipWithoutDevice)
{
    AudioCookSession session;
    ASSERT_TRUE(session.Start());
    AudioCookProducts products;
    ASSERT_TRUE(products.Init());
    auto *builder = AssetBuilderManager::Get()->QueryBuilder(".wav");
    ASSERT_NE(builder, nullptr);
    const auto       source = MakePcmWav();
    AssetBuildResult result{};
    builder->Request(products.Request(source), result);
    ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
    const auto original = AssetManager::Get()->LoadAsset<AudioClip>(products.id, AssetLoadPolicy::ProductsOnly);
    ASSERT_NE(original, nullptr);
    original->BlockUntilLoaded();
    ASSERT_TRUE(original->IsLoaded());
    const auto revision = original->GetRevision();

    const std::vector<uint8_t> invalid{1, 2, 3, 4};
    builder->Request(products.Request(invalid), result);
    EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
    EXPECT_EQ(AssetManager::Get()->LoadAsset<AudioClip>(products.id).get(), original.get());
    builder->Request(AssetBuildRequest{}, result);
    EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
    EXPECT_FALSE(result.error.empty());

    products.files->failCommit = true;
    builder->Request(products.Request(source), result);
    EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
    EXPECT_NE(result.error.find("publish"), std::string::npos);
    EXPECT_EQ(AssetManager::Get()->LoadAsset<AudioClip>(products.id).get(), original.get());
    EXPECT_EQ(original->GetRevision(), revision);
    EXPECT_EQ(original->Data().rawData.storage, source);
    ExpectNoPlaybackSession(session);
}
