#include "animation/editor/CharacterPreviewView.h"
#include "animation/editor/GraphEditor.h"
#include "animation/editor/GraphProperties.h"
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorScopeStack.h>
#include <editor/widgets/GraphCanvas.h>
#include <editor/widgets/ReflectedFormView.h>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;
using namespace sky::animation;
using namespace sky::animation::editor;
using namespace sky::editor;

namespace {

    PropertyField *FindField(PropertyField &field, std::string_view path)
    {
        if (field.path == path)
            return &field;
        for (auto &child : field.children)
            if (auto *found = FindField(child, path))
                return found;
        return nullptr;
    }

    PropertyField *Field(ReflectedFormView &view, const char *name)
    {
        for (auto &section : view.Form().GetSections())
            for (auto &field : section.fields)
                if (auto *found = FindField(field, name))
                    return found;
        return nullptr;
    }

} // namespace

TEST(AnimationPreview, ReferencePoseDisablesPlaybackAndValidSettingsClearInputErrors)
{
    auto                    preview = std::make_shared<CharacterPreview>(Uuid::Create(), "AuroraSkeleton");
    CharacterPreviewActions actions(preview, [] {}, "preview.reference-test");
    ScopedEditorActions     scope("preview.reference-test");
    for (const auto *id : {"animation.preview.play", "animation.preview.pause", "animation.preview.stop"}) {
        auto *registry = EditorActionRegistry::Get();
        EXPECT_FALSE(registry->ResolveState(registry->GetSnapshot(id)).enabled);
        EXPECT_TRUE(registry->Invoke(id));
        EXPECT_TRUE(preview->Diagnostic().empty());
    }
    auto settings = preview->Settings();
    settings.rate = std::numeric_limits<float>::quiet_NaN();
    preview->Configure(settings);
    EXPECT_FALSE(preview->Diagnostic().empty());
    EXPECT_FLOAT_EQ(preview->Settings().rate, 1.f);
    settings.rate = .5f;
    preview->Configure(settings);
    EXPECT_TRUE(preview->Diagnostic().empty());
    EXPECT_FLOAT_EQ(preview->Settings().rate, .5f);
    EXPECT_TRUE(EditorActionRegistry::Get()->Invoke("animation.preview.reload"));
}

TEST(AnimationGraphEditor, ViewportLayoutKeepsCanvasAndInspectorVisibleAndSwitchesScopedTabs)
{
    GraphDocumentStorage storage{[](std::string &text) -> FileOperationStatus {
                                     text = "{}";
                                     return {};
                                 },
                                 [](std::string_view) -> FileOperationStatus { return {}; }, [](const Uuid &) {}};
    auto                 model = std::make_unique<GraphDocument>(Uuid::Create(), storage);
    ASSERT_TRUE(model->Load());
    const auto clip = model->AddNode(GraphNodeKind::Clip, 320, 50);
    model->AddState("Idle", clip);
    auto preview = std::make_shared<CharacterPreview>(Uuid::Create(), "AuroraSkeleton");
    auto editor  = CreateGraphEditor(std::move(model), preview);
    editor->SetActionScope("graph.layout-test");
    ScopedEditorActions scope("graph.layout-test");
    auto                content = editor->CreateContent(nullptr);
    ASSERT_TRUE(editor->FitsContentToViewport());
    const auto desired = content->MeasureDesired({{}, {800, 520}});
    EXPECT_LE(desired.height, 520);
    content->Arrange({0, 0, 800, desired.height});

    const auto &children = content->GetChildren();
    ASSERT_EQ(children.size(), 5u);
    const auto *canvas = static_cast<GraphCanvas *>(children[0].get());
    ASSERT_EQ(canvas->Model().nodes.size(), 2u);
    EXPECT_EQ(canvas->Model().nodes.front().label, "Clip: Idle");

    EXPECT_TRUE(EditorActionRegistry::Get()->Invoke("animation.graph.inspector.graph"));
    editor->Tick(0);
    EXPECT_TRUE(children[1]->IsVisible());
    EXPECT_FALSE(children[3]->IsVisible());

    EXPECT_TRUE(EditorActionRegistry::Get()->Invoke("animation.graph.inspector.preview"));
    editor->Tick(0);
    EXPECT_TRUE(children[3]->IsVisible());
    EXPECT_FALSE(children[1]->IsVisible());

    content.reset();
    editor.reset();
    EXPECT_FALSE(EditorActionRegistry::Get()->Find("animation.graph.inspector.preview"));
}

TEST(AnimationGraphEditor, ActionsReflectedSettingsAndDeferredSaveShareDocumentHistory)
{
    std::string          source = "{}";
    int                  writes = 0, cooks = 0;
    bool                 fail = true;
    GraphDocumentStorage storage{[&](std::string &text) -> FileOperationStatus {
                                     text = source;
                                     return {};
                                 },
                                 [&](std::string_view text) -> FileOperationStatus {
                                     ++writes;
                                     if (fail)
                                         return {FileOperationError::IOError, "write failed"};
                                     source = text;
                                     return {};
                                 },
                                 [&](const Uuid &) { ++cooks; }};
    auto                 model    = std::make_unique<GraphDocument>(Uuid::Create(), storage);
    auto                *document = model.get();
    ASSERT_TRUE(model->Load());

    auto editor  = CreateGraphEditor(std::move(model));
    auto content = editor->CreateContent(nullptr);
    content->Arrange({0, 0, 700, 1000});

    EditorScopeStack::Get()->Push("assetViewer");
    ASSERT_TRUE(EditorActionRegistry::Get()->Invoke("animation.graph.clip"));
    ASSERT_TRUE(EditorActionRegistry::Get()->Invoke("animation.graph.output"));
    EXPECT_EQ(document->Source().definition.nodes.size(), 2u);
    ASSERT_TRUE(editor->History().Undo());
    EXPECT_EQ(document->Source().definition.nodes.size(), 1u);
    ASSERT_TRUE(editor->History().Redo());
    editor->Tick(0);

    std::vector<ReflectedFormView *> forms;
    for (const auto &child : content->GetChildren())
        if (std::string_view(child->GetTypeName()) == "ReflectedFormView")
            forms.push_back(static_cast<ReflectedFormView *>(child.get()));
    ASSERT_EQ(forms.size(), 2u);

    auto &form       = *forms.front();
    auto *parameters = Field(form, "parameters");
    ASSERT_NE(parameters, nullptr);
    ASSERT_TRUE(form.Form().AddSequenceElement(*parameters, editor->History()));
    ASSERT_EQ(document->Source().definition.parameters.size(), 1u);
    const auto parameter = document->Source().definition.parameters.front().id;
    editor->Tick(0);

    auto properties                            = ReadGraphProperties(document->Source().definition);
    properties.parameters.front().name         = "Speed";
    properties.parameters.front().floatDefault = .25f;
    parameters                                 = Field(form, "parameters");
    ASSERT_NE(parameters, nullptr);
    ASSERT_TRUE(form.Form().Edit(*parameters, Any(properties.parameters), editor->History()));
    editor->Tick(0);

    EXPECT_EQ(document->Source().definition.parameters.front().id, parameter);
    EXPECT_EQ(document->Source().definition.parameters.front().name, "Speed");
    EXPECT_FLOAT_EQ(std::get<float>(document->Source().definition.parameters.front().defaultValue), .25f);

    ASSERT_TRUE(editor->History().Undo());
    editor->Tick(0);
    EXPECT_EQ(document->Source().definition.parameters.front().name, "Parameter");
    ASSERT_TRUE(editor->History().Redo());

    editor->RequestSave();
    editor->RequestSave();
    EXPECT_EQ(writes, 0);
    editor->Tick(0);
    EXPECT_EQ(writes, 1);
    EXPECT_EQ(cooks, 0);
    EXPECT_TRUE(editor->IsDirty());

    fail = false;
    editor->RequestSave();
    editor->Tick(0);
    EXPECT_EQ(cooks, 1);
    EXPECT_FALSE(editor->IsDirty());

    GraphSource reopened;
    ASSERT_TRUE(ParseGraphSource(source, reopened));
    EXPECT_EQ(reopened.definition.parameters.front().name, "Speed");

    content.reset();
    editor.reset();
    EditorScopeStack::Get()->Pop("assetViewer");
}
