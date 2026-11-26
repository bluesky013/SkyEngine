//
// Created on 2026/11/26.
//

#pragma once

#include <audio/AudioTypes.h>
#include <core/util/Uuid.h>

#include <string>

namespace sky {

    struct AudioSourceData {
        Uuid        clip;
        float       volume       = 1.f;
        float       pitch        = 1.f;
        bool        loop         = false;
        bool        playOnStart  = true;
        float       spatialBlend = 1.f;
        float       minDistance  = 1.f;
        float       maxDistance  = 50.f;
        std::string bus          = audio::SFX_BUS;
    };

    struct AudioListenerData {
        bool active = true;
    };

} // namespace sky
