#include <particle/ParticlePool.h>

#include <algorithm>

namespace sky::particle {

    bool CpuParticlePool::Init(uint32_t inCapacity)
    {
        if (inCapacity == 0u || inCapacity > MAX_PARTICLE_CAPACITY)
            return false;
        capacity = inCapacity;
        positions.assign(capacity, Vector3{0.f, 0.f, 0.f});
        ages.assign(capacity, 0.f);
        velocities.assign(capacity, Vector3{0.f, 0.f, 0.f});
        lifetimes.assign(capacity, 1.f);
        colors.assign(capacity, Color{1.f, 1.f, 1.f, 1.f});
        sizes.assign(capacity, 1.f);
        rotations.assign(capacity, 0.f);
        angularVelocities.assign(capacity, 0.f);
        subUvs.assign(capacity, 0.f);
        initialSizes.assign(capacity, Vector2{1.f, 1.f});
        invMasses.assign(capacity, 1.f);
        custom0s.assign(capacity, 0.f);
        seeds.assign(capacity, 0u);
        initialColorsPacked.assign(capacity, 0xffffffffu);
        flags.assign(capacity, 0u);
        custom1s.assign(capacity, 0.f);
        active.assign(capacity, 0u);
        alive.clear();
        alive.reserve(capacity);
        freeList.resize(capacity);
        for (uint32_t i = 0; i < capacity; ++i)
            freeList[capacity - 1u - i] = i;
        aliveCount = 0u;
        return true;
    }

    void CpuParticlePool::Reset()
    {
        std::fill(active.begin(), active.end(), uint8_t{0});
        alive.clear();
        freeList.resize(capacity);
        for (uint32_t i = 0; i < capacity; ++i)
            freeList[capacity - 1u - i] = i;
        aliveCount = 0u;
    }

    bool CpuParticlePool::AllocateSlot(uint32_t &outSlot)
    {
        if (freeList.empty())
            return false;
        const uint32_t slot = freeList.back();
        freeList.pop_back();
        active[slot]              = 1u;
        positions[slot]           = Vector3{0.f, 0.f, 0.f};
        ages[slot]                = 0.f;
        velocities[slot]          = Vector3{0.f, 0.f, 0.f};
        lifetimes[slot]           = 1.f;
        colors[slot]              = Color{1.f, 1.f, 1.f, 1.f};
        sizes[slot]               = 1.f;
        rotations[slot]           = 0.f;
        angularVelocities[slot]   = 0.f;
        subUvs[slot]              = 0.f;
        initialSizes[slot]        = Vector2{1.f, 1.f};
        invMasses[slot]           = 1.f;
        custom0s[slot]            = 0.f;
        seeds[slot]               = 0u;
        initialColorsPacked[slot] = 0xffffffffu;
        flags[slot]               = 0u;
        custom1s[slot]            = 0.f;
        alive.push_back(slot);
        ++aliveCount;
        outSlot = slot;
        return true;
    }

    void CpuParticlePool::Kill(uint32_t slot)
    {
        if (slot >= capacity || !active[slot])
            return;
        const auto found = std::find(alive.begin(), alive.end(), slot);
        if (found != alive.end())
            KillAliveIndex(static_cast<size_t>(found - alive.begin()));
    }

    void CpuParticlePool::KillAliveIndex(size_t index)
    {
        if (index >= alive.size())
            return;
        const uint32_t slot = alive[index];
        active[slot]        = 0u;
        alive[index]        = alive.back();
        alive.pop_back();
        freeList.push_back(slot);
        --aliveCount;
    }

    void CpuParticlePool::KillExcess(uint32_t maximum)
    {
        if (alive.size() <= maximum)
            return;
        const size_t excess = alive.size() - maximum;
        for (size_t i = 0; i < excess; ++i) {
            const uint32_t slot = alive[i];
            active[slot]        = 0u;
            freeList.push_back(slot);
        }
        alive.erase(alive.begin(), alive.begin() + static_cast<std::ptrdiff_t>(excess));
        aliveCount = static_cast<uint32_t>(alive.size());
    }

    bool CpuParticlePool::Alive(uint32_t slot) const noexcept
    {
        return slot < capacity && active[slot] != 0u;
    }

    ParticleState CpuParticlePool::ReadSlot(uint32_t slot) const noexcept
    {
        if (slot >= capacity)
            return {};
        ParticleState s;
        s.position           = positions[slot];
        s.age                = ages[slot];
        s.velocity           = velocities[slot];
        s.lifetime           = lifetimes[slot];
        s.color              = colors[slot];
        s.size               = sizes[slot];
        s.rotation           = rotations[slot];
        s.angularVelocity    = angularVelocities[slot];
        s.subUv              = subUvs[slot];
        s.initialSize        = initialSizes[slot];
        s.invMass            = invMasses[slot];
        s.custom0            = custom0s[slot];
        s.seed               = seeds[slot];
        s.initialColorPacked = initialColorsPacked[slot];
        s.flags              = flags[slot];
        s.custom1            = custom1s[slot];
        return s;
    }

    void CpuParticlePool::WriteSlot(uint32_t slot, const ParticleState &s) noexcept
    {
        if (slot >= capacity)
            return;
        positions[slot]           = s.position;
        ages[slot]                = s.age;
        velocities[slot]          = s.velocity;
        lifetimes[slot]           = s.lifetime;
        colors[slot]              = s.color;
        sizes[slot]               = s.size;
        rotations[slot]           = s.rotation;
        angularVelocities[slot]   = s.angularVelocity;
        subUvs[slot]              = s.subUv;
        initialSizes[slot]        = s.initialSize;
        invMasses[slot]           = s.invMass;
        custom0s[slot]            = s.custom0;
        seeds[slot]               = s.seed;
        initialColorsPacked[slot] = s.initialColorPacked;
        flags[slot]               = s.flags;
        custom1s[slot]            = s.custom1;
    }

} // namespace sky::particle
