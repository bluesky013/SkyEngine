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
            p.vramFallbackTotalMiB = 768;
            p.vramMinRootMiB       = 256;
            p.ramTotalCapMiB       = 1536;
            p.ioReadMiBPerFrame    = 6;
            p.gpuUploadMiBPerFrame = 12;
            p.gpuCreatesPerFrame   = 12;
            return p;
        case BudgetPreset::MOBILE_HIGH:
            p.vramFallbackTotalMiB = 384;
            p.vramMinRootMiB       = 128;
            p.vramDiscreteFraction = 0.50F;
            p.vramUmaFraction      = 0.35F;
            p.ramTotalCapMiB       = 768;
            p.targetFrameMs        = 16.67F;
            p.ioReadMiBPerFrame    = 4;
            p.ioMaxConcurrentReads = 8;
            p.gpuUploadMiBPerFrame = 8;
            p.gpuCreatesPerFrame   = 8;
            return p;
        case BudgetPreset::MOBILE_LOW:
            p.vramFallbackTotalMiB = 256;
            p.vramMinRootMiB       = 96;
            p.vramDiscreteFraction = 0.40F;
            p.vramUmaFraction      = 0.25F;
            p.ramTotalCapMiB       = 512;
            p.targetFrameMs        = 33.33F;
            p.ioReadMiBPerFrame    = 2;
            p.ioMaxConcurrentReads = 4;
            p.gpuUploadMiBPerFrame = 4;
            p.gpuCreatesPerFrame   = 4;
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
        const auto catVram = Any(std::string("VRAM"));
        const auto catRam  = Any(std::string("RAM"));
        const auto catCpu  = Any(std::string("Frame Time"));
        const auto catIo   = Any(std::string("IO & Upload"));
        const auto catLoop = Any(std::string("Pressure Hysteresis"));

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
            .Member<&BudgetProfile::vramMinRootMiB>("vramMinRootMiB")
            .Property(CommonPropertyKey::CATEGORY, catVram)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Min Root VRAM (MiB)")))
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

            .Member<&BudgetProfile::ramTotalCapMiB>("ramTotalCapMiB")
            .Property(CommonPropertyKey::CATEGORY, catRam)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Total RAM Cap (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(10))

            .Member<&BudgetProfile::targetFrameMs>("targetFrameMs")
            .Property(CommonPropertyKey::CATEGORY, catCpu)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Target Frame Time (ms)")))
            .Property(CommonPropertyKey::ORDER, Any(20))

            .Member<&BudgetProfile::ioReadMiBPerFrame>("ioReadMiBPerFrame")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("IO Read / Frame (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(30))
            .Member<&BudgetProfile::ioMaxConcurrentReads>("ioMaxConcurrentReads")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Max Concurrent IO Reads")))
            .Property(CommonPropertyKey::ORDER, Any(31))
            .Member<&BudgetProfile::gpuUploadMiBPerFrame>("gpuUploadMiBPerFrame")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("GPU Upload / Frame (MiB)")))
            .Property(CommonPropertyKey::ORDER, Any(32))
            .Member<&BudgetProfile::gpuCreatesPerFrame>("gpuCreatesPerFrame")
            .Property(CommonPropertyKey::CATEGORY, catIo)
            .Property(CommonPropertyKey::LABEL, Any(std::string("GPU Resource Creates / Frame")))
            .Property(CommonPropertyKey::ORDER, Any(33))

            .Member<&BudgetProfile::pressureEscalateFrames>("pressureEscalateFrames")
            .Property(CommonPropertyKey::CATEGORY, catLoop)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Escalate Hysteresis (Frames)")))
            .Property(CommonPropertyKey::ORDER, Any(40))
            .Member<&BudgetProfile::pressureRecoverFrames>("pressureRecoverFrames")
            .Property(CommonPropertyKey::CATEGORY, catLoop)
            .Property(CommonPropertyKey::LABEL, Any(std::string("Recover Hysteresis (Frames)")))
            .Property(CommonPropertyKey::ORDER, Any(41));

        return static_cast<bool>(builder.GetStatus());
    }

} // namespace sky
