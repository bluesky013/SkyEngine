#include <content/editor/WorldEditorUi.h>

#include <content/editor/NewWorldDialog.h>
#include <content/editor/WorldConfigPanel.h>
#include <editor/widgets/IWorldEditorUi.h>

#include <unordered_map>

namespace sky::editor {
    namespace {
        class WorldEditorUi final : public IWorldEditorUi {
            using Panels = std::unordered_map<sky::ui::UIElement *, WorldConfigPanel *>;
            class Panel final : public WorldConfigPanel {
            public:
                Panel(std::shared_ptr<Panels> panels, sky::ui::UITextSystem *text, const std::string &title)
                    : WorldConfigPanel(text, {}, title), panels(std::move(panels))
                {
                    this->panels->emplace(this, this);
                }
                ~Panel() override
                {
                    panels->erase(this);
                }

            private:
                std::shared_ptr<Panels> panels;
            };

        public:
            std::unique_ptr<sky::ui::UIElement>
            CreateConfigPanel(sky::ui::UITextSystem *text, const std::string &title, IWorldDocument *document) override
            {
                auto panel = std::make_unique<Panel>(panels, text, title);
                panel->SetDocument(document ? document->AsSceneDocument() : nullptr);
                return panel;
            }
            std::unique_ptr<INewWorldDialog> CreateNewWorldDialog(sky::ui::UITextSystem *text) override
            {
                return std::make_unique<NewWorldDialog>(text);
            }
            void BindDocument(sky::ui::UIElement *element, IWorldDocument *document, bool refresh) override
            {
                const auto found = panels->find(element);
                if (found == panels->end())
                    return;
                found->second->SetDocument(document ? document->AsSceneDocument() : nullptr);
                if (refresh)
                    found->second->RefreshDocument();
            }

        private:
            std::shared_ptr<Panels> panels = std::make_shared<Panels>();
        };
    } // namespace
    std::unique_ptr<IWorldEditorUi> CreateWorldEditorUi()
    {
        return std::make_unique<WorldEditorUi>();
    }
} // namespace sky::editor
