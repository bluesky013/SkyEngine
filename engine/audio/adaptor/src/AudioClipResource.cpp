//
// Created on 2026/11/26.
//

#include <audio/AudioClipResource.h>

#include <audio/AudioRegistry.h>
#include <core/logger/Logger.h>

static const char *TAG = "AudioClipResource";

namespace sky {
    CounterPtr<AudioClip> CreateAudioClipFromAsset(const AudioClipAssetPtr &asset)
    {
        if (asset == nullptr) {
            return {};
        }
        return asset->GetOrCreateResource([](Asset<AudioClip> &inAsset) -> CounterPtr<AudioClip> {
            const auto &data = inAsset.Data();
            auto       *clip = AudioRegistry::Get()->CreateClip(data.desc);
            if (clip == nullptr) {
                LOG_W(TAG, "No audio backend, clip asset stays silent.");
                return {};
            }
            clip->SetEncodedData(data.rawData.storage);
            if (!clip->Load()) {
                LOG_W(TAG, "Failed to load audio clip: %s", data.desc.source.c_str());
                delete clip;
                return {};
            }
            return CounterPtr<AudioClip>(clip);
        });
    }
} // namespace sky
