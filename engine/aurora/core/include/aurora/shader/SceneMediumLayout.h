//
// Created on 2026/11/17.
//
#pragma once

#include <cstdint>

namespace sky::aurora {
    inline constexpr uint32_t SCENE_MEDIUM_RAYLEIGH_SLOT         = 0;
    inline constexpr uint32_t SCENE_MEDIUM_MIE_SLOT              = 1;
    inline constexpr uint32_t SCENE_MEDIUM_ATMOSPHERE_SLOT       = 2;
    inline constexpr uint32_t SCENE_MEDIUM_FOG_SCATTERING_SLOT   = 3;
    inline constexpr uint32_t SCENE_MEDIUM_CLOUD_LAYER_SLOT      = 4;
    inline constexpr uint32_t SCENE_MEDIUM_CLOUD_SCATTERING_SLOT = 5;
    inline constexpr uint32_t SCENE_MEDIUM_CLOUD_MOTION_SLOT     = 6;
    inline constexpr uint32_t SCENE_MEDIUM_SUN_DIRECTION_SLOT    = 7;
    inline constexpr uint32_t SCENE_MEDIUM_SUN_RADIANCE_SLOT     = 8;
    inline constexpr uint32_t SCENE_MEDIUM_MOON_DIRECTION_SLOT   = 9;
    inline constexpr uint32_t SCENE_MEDIUM_MOON_RADIANCE_SLOT    = 10;
    inline constexpr uint32_t SCENE_MEDIUM_HEIGHT_FOG_SLOT       = 11;
    inline constexpr uint32_t SCENE_MEDIUM_FOG_COLOR_SLOT        = 12;
    inline constexpr uint32_t SCENE_MEDIUM_CLOUD_COLOR_SLOT      = 13;
    inline constexpr uint32_t SCENE_MEDIUM_SKY_RADIANCE_SLOT     = 14;
    inline constexpr uint32_t SCENE_MEDIUM_LIGHTING_CACHE_SLOT   = 15;
    inline constexpr uint32_t SCENE_MEDIUM_VECTOR_COUNT          = 16;
    inline constexpr uint32_t SCENE_MEDIUM_CLOUD_MOTION_PERIOD   = 4096;
    inline constexpr uint32_t CLOUD_SCATTERING_MAX_OPTICAL_DEPTH = 160;
} // namespace sky::aurora
