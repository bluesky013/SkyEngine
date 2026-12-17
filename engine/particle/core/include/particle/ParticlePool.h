#pragma once

#include <particle/ParticleState.h>
#include <particle/ParticleTypes.h>

#include <cstdint>
#include <vector>

namespace sky::particle {

    // Pure mutable CPU emitter control state; contains no simulation logic.
    struct EmitterRuntimeState {
        float                         emitterAge     = 0.f;
        uint32_t                      loopIndex      = 0u;
        float                         delayRemaining = 0.f;
        float                         spawnCarry     = 0.f;
        float                         distanceCarry  = 0.f;
        std::vector<float>            burstNextTime;
        std::vector<uint32_t>         burstFiredCycles;
        ParticleEmitterLifecycleState lifecycleState  = ParticleEmitterLifecycleState::ACTIVE;
        Vector3                       prevWorldPos{0.f, 0.f, 0.f};
        bool                          hasPrevWorldPos = false;
        uint32_t                      rngState        = 1u;
        uint32_t                      frameCounter    = 0u;
        uint64_t                      totalSpawned    = 0u;
        bool                          resetRequested  = true;
        bool                          initialized     = false;
    };

    // Pure mutable SoA particle pool; mirrors ParticleState attributes for cache/SIMD efficiency.
    struct CpuParticlePool {
        uint32_t              capacity   = 0u;
        uint32_t              aliveCount = 0u;
        std::vector<Vector3>  positions;
        std::vector<float>    ages;
        std::vector<Vector3>  velocities;
        std::vector<float>    lifetimes;
        std::vector<Color>    colors;
        std::vector<float>    sizes;
        std::vector<float>    rotations;
        std::vector<float>    angularVelocities;
        std::vector<float>    subUvs;
        std::vector<Vector2>  initialSizes;
        std::vector<float>    invMasses;
        std::vector<float>    custom0s;
        std::vector<uint32_t> seeds;
        std::vector<uint32_t> initialColorsPacked;
        std::vector<uint32_t> flags;
        std::vector<float>    custom1s;

        std::vector<uint32_t> alive;
        std::vector<uint32_t> freeList;
        std::vector<uint8_t>  active;

        bool          Init(uint32_t inCapacity);
        void          Reset();
        bool          AllocateSlot(uint32_t &outSlot);
        void          Kill(uint32_t slot);
        void          KillAliveIndex(size_t index);
        void          KillExcess(uint32_t maximum);
        bool          Alive(uint32_t slot) const noexcept;
        ParticleState ReadSlot(uint32_t slot) const noexcept;
        void          WriteSlot(uint32_t slot, const ParticleState &state) noexcept;
    };

} // namespace sky::particle
