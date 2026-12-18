//
// Created on 2026/12/02.
//

#pragma once

#include <pcg/city/CityTypes.h>
#include <string_view>

namespace sky {
    class SerializationContext;
}
namespace sky::pcg::city {
    struct CityBuildDocument {
        uint32_t      schema = 2;
        std::string   recipe, profile, appearance, integration, worldTemplate, materialManifest, output;
        std::string   numericProfile;
        MaterialSlots materials;
    };
    bool DecodeBuildDocument(std::string_view text, CityBuildDocument &output, std::string &error);
    void RegisterCityAssets(SerializationContext *context);
} // namespace sky::pcg::city
