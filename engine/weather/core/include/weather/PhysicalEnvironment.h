//
// Created on 2026/11/11.
//
#pragma once
#include <weather/WeatherSnapshot.h>
namespace sky::weather {
    struct PhysicalEnvironmentLimits {
        static constexpr uint32_t ANALYTIC_SAMPLES           = 0;
        static constexpr uint32_t MIN_VOLUME_SAMPLES         = 8;
        static constexpr uint32_t MAX_VOLUME_SAMPLES         = 96;
        static constexpr uint32_t MIN_LIGHT_SAMPLES          = 1;
        static constexpr uint32_t MAX_LIGHT_SAMPLES          = 16;
        static constexpr float    MAX_ATMOSPHERE_DENSITY     = 100.f;
        static constexpr float    MAX_ATMOSPHERE_COEFFICIENT = 0.01f;
        static constexpr float    MIN_SCATTERING_HEIGHT      = 1.f;
        static constexpr float    MAX_SCATTERING_HEIGHT      = 100000.f;
        static constexpr float    MAX_ANISOTROPY             = 0.95f;
        static constexpr float    MIN_PLANET_RADIUS          = 100000.f;
        static constexpr float    MAX_PLANET_RADIUS          = 10000000.f;
        static constexpr float    MIN_ATMOSPHERE_HEIGHT      = 1000.f;
        static constexpr float    MAX_ATMOSPHERE_HEIGHT      = 200000.f;
        static constexpr float    MIN_FOG_NOISE_SCALE        = 1.f;
        static constexpr float    MAX_FOG_NOISE_SCALE        = 100000.f;
        static constexpr float    MIN_CLOUD_THICKNESS        = 1.f;
        static constexpr float    MAX_CLOUD_THICKNESS        = 100000.f;
        static constexpr float    MAX_CLOUD_EXTINCTION       = 1.f;
        static constexpr float    MAX_AMBIENT                = 100.f;
    };

    struct PhysicalEnvironmentSettings {
        uint32_t steps             = 0;
        uint32_t lightSteps        = 4;
        float    atmosphereDensity = 1.f;
        Vector3  rayleigh{0.0000058f, 0.0000135f, 0.0000331f};
        float    rayleighHeight   = 8000.f;
        float    mieScattering    = 0.000003f;
        float    mieAbsorption    = 0.000001f;
        float    mieHeight        = 1200.f;
        float    mieAnisotropy    = 0.8f;
        float    planetRadius     = 6360000.f;
        float    atmosphereHeight = 80000.f;
        float    fogAlbedo        = 0.9f;
        float    fogAnisotropy    = 0.f;
        float    fogNoise         = 0.f;
        float    fogNoiseScale    = 500.f;
        float    cloudThickness   = 1000.f;
        float    cloudExtinction  = 0.002f;
        float    cloudAlbedo      = 0.95f;
        float    cloudAnisotropy  = 0.7f;
        float    ambient          = 0.1f;
        bool     volumetricFog    = false;
    };
    WeatherStatus ValidatePhysicalEnvironment(const PhysicalEnvironmentSettings &);
} // namespace sky::weather
