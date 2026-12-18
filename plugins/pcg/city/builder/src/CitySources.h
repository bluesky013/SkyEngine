//
// Created on 2026/12/02.
//

#pragma once

#include "CityJson.h"
#include <framework/asset/SourceGroup.h>
#include <pcg/city/assets/CityLayoutAssets.h>
#include <pcg/city/builder/CityBuilder.h>

namespace sky::pcg::city {
    struct SourceDocuments {
        struct ModuleMeasure {
            std::string uuid, source;
            uint64_t    triangles = 0, bytes = 0;
        };
        rapidjson::Document                  recipe, profile, appearance, integration, worldTemplate, manifest, materials;
        std::map<std::string, ModuleMeasure> modules;
        std::string                          sourcePrefix, worldFile;
        Uuid                                 nameSpace;
    };
    bool          UuidText(std::string_view text);
    bool          DigestBytes(std::span<const uint8_t> bytes, std::string &output);
    bool          DigestJson(const json::Value &value, std::string &output);
    json::Value   LayoutJson(const v2::Layout &layout, const v2::BuildingLayout &buildings, json::Allocator &allocator);
    ProductStatus EncodeLayoutSources(const CityInputs             &limits,
                                      const v2::Assembly           &assembly,
                                      SourceDocuments              &docs,
                                      std::vector<SourceGroupFile> &files,
                                      CityBuildReport              &report);
} // namespace sky::pcg::city
