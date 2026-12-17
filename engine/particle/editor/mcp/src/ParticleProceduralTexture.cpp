#include "ParticleProceduralTexture.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace sky::particle::editor {
namespace {

    constexpr uint32_t kMinTextureSize = 32u;
    constexpr uint32_t kMaxTextureSize = 512u;
    constexpr uint32_t kMaxSubUvGrid   = 4u;

    void AppendPngBytes(void *context, void *data, int size)
    {
        if (context == nullptr || data == nullptr || size <= 0) {
            return;
        }
        auto       *out   = static_cast<std::vector<uint8_t> *>(context);
        const auto *bytes = static_cast<const uint8_t *>(data);
        out->insert(out->end(), bytes, bytes + size);
    }

    uint32_t HashU32(uint32_t x)
    {
        x ^= x >> 16u;
        x *= 0x7feb352du;
        x ^= x >> 15u;
        x *= 0x846ca68bu;
        x ^= x >> 16u;
        return x;
    }

    float HashGrid2(int ix, int iy, uint32_t seed)
    {
        const uint32_t h = HashU32(static_cast<uint32_t>(ix) * 374761393u ^
                                   static_cast<uint32_t>(iy) * 668265263u ^ seed);
        return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x00FFFFFFu);
    }

    float ValueNoise2(float x, float y, uint32_t seed)
    {
        const int   x0 = static_cast<int>(std::floor(x));
        const int   y0 = static_cast<int>(std::floor(y));
        const float fx = x - static_cast<float>(x0);
        const float fy = y - static_cast<float>(y0);
        const float ux = fx * fx * (3.0f - 2.0f * fx);
        const float uy = fy * fy * (3.0f - 2.0f * fy);

        const float a = HashGrid2(x0, y0, seed);
        const float b = HashGrid2(x0 + 1, y0, seed);
        const float c = HashGrid2(x0, y0 + 1, seed);
        const float d = HashGrid2(x0 + 1, y0 + 1, seed);
        const float x0Lerp = a + (b - a) * ux;
        const float x1Lerp = c + (d - c) * ux;
        return x0Lerp + (x1Lerp - x0Lerp) * uy;
    }

    float Fbm2(float x, float y, uint32_t seed)
    {
        float acc  = 0.0f;
        float amp  = 0.5f;
        float norm = 0.0f;
        float freq = 1.0f;
        for (uint32_t oct = 0; oct < 4u; ++oct) {
            acc += ValueNoise2(x * freq, y * freq, seed + oct * 1013u) * amp;
            norm += amp;
            amp *= 0.5f;
            freq *= 2.07f;
        }
        return norm > 0.0f ? acc / norm : 0.0f;
    }

    float SmoothStep(float edge0, float edge1, float x)
    {
        const float denom = std::max(edge1 - edge0, 1e-5f);
        const float t     = std::clamp((x - edge0) / denom, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // Evaluates normalized alpha in [0, 1] at tile-local coords (nx, ny) in [-1, 1].
    float EvalPresetAlpha(const ParticleTextureDesc &desc, float nx, float ny, uint32_t frameIndex, uint32_t frameCount)
    {
        const float r          = std::sqrt(nx * nx + ny * ny);
        const float softness   = std::clamp(desc.softness, 0.05f, 1.0f);
        const float exponent   = std::clamp(desc.exponent, 0.25f, 8.0f);
        const float framePhase = frameCount > 1u ? static_cast<float>(frameIndex) / static_cast<float>(frameCount - 1u) : 0.0f;
        const uint32_t frameSeed = desc.seed + frameIndex * 7919u;

        switch (desc.preset) {
        case ParticleTexturePreset::SOFT_CIRCLE: {
            const float inner = std::max(0.0f, 1.0f - softness);
            const float mask  = 1.0f - SmoothStep(inner, 1.0f, r);
            return std::pow(mask, exponent);
        }
        case ParticleTexturePreset::GLOW: {
            const float radial = std::max(0.0f, 1.0f - r);
            const float core   = std::exp(-r * r * (4.0f + 8.0f * (1.0f - softness)));
            const float halo   = std::pow(radial, exponent);
            return std::clamp(0.65f * core + 0.55f * halo, 0.0f, 1.0f) * (1.0f - SmoothStep(0.85f, 1.0f, r));
        }
        case ParticleTexturePreset::SPARK: {
            const float ax     = std::abs(nx);
            const float ay     = std::abs(ny);
            const float crossH = std::exp(-ay * (8.0f + 10.0f * (1.0f - softness))) * std::max(0.0f, 1.0f - ax);
            const float crossV = std::exp(-ax * (8.0f + 10.0f * (1.0f - softness))) * std::max(0.0f, 1.0f - ay);
            const float core   = std::exp(-r * r * (6.0f + 6.0f * exponent * 0.25f));
            const float flick  = 0.85f + 0.15f * std::sin(framePhase * 6.2831853f);
            const float val    = std::clamp((core + 0.7f * std::max(crossH, crossV)) * flick, 0.0f, 1.0f);
            return val * (1.0f - SmoothStep(0.88f, 1.0f, r));
        }
        case ParticleTexturePreset::SMOKE_PUFF: {
            const float driftX = framePhase * 1.1f;
            const float driftY = -framePhase * 0.8f;
            const float n      = Fbm2((nx + 1.0f) * 2.4f + driftX, (ny + 1.0f) * 2.4f + driftY, frameSeed);
            const float radial = 1.0f - SmoothStep(0.15f * (1.0f - softness), 1.0f, r);
            const float puff   = radial * std::clamp(0.45f + 0.85f * n, 0.0f, 1.0f);
            return std::pow(std::clamp(puff, 0.0f, 1.0f), std::max(0.5f, exponent * 0.65f));
        }
        case ParticleTexturePreset::RING: {
            const float ringRadius = std::clamp(0.45f + 0.35f * framePhase, 0.2f, 0.82f);
            const float halfWidth  = std::clamp(0.06f + 0.20f * softness, 0.04f, 0.35f);
            const float dist       = std::abs(r - ringRadius) / halfWidth;
            const float ring       = std::exp(-dist * dist * exponent * 0.6f);
            return std::clamp(ring, 0.0f, 1.0f) * (1.0f - SmoothStep(0.90f, 1.0f, r));
        }
        case ParticleTexturePreset::STREAK: {
            const float widthScale  = std::clamp(0.18f + 0.30f * softness, 0.12f, 0.55f);
            const float dx          = nx / widthScale;
            const float dy          = ny / 0.92f;
            const float ellipDist   = std::sqrt(dx * dx + dy * dy);
            const float mask        = 1.0f - SmoothStep(0.05f, 1.0f, ellipDist);
            const float headWeight  = 0.70f + 0.30f * std::clamp(0.5f - 0.5f * ny, 0.0f, 1.0f);
            return std::pow(mask, exponent) * headWeight;
        }
        default:
            return 0.0f;
        }
    }

} // namespace

    ParticleTexturePreset ParseParticleTexturePreset(std::string_view token) noexcept
    {
        if (token == "soft_circle") {
            return ParticleTexturePreset::SOFT_CIRCLE;
        }
        if (token == "glow") {
            return ParticleTexturePreset::GLOW;
        }
        if (token == "spark") {
            return ParticleTexturePreset::SPARK;
        }
        if (token == "smoke_puff") {
            return ParticleTexturePreset::SMOKE_PUFF;
        }
        if (token == "ring") {
            return ParticleTexturePreset::RING;
        }
        if (token == "streak") {
            return ParticleTexturePreset::STREAK;
        }
        return ParticleTexturePreset::END;
    }

    std::string_view ParticleTexturePresetToString(ParticleTexturePreset preset) noexcept
    {
        switch (preset) {
        case ParticleTexturePreset::SOFT_CIRCLE: return "soft_circle";
        case ParticleTexturePreset::GLOW:        return "glow";
        case ParticleTexturePreset::SPARK:       return "spark";
        case ParticleTexturePreset::SMOKE_PUFF:  return "smoke_puff";
        case ParticleTexturePreset::RING:        return "ring";
        case ParticleTexturePreset::STREAK:      return "streak";
        default:                                 return "";
        }
    }

    bool GenerateParticleTexturePng(const ParticleTextureDesc &desc,
                                    std::vector<uint8_t>      &outPng,
                                    uint32_t                  &outWidth,
                                    uint32_t                  &outHeight,
                                    std::string               &outError)
    {
        outPng.clear();
        outWidth  = 0;
        outHeight = 0;
        outError.clear();

        if (desc.preset >= ParticleTexturePreset::END) {
            outError = "unsupported particle texture preset";
            return false;
        }
        if (desc.size < kMinTextureSize || desc.size > kMaxTextureSize) {
            outError = "texture size must be in [32, 512]";
            return false;
        }
        if (desc.subUvCols < 1u || desc.subUvCols > kMaxSubUvGrid || desc.subUvRows < 1u || desc.subUvRows > kMaxSubUvGrid) {
            outError = "subUvCols and subUvRows must be in [1, 4]";
            return false;
        }
        if (!std::isfinite(desc.softness) || desc.softness < 0.05f || desc.softness > 1.0f) {
            outError = "softness must be finite in [0.05, 1.0]";
            return false;
        }
        if (!std::isfinite(desc.exponent) || desc.exponent < 0.25f || desc.exponent > 8.0f) {
            outError = "exponent must be finite in [0.25, 8.0]";
            return false;
        }

        const uint32_t width  = desc.size;
        const uint32_t height = desc.size;
        if (width < desc.subUvCols * 8u || height < desc.subUvRows * 8u) {
            outError = "texture size is too small for requested SubUV grid";
            return false;
        }

        std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4u, 0u);
        const float          tileW      = static_cast<float>(width) / static_cast<float>(desc.subUvCols);
        const float          tileH      = static_cast<float>(height) / static_cast<float>(desc.subUvRows);
        const uint32_t       frameCount = desc.subUvCols * desc.subUvRows;

        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t row    = std::min(desc.subUvRows - 1u, static_cast<uint32_t>(static_cast<float>(y) / tileH));
            const float    localY = (static_cast<float>(y) + 0.5f - static_cast<float>(row) * tileH) / tileH;
            const float    ny     = localY * 2.0f - 1.0f;
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t col    = std::min(desc.subUvCols - 1u, static_cast<uint32_t>(static_cast<float>(x) / tileW));
                const float    localX = (static_cast<float>(x) + 0.5f - static_cast<float>(col) * tileW) / tileW;
                const float    nx     = localX * 2.0f - 1.0f;

                const uint32_t frameIdx = row * desc.subUvCols + col;
                const float    alpha    = std::clamp(EvalPresetAlpha(desc, nx, ny, frameIdx, frameCount), 0.0f, 1.0f);
                const uint8_t  a8       = static_cast<uint8_t>(std::lround(alpha * 255.0f));
                const uint8_t  rgb8     = desc.premultiplyAlpha ? a8 : 255u;

                const size_t idx = (static_cast<size_t>(y) * width + x) * 4u;
                rgba[idx + 0u]   = rgb8;
                rgba[idx + 1u]   = rgb8;
                rgba[idx + 2u]   = rgb8;
                rgba[idx + 3u]   = a8;
            }
        }

        if (stbi_write_png_to_func(&AppendPngBytes, &outPng, static_cast<int>(width), static_cast<int>(height), 4, rgba.data(),
                                   static_cast<int>(width * 4u)) == 0 ||
            outPng.empty()) {
            outPng.clear();
            outError = "PNG encoding failed";
            return false;
        }
        outWidth  = width;
        outHeight = height;
        return true;
    }

} // namespace sky::particle::editor
