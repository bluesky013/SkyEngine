//
// Created on 2026/11/26.
//

#pragma once

#include <memory>

namespace sky {
    class AudioSystem;
    struct AudioWorldState;

    class AudioWorldHost {
    public:
        AudioWorldHost();
        ~AudioWorldHost();
        AudioWorldHost(const AudioWorldHost &)            = delete;
        AudioWorldHost &operator=(const AudioWorldHost &) = delete;

        std::unique_ptr<AudioSystem> CreateSystem();
        void                         Drain();

    private:
        std::shared_ptr<AudioWorldState> state;
    };
} // namespace sky
