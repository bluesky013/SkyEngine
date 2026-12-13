//
// Created on 2026/11/26.
//

#pragma once

#include <audio/AudioClipAsset.h>

namespace sky {
    CounterPtr<AudioClip> CreateAudioClipFromAsset(const AudioClipAssetPtr &asset);
} // namespace sky
