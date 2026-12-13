//
// Created by Zach Lee on 2022/9/25.
//

#pragma once

#include <framework/platform/NativeTextInput.h>

#include <core/environment/Singleton.h>
#include <core/file/FileSystem.h>
#include <core/platform/Platform.h>
#include <cstdint>
#include <framework/performance/AdaptivePerfManager.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace sky {

    struct PlatformInfo {
        void *application = nullptr;
    };

    using LaunchCallback = std::function<void()>;
    // NON_BLOCKING drains queued work without waiting for a future native event.
    enum class EventPollMode : uint8_t { WAIT_IF_INACTIVE, NON_BLOCKING };

    class PlatformBase {
    public:
        PlatformBase()          = default;
        virtual ~PlatformBase() = default;

        virtual bool        Init(const PlatformInfo &info)  = 0;
        virtual uint64_t    GetPerformanceFrequency() const = 0;
        virtual uint64_t    GetPerformanceCounter() const   = 0;
        virtual std::string GetInternalPath() const         = 0;
        virtual std::string GetBundlePath() const           = 0;
        // Per-user writable config directory (trailing separator); empty if unavailable.
        virtual std::string GetUserConfigPath() const
        {
            return {};
        }
        // Machine-local writable non-roaming cache directory (trailing separator); empty if unavailable.
        virtual std::string GetCachePath() const;
        virtual void *GetMainWinHandle() const
        {
            return nullptr;
        };
        virtual void *GetNativeApp() const
        {
            return nullptr;
        }
        virtual std::string GetEnvVariable(const std::string &env) const
        {
            return "";
        }
        virtual AdaptivePerfManager *GetPerformanceManager() const
        {
            return nullptr;
        }
        virtual bool RunCmd(const std::string &str, std::string &out) const
        {
            return false;
        }
        virtual PlatformType GetType() const
        {
            return PlatformType::UNDEFINED;
        }
        virtual FileSystemPtr GetBundleFileSystem();
        virtual char         *GetClipBoardText()
        {
            return nullptr;
        }
        virtual void FreeClipBoardText(char *text)
        {
        }
        virtual void SetClipBoardText(const std::string &text)
        {
        }
        virtual void PollEvent(bool &exit, EventPollMode mode = EventPollMode::WAIT_IF_INACTIVE)
        {
            (void)exit;
            (void)mode;
        }
        // Mobile hosts return false while inactive or without a native surface.
        // Event pumping continues, but application ticks are suspended.
        virtual bool IsFrameActive() const
        {
            return true;
        }
        // Changes when a native loop suspends, even if no frame callback runs
        // while inactive. Hosts discard their previous timing sample on change.
        virtual uint64_t GetFrameEpoch() const
        {
            return 0;
        }
        // Frame loop ownership. Platforms that own the run loop (iOS via
        // CADisplayLink) let the host register a frame callback and start the
        // loop; others are no-ops and the host uses Application::Mainloop().
        virtual void SetFrameCallback(std::function<void()> callback)
        {
            (void)callback;
        }
        virtual void StartFrameLoop()
        {
        }
        virtual void StopFrameLoop()
        {
        }
        // Native shell services. Defaults fail / do nothing; backends override.
        virtual bool ShowOpenFileDialog(void *owner, std::string &outPath, const std::string &title = {}, const std::string &filter = {})
        {
            return false;
        }
        virtual bool ShowSaveFileDialog(void *owner, std::string &outPath, const std::string &title = {}, const std::string &filter = {})
        {
            return false;
        }
        // Reveal a path in the OS file manager. Desktop backends implement it; default is a no-op.
        virtual void RevealInFileExplorer(const std::string &path)
        {
        }
        virtual void StartTextInput()
        {
        }
        // False means unavailable/invalid/busy; accepted requests finish through the callback.
        virtual bool ShowTextInputDialog(const NativeTextInputOptions &options, NativeTextInputCallback callback)
        {
            return false;
        }
        virtual void HideTextInputDialog()
        {
        }
        virtual void StopTextInput()
        {
        }
        virtual void SetTextInputRect(int32_t x, int32_t y, int32_t width, int32_t height)
        {
        }
        void setLaunchCallback(LaunchCallback &&cb)
        {
            launchCallback = std::move(cb);
        }

    protected:
        LaunchCallback launchCallback;

    private:
        std::mutex    bundleFileSystemMutex;
        FileSystemPtr cachedBundleFileSystem;
        std::string   cachedBundlePath;
        bool          bundleFileSystemCached = false;
    };

    class Platform : public Singleton<Platform> {
    public:
        bool Init(const PlatformInfo &);
        void Shutdown();

        static std::string  GetPlatformNameByType(PlatformType type);
        static PlatformType GetPlatformTypeByName(const std::string &name);

        uint64_t    GetPerformanceFrequency() const;
        uint64_t    GetPerformanceCounter() const;
        std::string GetInternalPath() const;
        std::string GetBundlePath() const;
        std::string GetUserConfigPath() const;
        std::string GetCachePath() const;

        void                *GetMainWinHandle() const;
        void                *GetNativeApp() const;
        AdaptivePerfManager *GetPerformanceManager() const;
        std::string          GetEnvVariable(const std::string &env) const;
        FileSystemPtr        GetBundleFileSystem() const;

        char *GetClipBoardText() const;
        void  FreeClipBoardText(char *text);
        void  SetClipBoardText(const std::string &text);

        bool ShowOpenFileDialog(void *owner, std::string &outPath, const std::string &title = {}, const std::string &filter = {}) const;
        bool ShowSaveFileDialog(void *owner, std::string &outPath, const std::string &title = {}, const std::string &filter = {}) const;
        void RevealInFileExplorer(const std::string &path);
        void StartTextInput();
        bool ShowTextInputDialog(const NativeTextInputOptions &options, NativeTextInputCallback callback);
        void HideTextInputDialog();
        void StopTextInput();
        void SetTextInputRect(int32_t x, int32_t y, int32_t width, int32_t height);

        bool         RunCmd(const std::string &str, std::string &out) const;
        PlatformType GetType() const;

        void     PoolEvent(bool &exit, EventPollMode mode = EventPollMode::WAIT_IF_INACTIVE);
        bool     IsFrameActive() const;
        uint64_t GetFrameEpoch() const;

        void SetFrameCallback(std::function<void()> callback);
        void StartFrameLoop();
        void StopFrameLoop();

        template <typename T>
        void setLaunchCallback(T &&cb)
        {
            platform->setLaunchCallback(std::forward<T>(cb));
        }

        PlatformBase *GetImpl() const
        {
            return platform.get();
        }

    private:
        std::unique_ptr<PlatformBase> platform;
    };
} // namespace sky
