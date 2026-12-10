//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/renderer/IRenderFeature.h>

namespace sky::aurora {
    class PassResourceBindings;
    std::variant<FrameError, ShaderReflection> SceneMaterialSchema(const Shader &, const RenderMaterialParameters &);
    FrameOperationResult                       BindSceneMaterial(FrameGraphBuildContext &, const RenderMaterialParameters &, PassResourceBindings &);
} // namespace sky::aurora
