#pragma once

#include <aurora/renderer/streaming/TextureStreamingTypes.h>
#include <core/environment/Singleton.h>

#include <cstdint>
#include <memory>
#include <mutex>

namespace sky::aurora {

    // Process-wide singleton owning r.TextureStreaming.* CVars without static-library global duplication.
    class TextureStreamingCvarState : public Singleton<TextureStreamingCvarState> {
    public:
        ~TextureStreamingCvarState() override;

        void InitCvars();
        void ShutdownCvars();

        bool                   IsEnabled() const noexcept;
        void                   ApplyOverrides(TextureStreamingConfig &config) const;
        TextureStreamingConfig LoadConfig() const;

    private:
        friend class Singleton<TextureStreamingCvarState>;
        TextureStreamingCvarState();

        struct CvarStorage;

        mutable std::mutex           mutex_;
        std::unique_ptr<CvarStorage> cvars_;
        uint32_t                     ownerCount_              = 0;
        bool                         enabled_                 = true;
        int                          residentCapMiB_          = 0;
        int                          readMiB_                 = 8;
        int                          downgradeFrames_         = 30;
        int                          unloadFrames_            = 60;
        bool                         residentCapOverridden_   = false;
        bool                         readOverridden_          = false;
        bool                         downgradeOverridden_     = false;
        bool                         unloadOverridden_        = false;
    };

    void                   InitTextureStreamingCvars();
    void                   ShutdownTextureStreamingCvars();
    bool                   TextureStreamingEnabled();
    void                   ApplyTextureStreamingCvarOverrides(TextureStreamingConfig &config);
    TextureStreamingConfig LoadTextureStreamingConfig();

} // namespace sky::aurora
