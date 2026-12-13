//
// Created on 2026/11/10.
//

#pragma once

#include <weather/WeatherTypes.h>

namespace sky {
    class BinaryInputArchive;
    class BinaryOutputArchive;
    class SerializationContext;
} // namespace sky

namespace sky::weather {
    WeatherStatus SaveWeatherPreset(BinaryOutputArchive &, const WeatherState &);
    WeatherStatus LoadWeatherPreset(BinaryInputArchive &, WeatherState &out);
    WeatherStatus SaveWeatherCheckpoint(BinaryOutputArchive &, const WeatherCheckpoint &);
    WeatherStatus LoadWeatherCheckpoint(BinaryInputArchive &, WeatherCheckpoint &out);
    void          RegisterWeatherMetadata(SerializationContext *context);
} // namespace sky::weather
