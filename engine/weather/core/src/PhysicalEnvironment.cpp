//
// Created on 2026/11/11.
//
#include <weather/PhysicalEnvironment.h>

#include <cmath>
namespace sky::weather {
    WeatherStatus ValidatePhysicalEnvironment(const PhysicalEnvironmentSettings &s)
    {
        const auto range = [](float v, float a, float b) { return std::isfinite(v) && v >= a && v <= b; };
        if ((s.steps != PhysicalEnvironmentLimits::ANALYTIC_SAMPLES &&
             (s.steps < PhysicalEnvironmentLimits::MIN_VOLUME_SAMPLES || s.steps > PhysicalEnvironmentLimits::MAX_VOLUME_SAMPLES)) ||
            s.lightSteps < PhysicalEnvironmentLimits::MIN_LIGHT_SAMPLES || s.lightSteps > PhysicalEnvironmentLimits::MAX_LIGHT_SAMPLES ||
            !range(s.atmosphereDensity, 0.f, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_DENSITY) ||
            !range(s.rayleigh.x, 0.f, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_COEFFICIENT) ||
            !range(s.rayleigh.y, 0.f, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_COEFFICIENT) ||
            !range(s.rayleigh.z, 0.f, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_COEFFICIENT) ||
            !range(s.rayleighHeight, PhysicalEnvironmentLimits::MIN_SCATTERING_HEIGHT, PhysicalEnvironmentLimits::MAX_SCATTERING_HEIGHT) ||
            !range(s.mieScattering, 0.f, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_COEFFICIENT) ||
            !range(s.mieAbsorption, 0.f, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_COEFFICIENT) ||
            !range(s.mieHeight, PhysicalEnvironmentLimits::MIN_SCATTERING_HEIGHT, PhysicalEnvironmentLimits::MAX_SCATTERING_HEIGHT) ||
            !range(s.mieAnisotropy, -PhysicalEnvironmentLimits::MAX_ANISOTROPY, PhysicalEnvironmentLimits::MAX_ANISOTROPY) ||
            !range(s.planetRadius, PhysicalEnvironmentLimits::MIN_PLANET_RADIUS, PhysicalEnvironmentLimits::MAX_PLANET_RADIUS) ||
            !range(s.atmosphereHeight, PhysicalEnvironmentLimits::MIN_ATMOSPHERE_HEIGHT, PhysicalEnvironmentLimits::MAX_ATMOSPHERE_HEIGHT) ||
            !range(s.fogAlbedo, 0.f, 1.f) ||
            !range(s.fogAnisotropy, -PhysicalEnvironmentLimits::MAX_ANISOTROPY, PhysicalEnvironmentLimits::MAX_ANISOTROPY) ||
            !range(s.fogNoise, 0.f, 1.f) ||
            !range(s.fogNoiseScale, PhysicalEnvironmentLimits::MIN_FOG_NOISE_SCALE, PhysicalEnvironmentLimits::MAX_FOG_NOISE_SCALE) ||
            !range(s.cloudThickness, PhysicalEnvironmentLimits::MIN_CLOUD_THICKNESS, PhysicalEnvironmentLimits::MAX_CLOUD_THICKNESS) ||
            !range(s.cloudExtinction, 0.f, PhysicalEnvironmentLimits::MAX_CLOUD_EXTINCTION) || !range(s.cloudAlbedo, 0.f, 1.f) ||
            !range(s.cloudAnisotropy, -PhysicalEnvironmentLimits::MAX_ANISOTROPY, PhysicalEnvironmentLimits::MAX_ANISOTROPY) ||
            !range(s.ambient, 0.f, PhysicalEnvironmentLimits::MAX_AMBIENT))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid physical environment or sample budget"};
        return {};
    }
} // namespace sky::weather
