//
// Created on 2026/09/21.
//

#include "AudioDecoder.h"
#include <audio/AudioTypes.h>

// Private decoder symbols keep offline cook independent from device APIs and static backend linkage.
#define MA_API static
#define MA_NO_DEVICE_IO
#define MA_NO_ENGINE
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
// This upstream global bypasses MA_API; isolate it from the device implementation too.
#define ma_atomic_global_lock sky_audio_decoder_atomic_global_lock
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
#undef ma_atomic_global_lock

namespace sky::builder {
    bool DecodeAudioClipMetadata(std::span<const uint8_t> bytes, AudioClipDesc &desc)
    {
        const auto config = ma_decoder_config_init(ma_format_f32, 0, 0);
        ma_decoder decoder;
        if (ma_decoder_init_memory(bytes.data(), bytes.size(), &config, &decoder) != MA_SUCCESS) {
            return false;
        }
        ma_uint64  length = 0;
        const bool valid =
            ma_decoder_get_length_in_pcm_frames(&decoder, &length) == MA_SUCCESS && decoder.outputSampleRate != 0 && decoder.outputChannels != 0;
        if (valid) {
            desc.sampleRate = decoder.outputSampleRate;
            desc.channels   = decoder.outputChannels;
            desc.duration   = static_cast<float>(length) / static_cast<float>(decoder.outputSampleRate);
        }
        ma_decoder_uninit(&decoder);
        return valid;
    }
} // namespace sky::builder
