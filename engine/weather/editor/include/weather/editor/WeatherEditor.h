//
// Created on 2026/12/13.
//

#pragma once

#include <editor/core/command/CommandService.h>
#include <editor/core/document/Document.h>
#include <editor/core/document/SourceDocumentState.h>
#include <editor/core/document/SourceDocumentStorage.h>
#include <editor/ui/AssetViewProvider.h>
#include <editor/ui/EditorPanelProvider.h>
#include <editor/widgets/ReflectedFormSlot.h>
#include <ui/UIElement.h>
#include <weather/assets/WeatherPresetAsset.h>

#include <cstdint>
#include <memory>
#include <string>

namespace sky {
    class AssetLoadRequest;
    class SerializationContext;
} // namespace sky
namespace sky::weather {
    class IWeatherSession;
} // namespace sky::weather
namespace sky::ui {
    class UITextSystem;
} // namespace sky::ui
namespace sky::editor {
    class ReflectedFormView;
} // namespace sky::editor

namespace sky::weather::editor {

    using WeatherPresetStorage = sky::editor::SourceDocumentStorage;
    WeatherPresetStorage MakeWeatherPresetStorage(const Uuid &asset);

    class WeatherPresetDocument final : public sky::editor::Document {
    public:
        explicit WeatherPresetDocument(Uuid asset, WeatherPresetStorage storage);
        explicit WeatherPresetDocument(Uuid asset);
        ~WeatherPresetDocument() override;

        bool                           Load() override;
        bool                           Save() override;
        void                           RequestSave();
        bool                           FlushPendingSave();
        bool                           IsSavePending() const;
        bool                           IsLoaded() const;
        const WeatherPresetSourceData &Source() const;
        const std::string             &LastError() const;
        uint64_t                       Revision() const;
        const Uuid                    &AssetId() const;
        sky::editor::CommandService   &Commands();
        bool                           Apply(std::string label, const WeatherPresetSourceData &next);

    private:
        class Edit;
        void                             SetSource(const WeatherPresetSourceData &next);
        Uuid                             asset;
        WeatherPresetStorage             storage;
        WeatherPresetSourceData          source;
        std::string                      lastError;
        sky::editor::SourceDocumentState state;
        sky::editor::CommandService      commands;
    };

    class WeatherPresetEditorView final : public sky::ui::UIElement {
    public:
        struct LifetimeSlot {
            WeatherPresetEditorView *view = nullptr;
        };

        WeatherPresetEditorView(WeatherPresetDocument &document, sky::ui::UITextSystem *text);
        ~WeatherPresetEditorView() override;

        void                   AttachLifetimeSlot(std::shared_ptr<LifetimeSlot> slot);
        void                   OnPaint(sky::ui::UIPaintContext &context) override;
        void                   ArrangeChildren(const sky::ui::UIRect &content) override;
        void                   SynchronizeLayout() override;
        bool                   WantsPointerCapture() const override;
        void                   Tick(float delta);
        bool                   Editing() const;
        void                   Cancel();
        sky::editor::ReflectedFormView *FormView() const
        {
            return form;
        }
        const std::string &Error() const
        {
            return error;
        }

    protected:
        sky::ui::UISize OnMeasure(const sky::ui::UIConstraints &constraints) override;

    private:
        void                            SyncFromDocument();
        WeatherPresetDocument          &document;
        sky::editor::CommandService     formCommands;
        sky::editor::ReflectedFormView *form = nullptr;
        std::shared_ptr<LifetimeSlot>   lifetimeSlot;
        WeatherPresetSourceData         editDraft;
        uint64_t                        boundRevision = 0;
        std::string                     error;
    };

    struct WeatherPreviewControls {
        float       timeOfDayHours      = 12.f;
        double      timeScale           = 1.0;
        bool        paused              = false;
        Uuid        presetAsset;
        double      transitionSeconds   = 0.0;
        bool        previewLayerEnabled = false;
        float       previewLayerWeight  = 1.f;
        uint32_t    activeLayers        = 0;
        uint32_t    activeVolumes       = 0;
        float       sampledCloud        = 0.f;
        float       sampledRain         = 0.f;
        float       sampledSnow         = 0.f;
        std::string status;
    };

    class WeatherPreviewPanelProvider final : public sky::editor::IEditorPanelProvider {
    public:
        static constexpr const char *PANEL_ID       = "weather.preview";
        static constexpr const char *MENU_ACTION_ID = "view.weather_preview";
        static constexpr const char *LAYER_ID       = "editor.preview";

        WeatherPreviewPanelProvider() = default;
        ~WeatherPreviewPanelProvider() override;

        std::string                         GetId() const override;
        std::string                         GetTitle() const override;
        std::string                         GetMenuActionId() const override;
        int                                 GetMenuOrder() const override;
        sky::editor::CommandService        *GetCommands() override;
        std::unique_ptr<sky::ui::UIElement> CreateView(sky::ui::UITextSystem *text) override;
        void                                Tick(float delta) override;

        // Exposed for unit testing and programmatic preview inspection.
        const WeatherPreviewControls &Controls() const
        {
            return controls;
        }
        bool ApplyControlEdits(const WeatherPreviewControls &next);
        void ClearActivePreviewLayer();

    private:
        void ApplyEditsFromForm(bool allowBlocking);
        void RefreshTelemetry(bool syncControls);
        void RefreshFormIfChanged();
        bool ResolvePreviewPreset(const Uuid &id, bool allowBlocking, WeatherState &outState, bool &outPending, std::string &outError);

        sky::editor::CommandService       panelCommands;
        WeatherPreviewControls            controls;
        WeatherPreviewControls            lastApplied;
        WeatherPreviewControls            lastRenderedControls;
        bool                              hasRenderedControls = false;
        Uuid                              boundWorld;
        std::weak_ptr<IWeatherSession>    boundSession;
        bool                              hasSyncedWorld = false;
        std::string                       stickyError;
        uint64_t                          lastCommandRevision = 0;
        AssetPtr                          cachedPresetAsset;
        Uuid                              cachedPresetId;
        uint64_t                          cachedProductSerial = 0;
        std::shared_ptr<AssetLoadRequest> pendingPresetLoad;
        Uuid                              pendingPresetId;
        bool                              awaitingPresetApply = false;
        sky::editor::ReflectedFormSlot    formSlot;
    };

    std::unique_ptr<sky::editor::IAssetViewDocument> CreateWeatherPresetEditorDocument(const Uuid &asset, const std::string &type);
    std::unique_ptr<sky::editor::IAssetViewProvider> CreateWeatherPresetViewProvider();
    std::unique_ptr<WeatherPreviewPanelProvider>     CreateWeatherPreviewPanelProvider();

    void RegisterWeatherEditorMetadata(SerializationContext *context);
    void RegisterWeatherAssetViews();
    void UnregisterWeatherAssetViews();
} // namespace sky::weather::editor
