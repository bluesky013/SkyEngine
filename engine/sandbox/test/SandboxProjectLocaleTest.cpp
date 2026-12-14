#include <editor/sandbox/SandboxModule.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>

namespace sky::editor {
    class SandboxProjectTestAccess {
    public:
        static void Bind(SandboxModule &module, ProjectManagerView &view)
        {
            module.hubMode = true;
            module.hubView = &view;
        }
        static void Create(SandboxModule &module, const std::string &path)
        {
            FileBrowserResult result;
            result.accepted  = true;
            result.directory = true;
            result.path      = path;
            module.OnFileBrowserResult(result);
        }
        static void Poll(SandboxModule &module)
        {
            module.PollProjectCreation();
        }
        static bool Pending(const SandboxModule &module)
        {
            return module.projectCreationThread.joinable();
        }
    };
} // namespace sky::editor

namespace {
    using namespace std::chrono_literals;
    namespace fs = std::filesystem;
    using sky::editor::ProjectManagerView;
    using sky::editor::SandboxModule;
    using sky::editor::SandboxProjectTestAccess;

    void SetEnvironment(const char *name, const char *value)
    {
#if defined(_WIN32)
        _putenv_s(name, value ? value : "");
#else
        if (value) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
#endif
    }

    struct ScopedEnvironment {
        std::string name;
        std::string previous;
        bool        existed;
        ScopedEnvironment(const char *key, const char *value) : name(key), existed(std::getenv(key) != nullptr)
        {
            if (existed) {
                previous = std::getenv(key);
            }
            SetEnvironment(key, value);
        }
        ~ScopedEnvironment()
        {
            SetEnvironment(name.c_str(), existed ? previous.c_str() : nullptr);
        }
    };

    class SandboxProjectLocaleTest : public testing::Test {
    protected:
        void SetUp() override
        {
            previousCwd = fs::current_path();
            root = fs::temp_directory_path() /
                   ("sky-sandbox-project-locale-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            ASSERT_TRUE(fs::create_directory(root));
            fs::current_path(root);
            sky::ProjectRegistry::Get()->Load();
            module = std::make_unique<SandboxModule>();
            view.SetBounds(sky::ui::UIRect{0, 0, 1200, 800});
            SandboxProjectTestAccess::Bind(*module, view);
        }
        void TearDown() override
        {
            module.reset();
            fs::current_path(previousCwd);
            if (root.parent_path() == fs::temp_directory_path() && root.filename().string().find("sky-sandbox-project-locale-") == 0) {
                fs::remove_all(root);
            }
        }
        bool Finish()
        {
            const auto deadline = std::chrono::steady_clock::now() + 8s;
            while (SandboxProjectTestAccess::Pending(*module) && std::chrono::steady_clock::now() < deadline) {
                SandboxProjectTestAccess::Poll(*module);
                std::this_thread::sleep_for(5ms);
            }
            return !SandboxProjectTestAccess::Pending(*module);
        }
        fs::path                       root;
        fs::path                       previousCwd;
        ProjectManagerView             view;
        std::unique_ptr<SandboxModule> module;
        ScopedEnvironment              engineRoot{"SKY_ENGINE_ROOT", SKY_TEST_ENGINE_ROOT};
        ScopedEnvironment              python{"SKY_PYTHON", SKY_TEST_PYTHON};
    };

    // Requires an OS code page (e.g. UTF-8 or CP936) that can represent CJK paths via path::string().
    TEST_F(SandboxProjectLocaleTest, RealCreationInNonAsciiDirectory)
    {
        const auto target = root / std::filesystem::path(u8"\u4e34\u65f6\u5de5\u7a0b") / "UnicodePath";
        const auto path   = target / "UnicodePath.skyproj";
        SandboxProjectTestAccess::Create(*module, target.string());
        ASSERT_TRUE(Finish());
        EXPECT_FALSE(view.IsBusy());
        EXPECT_EQ(view.GetStatus(), "Created UnicodePath - select it and click Open");
        EXPECT_TRUE(fs::is_regular_file(path));
        ASSERT_EQ(sky::ProjectRegistry::Get()->Recent().size(), 1u);
        EXPECT_EQ(sky::ProjectRegistry::Get()->Recent().front(), path.string());
    }
} // namespace
