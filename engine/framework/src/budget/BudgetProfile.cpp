#include <framework/budget/BudgetProfile.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>

#include <string>

namespace sky {

    BudgetProfile BudgetProfile::MakePreset(BudgetPreset preset) noexcept
    {
        BudgetProfile p;
        switch (preset) {
        case BudgetPreset::DESKTOP_HIGH:
            return p;
        case BudgetPreset::DESKTOP_MEDIUM:
            p.vramFallbackTotalMiB     = 768;
            p.vramMinTextureMiB        = 128;
            p.ramTotalCapMiB           = 1536;
            p.ramRenderCacheMiB        = 192;
            p.ramAnimationMiB          = 96;
            p.ramParticlesMiB          = 48;
            p.ramPhysicsMiB            = 192;
            p.ramWorldStreamingMiB     = 192;
            p.animCpuBudgetMs          = 1.50F;
            p.particleCpuBudgetMs      = 1.00F;
            p.ioReadMiBPerFrame        = 6;
            p.gpuUploadMiBPerFrame     = 12;
            p.maxActiveParticles       = 32768;
            p.maxFullRateAnimations    = 40;
            p.maxAudioVoices           = 48;
            return p;
        case BudgetPreset::MOBILE_HIGH:
            p.vramFallbackTotalMiB     = 384;
            p.vramMinTextureMiB        = 64;
            p.vramDiscreteFraction     = 0.50F;
            p.vramUmaFraction          = 0.35F;
            p.ramTotalCapMiB           = 768;
            p.ramRenderCacheMiB        = 128;
            p.ramAnimationMiB          = 64;
            p.ramParticlesMiB          = 32;
            p.ramPhysicsMiB            = 128;
            p.ramWorldStreamingMiB     = 128;
            p.ramAudioMiB              = 32;
            p.ramShaderCacheMiB        = 32;
            p.targetFrameMs            = 16.67F;
            p.animCpuBudgetMs          = 1.25F;
            p.particleCpuBudgetMs      = 0.75F;
            p.physicsCpuBudgetMs       = 1.50F;
            p.renderPrepareCpuBudgetMs = 2.50F;
            p.ioReadMiBPerFrame        = 4;
            p.ioMaxConcurrentReads     = 8;
            p.gpuUploadMiBPerFrame     = 8;
            p.gpuCreatesPerFrame       = 8;
            p.maxActiveParticles       = 16384;
            p.maxFullRateAnimations    = 24;
            p.maxAudioVoices           = 32;
            p.maxNavigationTiles       = 128;
            return p;
        case BudgetPreset::MOBILE_LOW:
            p.vramFallbackTotalMiB     = 256;
            p.vramMinTextureMiB        = 48;
            p.vramDiscreteFraction     = 0.40F;
            p.vramUmaFraction          = 0.25F;
            p.ramTotalCapMiB           = 512;
            p.ramRenderCacheMiB        = 64;
            p.ramAnimationMiB          = 32;
            p.ramParticlesMiB          = 16;
            p.ramPhysicsMiB            = 64;
            p.ramWorldStreamingMiB     = 64;
            p.ramAudioMiB              = 16;
            p.ramShaderCacheMiB        = 16;
            p.targetFrameMs            = 33.33F;
            p.animCpuBudgetMs          = 1.00F;
            p.particleCpuBudgetMs      = 0.50F;
            p.physicsCpuBudgetMs       = 1.50F;
            p.renderPrepareCpuBudgetMs = 2.00F;
            p.ioReadMiBPerFrame        = 2;
            p.ioMaxConcurrentReads     = 4;
            p.gpuUploadMiBPerFrame     = 4;
            p.gpuCreatesPerFrame       = 4;
            p.maxActiveParticles       = 4096;
            p.maxFullRateAnimations    = 12;
            p.maxAudioVoices           = 16;
            p.maxNavigationTiles       = 64;
            return p;
        case BudgetPreset::END:
            break;
        }
        return p;
    }

    bool BudgetProfile::Reflect(SerializationContext *context)
    {
        if (context == nullptr) {
            return false;
        }
        const auto catVram  = Any(std::string("VRAM"));
        const auto catRam   = Any(std::string("RAM"));
        const auto catCpu   = Any(std::string("CPU Frame Time"));
        const auto catIo    = Any(std::string("IO & Upload"));
        const auto catCount = Any(std::string("Domain Caps"));
        const auto catLoop  = Any(std::string("Pressure Hysteresis"));

        auto builder = context->Register<BudgetProfile>("BudgetProfile");
        builder
            .Member<&BudgetProfile::vramFallbackTotalMiB>("vramFallbackTotalMiB")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Fallback VRAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(0))
            .Member<&BudgetProfile::vramOverrideTotalMiB>("vramOverrideTotalMiB")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Override VRAM (MiB, 0=Auto)")))
            .Property(CommonPropertyKey::ORDER, Any(1))
            .Member<&BudgetProfile::vramMinTextureMiB>("vramMinTextureMiB")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Min Texture VRAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(2))
            .Member<&BudgetProfile::vramDiscreteFraction>("vramDiscreteFraction")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Discrete VRAM Fraction")))
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.1F))
            .Property(CommonPropertyKey::RANGE_MAX, Any(0.95F))
            .Property(CommonPropertyKey::ORDER, Any(3))
            .Member<&BudgetProfile::vramUmaFraction>("vramUmaFraction")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("UMA VRAM Fraction")))
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.1F))
            .Property(CommonPropertyKey::RANGE_MAX, Any(0.85F))
            .Property(CommonPropertyKey::ORDER, Any(4))
            .Member<&BudgetProfile::vramTextureWeight>("vramTextureWeight")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Texture VRAM Weight")))
            .Property(CommonPropertyKey::ORDER, Any(5))
            .Member<&BudgetProfile::vramTransientWeight>("vramTransientWeight")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Transient VRAM Weight")))
            .Property(CommonPropertyKey::ORDER, Any(6))
            .Member<&BudgetProfile::vramGeometryWeight>("vramGeometryWeight")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Geometry VRAM Weight")))
            .Property(CommonPropertyKey::ORDER, Any(7))
            .Member<&BudgetProfile::vramParticleWeight>("vramParticleWeight")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Particle VRAM Weight")))
            .Property(CommonPropertyKey::ORDER, Any(8))
            .Member<&BudgetProfile::vramLightingWeight>("vramLightingWeight")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Lighting VRAM Weight")))
            .Property(CommonPropertyKey::ORDER, Any(9))
            .Member<&BudgetProfile::vramAllowTextureBorrow>("vramAllowTextureBorrow")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Allow Texture VRAM Slack Borrow")))
            .Property(CommonPropertyKey::ORDER, Any(10))
            .Member<&BudgetProfile::vramAllowGeometryBorrow>("vramAllowGeometryBorrow")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Allow Geometry VRAM Slack Borrow")))
            .Property(CommonPropertyKey::ORDER, Any(11))

            .Member<&BudgetProfile::ramTotalCapMiB>("ramTotalCapMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Total RAM Cap (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(20))
            .Member<&BudgetProfile::ramRenderCacheMiB>("ramRenderCacheMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Render Cache RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(21))
            .Member<&BudgetProfile::ramAnimationMiB>("ramAnimationMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Animation RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(22))
            .Member<&BudgetProfile::ramParticlesMiB>("ramParticlesMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Particle RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(23))
            .Member<&BudgetProfile::ramPhysicsMiB>("ramPhysicsMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Physics RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(24))
            .Member<&BudgetProfile::ramWorldStreamingMiB>("ramWorldStreamingMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("World Streaming RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(25))
            .Member<&BudgetProfile::ramAudioMiB>("ramAudioMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Audio RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(26))
            .Member<&BudgetProfile::ramShaderCacheMiB>("ramShaderCacheMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Shader Cache RAM (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(27))

            .Member<&BudgetProfile::targetFrameMs>("targetFrameMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Target Frame Time (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(40))
            .Member<&BudgetProfile::animCpuBudgetMs>("animCpuBudgetMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Animation CPU Budget (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(41))
            .Member<&BudgetProfile::particleCpuBudgetMs>("particleCpuBudgetMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Particle CPU Budget (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(42))
            .Member<&BudgetProfile::physicsCpuBudgetMs>("physicsCpuBudgetMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Physics CPU Budget (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(43))
            .Member<&BudgetProfile::renderPrepareCpuBudgetMs>("renderPrepareCpuBudgetMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Render Prepare Budget (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(44))
            .Member<&BudgetProfile::streamingCpuBudgetMs>("streamingCpuBudgetMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Streaming CPU Budget (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(45))

            .Member<&BudgetProfile::ioReadMiBPerFrame>("ioReadMiBPerFrame")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("IO Read / Frame (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(60))
            .Member<&BudgetProfile::ioMaxConcurrentReads>("ioMaxConcurrentReads")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Max Concurrent IO Reads")))
            .Property(CommonPropertyKey::ORDER, Any(61))
            .Member<&BudgetProfile::gpuUploadMiBPerFrame>("gpuUploadMiBPerFrame")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("GPU Upload / Frame (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(62))
            .Member<&BudgetProfile::gpuCreatesPerFrame>("gpuCreatesPerFrame")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("GPU Resource Creates / Frame")))
            .Property(CommonPropertyKey::ORDER, Any(63))

            .Member<&BudgetProfile::maxActiveParticles>("maxActiveParticles")
            .Property(CommonPropertyKey::CATEGORY, catCount)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Max Active Particles")))
            .Property(CommonPropertyKey::ORDER, Any(80))
            .Member<&BudgetProfile::maxFullRateAnimations>("maxFullRateAnimations")
            .Property(CommonPropertyKey::CATEGORY, catCount)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Max Full-Rate Animations")))
            .Property(CommonPropertyKey::ORDER, Any(81))
            .Member<&BudgetProfile::maxAudioVoices>("maxAudioVoices")
            .Property(CommonPropertyKey::CATEGORY, catCount)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Max Audio Voices")))
            .Property(CommonPropertyKey::ORDER, Any(82))
            .Member<&BudgetProfile::maxNavigationTiles>("maxNavigationTiles")
            .Property(CommonPropertyKey::CATEGORY, catCount)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Max Navigation Tiles")))
            .Property(CommonPropertyKey::ORDER, Any(83))

            .Member<&BudgetProfile::pressureEscalateFrames>("pressureEscalateFrames")
            .Property(CommonPropertyKey::CATEGORY, catLoop)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Escalate Hysteresis (Frames)")))
            .Property(CommonPropertyKey::ORDER, Any(100))
            .Member<&BudgetProfile::pressureRecoverFrames>("pressureRecoverFrames")
            .Property(CommonPropertyKey::CATEGORY, catLoop)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Recover Hysteresis (Frames)")))
            .Property(CommonPropertyKey::ORDER, Any(101));

        return static_cast<bool>(builder.GetStatus());
    }

} // namespace sky
