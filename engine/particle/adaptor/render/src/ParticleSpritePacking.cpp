#include <particle/render/ParticleSpritePacking.h>

namespace sky::particle {
    ParticleSpriteInstance PackParticleSpriteInstance(const ParticleRenderInstance &particle)
    {
        return {{particle.position.x, particle.position.y, particle.position.z, particle.size},
                particle.color,
                {particle.rotation, particle.stretch.x, particle.stretch.y, particle.stretch.z},
                {particle.subU, particle.subV, particle.subWidth, particle.subHeight}};
    }
} // namespace sky::particle
