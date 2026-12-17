#pragma once

#include <particle/ParticleCompiled.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sky::particle {

    struct ParticleSystemDesc;

    struct ParticleCompileDiagnostic {
        uint32_t      emitterIndex = 0u;
        ParticleStage stage        = ParticleStage::EMITTER_INIT;
        uint32_t      opIndex      = 0u;
        std::string   message;
    };

    struct ParticleCompileResult {
        bool                                   succeeded = false;
        CompiledParticleSystem                 system;
        std::vector<ParticleCompileDiagnostic> diagnostics;
    };

    ParticleCompileResult CompileParticleSystem(const ParticleSystemDesc &desc);

} // namespace sky::particle
