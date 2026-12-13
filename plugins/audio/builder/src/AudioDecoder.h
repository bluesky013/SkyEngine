//
// Created on 2026/11/26.
//

#pragma once

#include <cstdint>
#include <span>

namespace sky {
    struct AudioClipDesc;
}

namespace sky::builder {
    bool DecodeAudioClipMetadata(std::span<const uint8_t> bytes, AudioClipDesc &desc);
}
