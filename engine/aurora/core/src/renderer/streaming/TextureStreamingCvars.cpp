#include <aurora/renderer/streaming/TextureStreamingCvars.h>

#include <core/console/CVar.h>

#include <utility>

namespace sky::aurora {
    namespace {
        constexpr uint64_t MIB                    = 1024ull * 1024ull;
        constexpr int      DEFAULT_CAP_MIB        = 0;
        constexpr int      DEFAULT_READ_MIB       = 8;
        constexpr int      DEFAULT_DOWNGRADE_FR   = 30;
        constexpr int      DEFAULT_UNLOAD_FR      = 60;
    } // namespace

    struct TextureStreamingCvarState::CvarStorage {
        CVar<bool> enabled;
        CVar<int>  residentCapMiB;
        CVar<int>  readMiB;
        CVar<int>  downgradeFrames;
        CVar<int>  unloadFrames;

        explicit CvarStorage(TextureStreamingCvarState &owner)
            : enabled("r.TextureStreaming", true, "Enable whole-texture streaming", CVarFlags::REQUIRES_RESTART)
            , residentCapMiB("r.TextureStreaming.ResidentCapMiB", DEFAULT_CAP_MIB,
                             "Resident texture cap in MiB; 0 derives from budget pool / device memory", CVarFlags::ARCHIVE)
            , readMiB("r.TextureStreaming.ReadMiB", DEFAULT_READ_MIB, "Texture streaming read budget per frame in MiB", CVarFlags::ARCHIVE)
            , downgradeFrames("r.TextureStreaming.DowngradeFrames", DEFAULT_DOWNGRADE_FR,
                              "Frames before downgrading a texture residency level", CVarFlags::ARCHIVE)
            , unloadFrames("r.TextureStreaming.UnloadFrames", DEFAULT_UNLOAD_FR,
                           "Frames before unloading an invisible texture", CVarFlags::ARCHIVE)
        {
            owner.enabled_               = enabled.Get();
            owner.residentCapMiB_        = residentCapMiB.Get();
            owner.readMiB_               = readMiB.Get();
            owner.downgradeFrames_       = downgradeFrames.Get();
            owner.unloadFrames_          = unloadFrames.Get();
            owner.residentCapOverridden_ = owner.residentCapMiB_ != DEFAULT_CAP_MIB;
            owner.readOverridden_        = owner.readMiB_ != DEFAULT_READ_MIB;
            owner.downgradeOverridden_   = owner.downgradeFrames_ != DEFAULT_DOWNGRADE_FR;
            owner.unloadOverridden_      = owner.unloadFrames_ != DEFAULT_UNLOAD_FR;

            enabled.onChange = [&owner](const bool &, const bool &value) {
                std::lock_guard lock(owner.mutex_);
                owner.enabled_ = value;
            };
            residentCapMiB.onChange = [&owner](const int &, const int &value) {
                std::lock_guard lock(owner.mutex_);
                owner.residentCapMiB_        = value;
                owner.residentCapOverridden_ = value != DEFAULT_CAP_MIB;
            };
            readMiB.onChange = [&owner](const int &, const int &value) {
                std::lock_guard lock(owner.mutex_);
                owner.readMiB_        = value;
                owner.readOverridden_ = value != DEFAULT_READ_MIB;
            };
            downgradeFrames.onChange = [&owner](const int &, const int &value) {
                std::lock_guard lock(owner.mutex_);
                owner.downgradeFrames_     = value;
                owner.downgradeOverridden_ = value != DEFAULT_DOWNGRADE_FR;
            };
            unloadFrames.onChange = [&owner](const int &, const int &value) {
                std::lock_guard lock(owner.mutex_);
                owner.unloadFrames_     = value;
                owner.unloadOverridden_ = value != DEFAULT_UNLOAD_FR;
            };
        }
    };

    TextureStreamingCvarState::TextureStreamingCvarState() = default;

    TextureStreamingCvarState::~TextureStreamingCvarState()
    {
        std::unique_ptr<CvarStorage> old;
        {
            std::lock_guard lock(mutex_);
            old         = std::move(cvars_);
            ownerCount_ = 0;
        }
        old.reset();
    }

    void TextureStreamingCvarState::InitCvars()
    {
        std::lock_guard lock(mutex_);
        if (ownerCount_ == 0 && !cvars_) {
            cvars_ = std::make_unique<CvarStorage>(*this);
        }
        ++ownerCount_;
    }

    void TextureStreamingCvarState::ShutdownCvars()
    {
        std::unique_ptr<CvarStorage> old;
        {
            std::lock_guard lock(mutex_);
            if (ownerCount_ == 0) {
                return;
            }
            if (--ownerCount_ == 0) {
                old                          = std::move(cvars_);
                enabled_                     = true;
                residentCapMiB_              = DEFAULT_CAP_MIB;
                readMiB_                     = DEFAULT_READ_MIB;
                downgradeFrames_             = DEFAULT_DOWNGRADE_FR;
                unloadFrames_                = DEFAULT_UNLOAD_FR;
                residentCapOverridden_       = false;
                readOverridden_              = false;
                downgradeOverridden_         = false;
                unloadOverridden_            = false;
            }
        }
        // Destroy CVars outside mutex_ to prevent lock-order inversion with CommandRegistry.
        old.reset();
    }

    bool TextureStreamingCvarState::IsEnabled() const noexcept
    {
        std::lock_guard lock(mutex_);
        return enabled_;
    }

    void TextureStreamingCvarState::ApplyOverrides(TextureStreamingConfig &config) const
    {
        std::lock_guard lock(mutex_);
        if (residentCapOverridden_) {
            config.residentCapOverrideBytes = residentCapMiB_ > 0 ? static_cast<uint64_t>(residentCapMiB_) * MIB : 0;
        }
        if (readOverridden_) {
            config.readBytesPerFrame = readMiB_ > 0 ? static_cast<uint64_t>(readMiB_) * MIB : 0;
        }
        if (downgradeOverridden_) {
            config.downgradeFrames = downgradeFrames_ > 0 ? static_cast<uint32_t>(downgradeFrames_) : 0;
        }
        if (unloadOverridden_) {
            config.unloadFrames = unloadFrames_ > 0 ? static_cast<uint32_t>(unloadFrames_) : 0;
        }
    }

    TextureStreamingConfig TextureStreamingCvarState::LoadConfig() const
    {
        TextureStreamingConfig config;
        ApplyOverrides(config);
        return config;
    }

    void InitTextureStreamingCvars()
    {
        TextureStreamingCvarState::Get()->InitCvars();
    }

    void ShutdownTextureStreamingCvars()
    {
        TextureStreamingCvarState::Get()->ShutdownCvars();
    }

    bool TextureStreamingEnabled()
    {
        return TextureStreamingCvarState::Get()->IsEnabled();
    }

    void ApplyTextureStreamingCvarOverrides(TextureStreamingConfig &config)
    {
        TextureStreamingCvarState::Get()->ApplyOverrides(config);
    }

    TextureStreamingConfig LoadTextureStreamingConfig()
    {
        return TextureStreamingCvarState::Get()->LoadConfig();
    }

} // namespace sky::aurora
