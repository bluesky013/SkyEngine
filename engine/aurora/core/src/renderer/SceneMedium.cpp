//
// Created on 2026/11/10.
//
#include <aurora/renderer/SceneMedium.h>

#include <algorithm>
#include <cmath>

namespace sky::aurora {
    PackedSceneMedium PackSceneMedium(const SceneHeightFog &f)
    {
        const auto       &v = f.volume;
        PackedSceneMedium packed{};
        packed[SCENE_MEDIUM_RAYLEIGH_SLOT]   = {v.rayleigh.x, v.rayleigh.y, v.rayleigh.z, v.rayleighHeight};
        packed[SCENE_MEDIUM_MIE_SLOT]        = {v.mieScattering, v.mieAbsorption, v.mieHeight, v.mieAnisotropy};
        packed[SCENE_MEDIUM_ATMOSPHERE_SLOT] = {v.planetRadius, v.atmosphereHeight, static_cast<float>(v.steps), static_cast<float>(v.lightSteps)};
        packed[SCENE_MEDIUM_FOG_SCATTERING_SLOT]   = {v.fogAlbedo, v.fogAnisotropy, v.fogNoise, 1.f / v.fogNoiseScale};
        packed[SCENE_MEDIUM_CLOUD_LAYER_SLOT]      = {v.cloudBase, v.cloudThickness, 1.f / v.cloudScale, v.cloudCoverage};
        packed[SCENE_MEDIUM_CLOUD_SCATTERING_SLOT] = {v.cloudExtinction, v.cloudAlbedo, v.cloudAnisotropy, v.cloudEdge};
        packed[SCENE_MEDIUM_CLOUD_MOTION_SLOT]     = {v.cloudOffset.x, v.cloudOffset.y, v.ambient, v.cloudMultipleScattering ? 1.f : 0.f};
        packed[SCENE_MEDIUM_SUN_DIRECTION_SLOT]    = {v.sunDirection.x, v.sunDirection.y, v.sunDirection.z, v.groundAlbedo.x};
        packed[SCENE_MEDIUM_SUN_RADIANCE_SLOT]     = {v.sunRadiance.x, v.sunRadiance.y, v.sunRadiance.z, v.groundAlbedo.y};
        packed[SCENE_MEDIUM_MOON_DIRECTION_SLOT]   = {v.moonDirection.x, v.moonDirection.y, v.moonDirection.z, v.groundAlbedo.z};
        packed[SCENE_MEDIUM_MOON_RADIANCE_SLOT]    = {v.moonRadiance.x, v.moonRadiance.y, v.moonRadiance.z, v.volumetricFog ? 1.f : 0.f};
        packed[SCENE_MEDIUM_HEIGHT_FOG_SLOT]       = {f.extinction, f.baseHeight, 1.f / f.scaleHeight, f.maxDistance};
        packed[SCENE_MEDIUM_FOG_COLOR_SLOT]        = {f.color.x, f.color.y, f.color.z, f.directionalExponent};
        packed[SCENE_MEDIUM_CLOUD_COLOR_SLOT]      = {v.cloudColor.x, v.cloudColor.y, v.cloudColor.z, f.directionalStartDistance};
        packed[SCENE_MEDIUM_SKY_RADIANCE_SLOT]     = {v.skyRadiance.x, v.skyRadiance.y, v.skyRadiance.z, v.atmosphereMultipleScattering ? 1.f : 0.f};
        packed[SCENE_MEDIUM_LIGHTING_CACHE_SLOT]   = {v.cachedLighting ? 1.f : 0.f, v.lightingCacheOrigin.x, v.lightingCacheOrigin.y,
                                                    v.lightingCacheOrigin.z};
        return packed;
    }
    std::optional<RendererError> ValidateSceneHeightFog(const SceneHeightFog &v)
    {
        constexpr float cloudMotionPeriod = SCENE_MEDIUM_CLOUD_MOTION_PERIOD;
        const auto      range             = [](float x, float a, float b) { return std::isfinite(x) && x >= a && x <= b; };
        if (!range(v.extinction, 0.f, 1000.f) || !range(v.baseHeight, -1.e6f, 1.e6f) || !range(v.scaleHeight, 0.01f, 1.e6f) ||
            !range(v.maxDistance, 1.f, 1.e7f) || !range(v.directionalExponent, 0.01f, 100.f) || !range(v.directionalStartDistance, 0.f, 1.e7f) ||
            !range(v.color.x, 0.f, 1000.f) || !range(v.color.y, 0.f, 1000.f) || !range(v.color.z, 0.f, 1000.f))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid analytic scene medium"};
        const auto &p         = v.volume;
        const auto  color     = [&](const Vector3 &x, float max) { return range(x.x, 0.f, max) && range(x.y, 0.f, max) && range(x.z, 0.f, max); };
        const auto  direction = [&](const Vector3 &x) { return range(x.Dot(x), 0.999f, 1.001f); };
        if ((p.steps != 0 && (p.steps < 8 || p.steps > 96)) || p.lightSteps < 1 || p.lightSteps > 16 || !color(p.rayleigh, 1.f) ||
            !range(p.rayleighHeight, 1.f, 100000.f) || !range(p.mieScattering, 0.f, 1.f) || !range(p.mieAbsorption, 0.f, 1.f) ||
            !range(p.mieHeight, 1.f, 100000.f) || !range(p.mieAnisotropy, -0.95f, 0.95f) || !range(p.planetRadius, 100000.f, 10000000.f) ||
            !range(p.atmosphereHeight, 1000.f, 200000.f) || !range(p.fogAlbedo, 0.f, 1.f) || !range(p.fogAnisotropy, -0.95f, 0.95f) ||
            !range(p.fogNoise, 0.f, 1.f) || !range(p.fogNoiseScale, 1.f, 100000.f) || !range(p.cloudBase, -1e6f, 1e6f) ||
            !range(p.cloudThickness, 1.f, 100000.f) || !range(p.cloudScale, 1.f, 1e7f) || !range(p.cloudCoverage, 0.f, 1.f) ||
            !range(p.cloudEdge, 0.001f, 1.f) || !range(p.cloudExtinction, 0.f, 1.f) || !range(p.cloudAlbedo, 0.f, 1.f) ||
            !range(p.cloudAnisotropy, -0.95f, 0.95f) || !range(p.ambient, 0.f, 100.f) ||
            !range(p.cloudOffset.x, -cloudMotionPeriod, cloudMotionPeriod) || !range(p.cloudOffset.y, -cloudMotionPeriod, cloudMotionPeriod) ||
            !direction(p.sunDirection) || !direction(p.moonDirection) || !color(p.cloudColor, p.steps ? 1.f : 1000.f) ||
            (p.steps && !color(v.color, 1.f)) || !color(p.sunRadiance, 2000.f) || !color(p.moonRadiance, 2000.f) || !color(p.skyRadiance, 1.e6f) ||
            !color(p.groundAlbedo, 1.f))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid scene volume"};
        return {};
    }

    namespace {
        double SphereExit(const SceneVolume &v, const Vector3 &point, const Vector3 &direction)
        {
            const double b = double(point.x) * direction.x + (double(point.y) + v.planetRadius) * direction.y + double(point.z) * direction.z;
            const double c = double(point.x) * point.x + double(point.z) * point.z +
                             (double(point.y) - v.atmosphereHeight) * (2.0 * v.planetRadius + point.y + v.atmosphereHeight);
            return std::max(0.0, -b + std::sqrt(std::max(0.0, b * b - c)));
        }
        Vector3 AirExtinction(const SceneVolume &v, const Vector3 &point, Vector3 &rayleigh, float &mie)
        {
            const double height = (double(point.x) * point.x + double(point.z) * point.z + double(point.y) * (2.0 * v.planetRadius + point.y)) /
                                  (std::sqrt(double(point.x) * point.x + double(point.z) * point.z +
                                             (double(point.y) + v.planetRadius) * (double(point.y) + v.planetRadius)) +
                                   v.planetRadius);
            const float air     = height >= 0.0 && height <= v.atmosphereHeight ? 1.f : 0.f;
            rayleigh            = v.rayleigh * (std::exp(-std::max(0.0, height) / v.rayleighHeight) * air);
            const float density = std::exp(-std::max(0.0, height) / v.mieHeight) * air;
            mie                 = v.mieScattering * density;
            return rayleigh + Vector3{(v.mieScattering + v.mieAbsorption) * density};
        }
        Vector3 AirTransmission(const SceneVolume &v, const Vector3 &point, const Vector3 &direction)
        {
            const double b = double(point.x) * direction.x + (double(point.y) + v.planetRadius) * direction.y + double(point.z) * direction.z;
            const double c = double(point.x) * point.x + double(point.z) * point.z + double(point.y) * (2.0 * v.planetRadius + point.y);
            if (b < 0.0 && b * b >= c)
                return {};
            const double length = SphereExit(v, point, direction);
            Vector3      optical{};
            for (uint32_t i = 0; i < 12; ++i) {
                const double a = double(i) / 12, b = double(i + 1) / 12;
                const float  begin = length * a * a, end = length * b * b;
                Vector3      rayleigh;
                float        mie;
                optical += AirExtinction(v, point + direction * ((begin + end) * 0.5f), rayleigh, mie) * (end - begin);
            }
            return {std::exp(-std::min(optical.x, 80.f)), std::exp(-std::min(optical.y, 80.f)), std::exp(-std::min(optical.z, 80.f))};
        }
    } // namespace

    Vector3 EvaluateSceneSkyRadiance(const SceneHeightFog &medium, const Vector3 &position)
    {
        const auto &v = medium.volume;
        if (!v.steps || (v.rayleigh.Dot(v.rayleigh) == 0.f && v.mieScattering == 0.f) ||
            (v.sunRadiance.Dot(v.sunRadiance) == 0.f && v.moonRadiance.Dot(v.moonRadiance) == 0.f))
            return {};
        const Vector3 origin{position.x, std::max(position.y, 0.f), position.z};
        Vector3       result{};
        for (uint32_t sample = 0; sample < 12; ++sample) {
            const float   y = std::sqrt((sample + 0.5f) / 12.f), radius = std::sqrt(1.f - y * y), phi = sample * 2.39996323f;
            const Vector3 direction{radius * std::cos(phi), y, radius * std::sin(phi)};
            const double  length = SphereExit(v, origin, direction);
            Vector3       transmission{1.f};
            for (uint32_t step = 0; step < 24; ++step) {
                const double  a = double(step) / 24, b = double(step + 1) / 24;
                const float   begin = length * a * a, end = length * b * b, dt = end - begin;
                const Vector3 point = origin + direction * ((begin + end) * 0.5f);
                Vector3       rayleigh;
                float         mie;
                const auto    extinction = AirExtinction(v, point, rayleigh, mie);
                Vector3       source{};
                for (uint32_t light = 0; light < 2; ++light) {
                    const auto &beam = light ? v.moonRadiance : v.sunRadiance;
                    if (beam.Dot(beam) == 0.f)
                        continue;
                    const auto &toLight = light ? v.moonDirection : v.sunDirection;
                    const float mu      = std::clamp(direction.Dot(toLight), -1.f, 1.f);
                    const float d       = std::max(0.0001f, 1.f + v.mieAnisotropy * v.mieAnisotropy - 2.f * v.mieAnisotropy * mu);
                    const float hg      = (1.f - v.mieAnisotropy * v.mieAnisotropy) / (12.5663706f * d * std::sqrt(d));
                    source += (rayleigh * (3.f * (1.f + mu * mu) / 50.2654825f) + Vector3{mie * hg}) * beam * AirTransmission(v, point, toLight);
                }
                for (uint32_t channel = 0; channel < 3; ++channel) {
                    const float optical = extinction[channel] * dt, t = std::exp(-std::min(optical, 80.f));
                    const float mean = optical < 0.0001f ? 1.f - optical * 0.5f : (1.f - t) / optical;
                    result[channel] += transmission[channel] * source[channel] * dt * mean / 12.f;
                    transmission[channel] *= t;
                }
            }
        }
        return result;
    }

    float HeightFogTransmittance(const SceneHeightFog &fog, const Vector3 &camera, const Vector3 &point)
    {
        const auto   delta  = point - camera;
        const double length = std::sqrt(double(delta.x) * delta.x + double(delta.y) * delta.y + double(delta.z) * delta.z);
        if (length == 0.0 || fog.extinction == 0.f)
            return 1.f;
        const double distance = std::min(length, double(fog.maxDistance));
        const double y0       = camera.y - double(fog.baseHeight);
        const double y1       = y0 + delta.y * distance / length;
        const double low = std::min(y0, y1), high = std::max(y0, y1);
        const double dh         = high - low;
        const auto   mean       = [](double x) { return x < 1.e-5 ? 1.0 - x * 0.5 + x * x / 6.0 : -std::expm1(-x) / x; };
        const double logOptical = std::log(fog.extinction) + std::log(distance) - low / fog.scaleHeight + std::log(mean(dh / fog.scaleHeight));
        return static_cast<float>(std::exp(-std::exp(std::min(std::log(80.0), logOptical))));
    }
} // namespace sky::aurora
