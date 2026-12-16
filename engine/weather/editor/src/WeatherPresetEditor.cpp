//
// Created on 2026/12/13.
//

#include <weather/editor/WeatherEditor.h>

#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <editor/ui/UiTheme.h>
#include <editor/widgets/ReflectedFormView.h>
#include <framework/serialization/SerializationContext.h>
#include <ui/UIPaintContext.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sky::weather::editor {
    namespace {
        constexpr const char *TAG = "WeatherEditor";
    } // namespace

    WeatherPresetStorage MakeWeatherPresetStorage(const Uuid &asset)
    {
        return sky::editor::MakeAssetSourceStorage(asset, MAX_WEATHER_PRESET_SOURCE_BYTES);
    }

    class WeatherPresetDocument::Edit final : public sky::editor::UndoCommand {
    public:
        Edit(WeatherPresetDocument &document, std::string label, WeatherPresetSourceData next)
            : UndoCommand(std::move(label)), document(document), before(document.Source()), after(std::move(next))
        {
        }
        void Do() override
        {
            document.SetSource(after);
        }
        void Undo() override
        {
            document.SetSource(before);
        }

    private:
        WeatherPresetDocument  &document;
        WeatherPresetSourceData before;
        WeatherPresetSourceData after;
    };

    WeatherPresetDocument::WeatherPresetDocument(Uuid inAsset, WeatherPresetStorage inStorage)
        : Document(inAsset.ToString()), asset(inAsset), storage(std::move(inStorage))
    {
    }

    WeatherPresetDocument::WeatherPresetDocument(Uuid inAsset) : WeatherPresetDocument(inAsset, MakeWeatherPresetStorage(inAsset))
    {
    }

    WeatherPresetDocument::~WeatherPresetDocument()
    {
        commands.Clear();
    }

    bool WeatherPresetDocument::Load()
    {
        std::string text, error;
        const auto  status =
            storage.read ? storage.read(text) : FileOperationStatus{FileOperationError::Unsupported, "WeatherPreset reader unavailable"};
        if (!status) {
            lastError = status.message;
            return false;
        }
        WeatherPresetSourceData parsed;
        if (!ParseWeatherPresetSource(text, parsed, error)) {
            lastError = std::move(error);
            return false;
        }
        if (!WriteWeatherPresetSource(parsed, text)) {
            lastError = "WeatherPreset source cannot be serialized";
            return false;
        }
        source = std::move(parsed);
        lastError.clear();
        state.Loaded(*this, commands, std::move(text));
        return true;
    }

    bool WeatherPresetDocument::Save()
    {
        if (!state.BeginSave(lastError))
            return false;
        if (const auto status = ValidateWeatherState(source.state)) {
            lastError = status->message;
            return false;
        }
        std::string text;
        if (!WriteWeatherPresetSource(source, text)) {
            lastError = "WeatherPreset source cannot be serialized";
            return false;
        }
        const auto status =
            storage.write ? storage.write(text) : FileOperationStatus{FileOperationError::Unsupported, "WeatherPreset writer unavailable"};
        if (!status) {
            lastError = status.message;
            return false;
        }
        lastError.clear();
        state.Saved(*this, std::move(text));
        if (storage.requestCook)
            storage.requestCook(asset);
        return true;
    }

    void WeatherPresetDocument::RequestSave()
    {
        state.RequestSave();
    }

    bool WeatherPresetDocument::FlushPendingSave()
    {
        return state.IsSavePending() && Save();
    }

    bool WeatherPresetDocument::IsSavePending() const
    {
        return state.IsSavePending();
    }

    bool WeatherPresetDocument::IsLoaded() const
    {
        return state.IsLoaded();
    }

    const WeatherPresetSourceData &WeatherPresetDocument::Source() const
    {
        return source;
    }

    const std::string &WeatherPresetDocument::LastError() const
    {
        return lastError;
    }

    uint64_t WeatherPresetDocument::Revision() const
    {
        return state.Revision();
    }

    const Uuid &WeatherPresetDocument::AssetId() const
    {
        return asset;
    }

    sky::editor::CommandService &WeatherPresetDocument::Commands()
    {
        return commands;
    }

    void WeatherPresetDocument::SetSource(const WeatherPresetSourceData &next)
    {
        source = next;
        std::string serialized;
        const bool  valid = WriteWeatherPresetSource(source, serialized);
        state.Changed(*this, serialized, valid);
    }

    bool WeatherPresetDocument::Apply(std::string label, const WeatherPresetSourceData &next)
    {
        if (next.version != WEATHER_PRESET_SOURCE_VERSION) {
            lastError = "Unsupported WeatherPreset version";
            return false;
        }
        if (const auto status = ValidateWeatherState(next.state)) {
            lastError = status->message;
            return false;
        }
        lastError.clear();
        return commands.Execute(std::make_unique<Edit>(*this, std::move(label), next));
    }

    WeatherPresetEditorView::WeatherPresetEditorView(WeatherPresetDocument &inDocument, sky::ui::UITextSystem *text)
        : document(inDocument), editDraft(inDocument.Source()), boundRevision(inDocument.Revision())
    {
        formCommands.SetHistoryLimit(1);
        formCommands.SetHistoryDispatcher([this](bool redo) {
            const bool traversed = redo ? document.Commands().RequestRedo() : document.Commands().RequestUndo();
            if (traversed)
                SyncFromDocument();
            return traversed;
        });
        auto formWidget = std::make_unique<sky::editor::ReflectedFormView>(
            text, "Weather Preset",
            sky::editor::ReflectedFormContext{formCommands, sky::editor::EditorCore::GetPropertyEditors(),
                                              sky::editor::EditorCore::GetPropertyChanges(), sky::editor::GetDefaultUiTheme()});
        form = formWidget.get();
        form->Bind({&editDraft, sky::GetTypeNode(TypeInfo<WeatherPresetSourceData>::RegisteredId())});
        form->SetOnEdited([this] {
            if (!document.Apply("Edit Weather Preset", editDraft)) {
                error = document.LastError();
                SyncFromDocument();
            } else {
                error.clear();
                boundRevision = document.Revision();
            }
        });
        AddChild(std::move(formWidget));
    }

    WeatherPresetEditorView::~WeatherPresetEditorView()
    {
        if (lifetimeSlot && lifetimeSlot->view == this)
            lifetimeSlot->view = nullptr;
        form = nullptr;
        ClearChildren();
    }

    void WeatherPresetEditorView::AttachLifetimeSlot(std::shared_ptr<LifetimeSlot> slot)
    {
        if (lifetimeSlot && lifetimeSlot->view == this)
            lifetimeSlot->view = nullptr;
        lifetimeSlot = std::move(slot);
        if (lifetimeSlot)
            lifetimeSlot->view = this;
    }

    void WeatherPresetEditorView::SyncFromDocument()
    {
        editDraft     = document.Source();
        boundRevision = document.Revision();
        if (form)
            form->Refresh();
        MarkPaintDirty();
    }

    void WeatherPresetEditorView::OnPaint(sky::ui::UIPaintContext &context)
    {
        context.AddRect(GetBounds(), sky::editor::GetDefaultUiTheme().colors.panel);
    }

    sky::ui::UISize WeatherPresetEditorView::OnMeasure(const sky::ui::UIConstraints &constraints)
    {
        const auto     &metrics = sky::editor::GetDefaultUiTheme().metrics;
        sky::ui::UISize size    = constraints.maxSize;
        if (!std::isfinite(size.width))
            size.width = metrics.popupMinWidth + metrics.buttonMinWidth + metrics.controlPad * 2.f;
        if (!std::isfinite(size.height))
            size.height = metrics.rowHeight * 10.f;
        return size;
    }

    void WeatherPresetEditorView::ArrangeChildren(const sky::ui::UIRect &content)
    {
        if (!form)
            return;
        const float pad    = sky::editor::GetDefaultUiTheme().metrics.controlPad;
        const float left   = content.left + pad;
        const float top    = content.top + pad;
        const float right  = std::max(left, content.right - pad);
        const float bottom = std::max(top, content.bottom - pad);
        form->Arrange({left, top, right, bottom});
    }

    void WeatherPresetEditorView::SynchronizeLayout()
    {
        if (form)
            form->SynchronizeLayout();
    }

    bool WeatherPresetEditorView::WantsPointerCapture() const
    {
        return form && form->WantsPointerCapture();
    }

    void WeatherPresetEditorView::Tick(float)
    {
        if (boundRevision != document.Revision() && !Editing())
            SyncFromDocument();
    }

    bool WeatherPresetEditorView::Editing() const
    {
        return form && form->HasActiveInteraction();
    }

    void WeatherPresetEditorView::Cancel()
    {
        if (form)
            form->CancelInteractions();
    }

    namespace {
        class WeatherPresetAssetViewDocument final : public sky::editor::IAssetViewDocument {
        public:
            explicit WeatherPresetAssetViewDocument(std::unique_ptr<WeatherPresetDocument> inDocument) : document(std::move(inDocument))
            {
            }
            bool FitsContentToViewport() const override
            {
                return true;
            }
            std::unique_ptr<sky::ui::UIElement> CreateContent(sky::ui::UITextSystem *text) override
            {
                auto content = std::make_unique<WeatherPresetEditorView>(*document, text);
                viewSlot     = std::make_shared<WeatherPresetEditorView::LifetimeSlot>();
                content->AttachLifetimeSlot(viewSlot);
                return content;
            }
            sky::editor::CommandService &History() override
            {
                return document->Commands();
            }
            bool IsDirty() const override
            {
                return document->IsDirty();
            }
            bool IsEditing() const override
            {
                auto *view = ActiveView();
                return view && view->Editing();
            }
            void CancelInteractions() override
            {
                if (auto *view = ActiveView())
                    view->Cancel();
            }
            void RequestSave() override
            {
                document->RequestSave();
            }
            bool IsSavePending() const override
            {
                return document->IsSavePending();
            }
            std::string Status() const override
            {
                std::string status = document->IsDirty() ? "Unsaved draft. " : "Saved. ";
                if (auto *view = ActiveView(); view && !view->Error().empty())
                    return status + view->Error();
                if (!document->LastError().empty())
                    return status + document->LastError();
                return status + "WeatherPreset is valid";
            }
            void Tick(float delta) override
            {
                if (!IsEditing())
                    document->FlushPendingSave();
                if (auto *view = ActiveView())
                    view->Tick(delta);
            }

        private:
            WeatherPresetEditorView *ActiveView() const
            {
                return viewSlot ? viewSlot->view : nullptr;
            }
            std::unique_ptr<WeatherPresetDocument>             document;
            std::shared_ptr<WeatherPresetEditorView::LifetimeSlot> viewSlot;
        };

        class WeatherPresetViewProvider final : public sky::editor::IAssetViewProvider {
        public:
            bool UsesDocumentWindow() const override
            {
                return true;
            }
            sky::editor::AssetViewDocument OpenDocument(const Uuid &asset, const std::string &type) override
            {
                if (type != AssetTraits<WeatherPresetAsset>::ASSET_TYPE)
                    return {};
                auto document = std::make_unique<WeatherPresetDocument>(asset);
                if (!document->Load()) {
                    LOG_W(TAG, "WeatherPreset %s load failed: %s", asset.ToString().c_str(), document->LastError().c_str());
                    return {};
                }
                return sky::editor::AssetViewDocument{std::make_unique<WeatherPresetAssetViewDocument>(std::move(document))};
            }
        };
    } // namespace

    std::unique_ptr<sky::editor::IAssetViewDocument> CreateWeatherPresetEditorDocument(const Uuid &asset, const std::string &type)
    {
        WeatherPresetViewProvider provider;
        auto                      opened = provider.OpenDocument(asset, type);
        return std::move(opened.document);
    }

    std::unique_ptr<sky::editor::IAssetViewProvider> CreateWeatherPresetViewProvider()
    {
        return std::make_unique<WeatherPresetViewProvider>();
    }
} // namespace sky::weather::editor
