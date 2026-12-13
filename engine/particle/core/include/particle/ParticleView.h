#pragma once

#include <core/math/Vector3.h>
#include <core/util/Uuid.h>
#include <cstdint>
#include <vector>

namespace sky::particle {

    inline constexpr uint32_t MAX_PARTICLE_VIEWS_PER_WORLD = 16;

    struct ParticleViewInfo {
        Vector3 position{};
        bool    valid = false;
        Uuid    id;
    };

    class IParticleViewProvider {
    public:
        virtual ~IParticleViewProvider()                                                               = default;
        virtual bool                          GetView(const Uuid &world, ParticleViewInfo &view) const = 0;
        virtual std::vector<ParticleViewInfo> GetViews(const Uuid &world) const
        {
            ParticleViewInfo view;
            return GetView(world, view) ? std::vector<ParticleViewInfo>{view} : std::vector<ParticleViewInfo>{};
        }
    };

} // namespace sky::particle
