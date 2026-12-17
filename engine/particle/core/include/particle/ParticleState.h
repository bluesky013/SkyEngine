#pragma once

#include <core/math/Color.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace sky::particle {

    // Canonical per-particle private attribute layout: 96 bytes (6 x 16B slots), shared by reflection and GPU SSBO.
    struct alignas(16) ParticleState {
        Vector3  position{0.f, 0.f, 0.f};
        float    age = 0.f;

        Vector3  velocity{0.f, 0.f, 0.f};
        float    lifetime = 1.f;

        Color    color{1.f, 1.f, 1.f, 1.f};

        float    size            = 1.f;
        float    rotation        = 0.f;
        float    angularVelocity = 0.f;
        float    subUv           = 0.f;

        Vector2  initialSize{1.f, 1.f};
        float    invMass = 1.f;
        float    custom0 = 0.f;

        uint32_t seed               = 0u;
        uint32_t initialColorPacked = 0xffffffffu;
        uint32_t flags              = 0u;
        float    custom1            = 0.f;
    };

    static_assert(sizeof(ParticleState) == 96);
    static_assert(alignof(ParticleState) == 16);
    static_assert(std::is_standard_layout_v<ParticleState>);
    static_assert(std::is_trivially_copyable_v<ParticleState>);
    static_assert(std::is_aggregate_v<ParticleState>);
    static_assert(offsetof(ParticleState, position) == 0);
    static_assert(offsetof(ParticleState, age) == 12);
    static_assert(offsetof(ParticleState, velocity) == 16);
    static_assert(offsetof(ParticleState, lifetime) == 28);
    static_assert(offsetof(ParticleState, color) == 32);
    static_assert(offsetof(ParticleState, size) == 48);
    static_assert(offsetof(ParticleState, rotation) == 52);
    static_assert(offsetof(ParticleState, angularVelocity) == 56);
    static_assert(offsetof(ParticleState, subUv) == 60);
    static_assert(offsetof(ParticleState, initialSize) == 64);
    static_assert(offsetof(ParticleState, invMass) == 72);
    static_assert(offsetof(ParticleState, custom0) == 76);
    static_assert(offsetof(ParticleState, seed) == 80);
    static_assert(offsetof(ParticleState, initialColorPacked) == 84);
    static_assert(offsetof(ParticleState, flags) == 88);
    static_assert(offsetof(ParticleState, custom1) == 92);

    inline uint32_t PackRgba8(const Color &c) noexcept
    {
        const auto ch = [](float v) -> uint32_t {
            return static_cast<uint32_t>(std::clamp(v, 0.f, 1.f) * 255.f + 0.5f);
        };
        return ch(c.r) | (ch(c.g) << 8u) | (ch(c.b) << 16u) | (ch(c.a) << 24u);
    }

    inline Color UnpackRgba8(uint32_t packed) noexcept
    {
        return Color{
            static_cast<float>((packed >> 0u) & 0xffu) / 255.f,
            static_cast<float>((packed >> 8u) & 0xffu) / 255.f,
            static_cast<float>((packed >> 16u) & 0xffu) / 255.f,
            static_cast<float>((packed >> 24u) & 0xffu) / 255.f,
        };
    }

} // namespace sky::particle
