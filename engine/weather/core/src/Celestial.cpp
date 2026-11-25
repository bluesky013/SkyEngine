//
// Created on 2026/11/11.
//
#include <weather/Celestial.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <weather/WeatherTypes.h>
namespace sky::weather {
    namespace {
        bool Range(float v, float a, float b)
        {
            return std::isfinite(v) && v >= a && v <= b;
        }
        bool Color(const Vector3 &v, float maximum = CelestialLimits::MAX_COLOR)
        {
            return Range(v.x, 0.f, maximum) && Range(v.y, 0.f, maximum) && Range(v.z, 0.f, maximum);
        }
        Vector3 Beam(const Vector3 &color, float intensity, CelestialLightUnit unit)
        {
            const double luminance = double(color.x) * 0.2126 + double(color.y) * 0.7152 + double(color.z) * 0.0722;
            if (unit != CelestialLightUnit::LUX || luminance == 0)
                return color * intensity;
            return {static_cast<float>(double(color.x) / luminance * intensity), static_cast<float>(double(color.y) / luminance * intensity),
                    static_cast<float>(double(color.z) / luminance * intensity)};
        }
        bool Direction(const Vector3 &v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::abs(v.Dot(v) - 1.f) < 0.001f;
        }
    } // namespace
    WeatherStatus ValidateCelestial(const CelestialSettings &s)
    {
        const float maximum = s.unit == CelestialLightUnit::LUX ? CelestialLimits::MAX_ILLUMINANCE : CelestialLimits::MAX_LEGACY_RADIANCE;
        if (!Range(s.hour, 0.f, CelestialLimits::HOURS_PER_DAY) ||
            !Range(s.latitude, -CelestialLimits::MAX_LATITUDE, CelestialLimits::MAX_LATITUDE) ||
            !Range(s.declination, -CelestialLimits::MAX_DECLINATION, CelestialLimits::MAX_DECLINATION) || !Color(s.sunColor) || !Color(s.moonColor) ||
            s.unit >= CelestialLightUnit::END || !Range(s.sunIntensity, 0.f, maximum) || !Range(s.moonIntensity, 0.f, maximum) ||
            !Range(s.sunRadius, CelestialLimits::MIN_ANGULAR_RADIUS, CelestialLimits::MAX_ANGULAR_RADIUS) ||
            !Range(s.moonRadius, CelestialLimits::MIN_ANGULAR_RADIUS, CelestialLimits::MAX_ANGULAR_RADIUS))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid celestial authoring"};
        if (s.unit == CelestialLightUnit::LEGACY_RELATIVE && (s.sunColor.x * s.sunIntensity > CelestialLimits::MAX_LEGACY_RADIANCE ||
                                                              s.sunColor.y * s.sunIntensity > CelestialLimits::MAX_LEGACY_RADIANCE ||
                                                              s.sunColor.z * s.sunIntensity > CelestialLimits::MAX_LEGACY_RADIANCE ||
                                                              s.moonColor.x * s.moonIntensity > CelestialLimits::MAX_LEGACY_RADIANCE ||
                                                              s.moonColor.y * s.moonIntensity > CelestialLimits::MAX_LEGACY_RADIANCE ||
                                                              s.moonColor.z * s.moonIntensity > CelestialLimits::MAX_LEGACY_RADIANCE))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Celestial radiance exceeds the supported range"};
        return {};
    }
    WeatherStatus ValidateCelestialFrame(const CelestialFrame &f)
    {
        const float maximum = f.unit == CelestialLightUnit::LUX ? CelestialLimits::MAX_RGB_ILLUMINANCE : CelestialLimits::MAX_LEGACY_RADIANCE;
        if (f.unit >= CelestialLightUnit::END || !Direction(f.sunDirection) || !Direction(f.moonDirection) || !Color(f.sunRadiance, maximum) ||
            !Color(f.moonRadiance, maximum) || !Range(f.sunRadius, CelestialLimits::MIN_ANGULAR_RADIUS, CelestialLimits::MAX_ANGULAR_RADIUS) ||
            !Range(f.moonRadius, CelestialLimits::MIN_ANGULAR_RADIUS, CelestialLimits::MAX_ANGULAR_RADIUS))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid celestial frame"};
        return {};
    }
    WeatherResult<CelestialFrame> EvaluateCelestial(const CelestialSettings &s, const WeatherSnapshot *snapshot)
    {
        if (auto e = ValidateCelestial(s))
            return *e;
        double hour = s.hour;
        if (s.enabled && s.weatherClock && snapshot && !snapshot->stopped) {
            if (!std::isfinite(snapshot->daySeconds) || snapshot->daySeconds < WeatherLimits::MIN_DAY_SECONDS ||
                snapshot->daySeconds > WeatherLimits::MAX_DAY_SECONDS || !std::isfinite(snapshot->secondsWithinDay) ||
                snapshot->secondsWithinDay < 0.0 || snapshot->secondsWithinDay >= snapshot->daySeconds)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid celestial Weather day clock"};
            hour = CelestialLimits::HOURS_PER_DAY * snapshot->secondsWithinDay / snapshot->daySeconds;
        }
        constexpr float rad = std::numbers::pi_v<float> / 180.f;
        const float     h = static_cast<float>((hour - 12.0) * 15.0) * rad, lat = s.latitude * rad, dec = s.declination * rad;
        CelestialFrame  f;
        f.sunDirection        = {-std::cos(dec) * std::sin(h), std::sin(lat) * std::sin(dec) + std::cos(lat) * std::cos(dec) * std::cos(h),
                                 std::cos(lat) * std::sin(dec) - std::sin(lat) * std::cos(dec) * std::cos(h)};
        f.moonDirection       = f.sunDirection * -1.f;
        const auto visibility = [](float y) {
            const float t = std::clamp(y / 0.04f, 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        };
        if (s.enabled) {
            f.sunRadiance  = Beam(s.sunColor, s.sunIntensity * (s.unit == CelestialLightUnit::LUX ? 1.f : visibility(f.sunDirection.y)), s.unit);
            f.moonRadiance = Beam(s.moonColor, s.moonIntensity * (s.unit == CelestialLightUnit::LUX ? 1.f : visibility(f.moonDirection.y)), s.unit);
        }
        f.sunRadius  = s.sunRadius;
        f.moonRadius = s.moonRadius;
        f.unit       = s.unit;
        return f;
    }
} // namespace sky::weather
