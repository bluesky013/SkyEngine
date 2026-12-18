//
// Created on 2026/11/26.
//

#pragma once

#include <aurora/renderer/RendererTypes.h>
#include <core/math/Vector3.h>
#include <cstdint>
#include <variant>

namespace sky::aurora {

    struct ShaderReflection;
    struct RenderMaterialData;

    uint32_t GetSceneMaterialResourceSet();
    bool     MatchesSceneSkinningPalette(const ShaderReflection &reflection, bool skeletal);
    bool     MatchesSceneInstanceBuffer(const ShaderReflection &reflection, bool instanced);
    std::variant<RendererError, Vector3> ResolveSceneGiDiffuse(const RenderMaterialData &material);

} // namespace sky::aurora
