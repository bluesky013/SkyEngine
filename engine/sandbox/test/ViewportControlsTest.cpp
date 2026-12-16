#include <content/editor/WorldDocument.h>
//
// Created on 2026/10/22.
//

#include <algorithm>
#include <cmath>
#include <core/logger/Logger.h>
#include <core/shapes/AABB.h>
#include <editor/core/viewport/ViewportController.h>
#include <filesystem>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;
using namespace sky::editor;

TEST(ViewportControls, AssetFrameFitsEveryCornerWithoutChangingViewingDirection)
{
    auto       camera = MakeAssetPreviewCamera();
    const auto angle  = camera.Forward();
    EXPECT_NEAR(angle.x, -.3753303f, 1.e-5f);
    EXPECT_NEAR(angle.y, -.1950903f, 1.e-5f);
    EXPECT_NEAR(angle.z, -.9061274f, 1.e-5f);
    const AABB box{{2.f, -1.f, -4.f}, {10.f, 7.f, 3.f}};
    for (const Vector2 extent : {Vector2{160, 720}, Vector2{960, 240}}) {
        ASSERT_TRUE(FrameAssetPreview(camera, box, extent));
        EXPECT_EQ(camera.Forward(), angle);
        EXPECT_EQ(camera.pivot, (box.min + box.max) * .5f);
        for (const float x : {box.min.x, box.max.x})
            for (const float y : {box.min.y, box.max.y})
                for (const float z : {box.min.z, box.max.z}) {
                    Vector2 screen;
                    ASSERT_TRUE(camera.Project({x, y, z}, extent, screen));
                    EXPECT_GT(screen.x, 0.f);
                    EXPECT_GT(screen.y, 0.f);
                    EXPECT_LT(screen.x, extent.x);
                    EXPECT_LT(screen.y, extent.y);
                }
    }
    const auto position = camera.position;
    EXPECT_FALSE(FrameAssetPreview(camera, {box.max, box.min}, {600, 480}));
    EXPECT_FALSE(FrameAssetPreview(camera, box, {0, 480}));
    EXPECT_EQ(camera.position, position);
}

TEST(ViewportControls, AssetPreviewResizeMaintainsHorizontalFieldOfViewAndOrbit)
{
    auto camera = MakeAssetPreviewCamera();
    camera.Focus({1, 2, 3});
    const auto eye = camera.position, pivot = camera.pivot;
    for (const Vector2 size : {Vector2{1600, 900}, Vector2{240, 640}, Vector2{4, 4}}) {
        ASSERT_TRUE(ResizeAssetPreviewCamera(camera, size));
        EXPECT_NEAR(std::tan(camera.verticalFov * .5f) * size.x / size.y, 1.f, 1.e-5f);
        EXPECT_NEAR(camera.Forward().Dot(camera.Ray({size.x, size.y * .5f}, size)), .70710678f, 1.e-5f);
        EXPECT_EQ(camera.position, eye);
        EXPECT_EQ(camera.pivot, pivot);
    }
    const auto verticalFov = camera.verticalFov;
    EXPECT_FALSE(ResizeAssetPreviewCamera(camera, {0.f, 100.f}));
    EXPECT_FALSE(ResizeAssetPreviewCamera(camera, {100.f, std::numeric_limits<float>::infinity()}));
    EXPECT_EQ(camera.verticalFov, verticalFov);
}

TEST(ViewportControls, CameraProjectionRayAndNormalizedFlight)
{
    EditorCamera camera;
    Vector2      point;
    ASSERT_TRUE(camera.Project({1, 1, 0}, {800, 600}, point));
    EXPECT_GT(point.x, 400);
    EXPECT_LT(point.y, 300);
    auto direction = Vector3{1, 1, 0} - camera.position;
    direction.Normalize();
    EXPECT_LT((camera.Ray(point, {800, 600}) - direction).Length(), 1.e-5f);
    EXPECT_FALSE(camera.Project({0, 0, 6}, {800, 600}, point));
    EditorCamera split = camera;
    camera.Fly({1, 0, 1}, 1.f, 5.f);
    for (int i = 0; i < 100; ++i)
        split.Fly({1, 0, 1}, .01f, 5.f);
    EXPECT_NEAR((camera.position - Vector3{0, 0, 5}).Length(), 5.f, 1.e-4f);
    EXPECT_LT((split.position - camera.position).Length(), 1.e-4f);
}

TEST(ViewportControls, CameraLookAtAndPitchClampPreserveBasisConvention)
{
    EditorCamera camera;
    camera.SetPitch(10.f);
    EXPECT_FLOAT_EQ(camera.pitch, EditorCamera::kMaxPitch);
    camera.SetPitch(-10.f);
    EXPECT_FLOAT_EQ(camera.pitch, -EditorCamera::kMaxPitch);

    const Vector3 eye{6.f, 4.f, 8.f};
    const Vector3 target{1.f, 1.f, -2.f};
    camera.LookAt(eye, target);
    EXPECT_LT((camera.position - eye).Length(), 1.e-4f);
    EXPECT_LT((camera.pivot - target).Length(), 1.e-4f);
    EXPECT_NEAR(camera.orbitDistance, (target - eye).Length(), 1.e-4f);
    Vector3 expectedDir = target - eye;
    expectedDir.Normalize();
    EXPECT_LT((camera.Forward() - expectedDir).Length(), 1.e-4f);
}

TEST(ViewportControls, ProviderGeometryControlsPickingAndRejectsInvalidOutput)
{
    DefaultGizmoVisualProvider provider;
    GizmoDrawContext           context;
    context.extent = {800, 600};
    GizmoGeometry geometry;
    std::string   error;
    ASSERT_TRUE(provider.Build(context, geometry, error));
    EXPECT_EQ(HitTestGizmo(geometry, {470, 300}, 4), GizmoHandle::X);
    geometry = {{GizmoHandle::Y, {{10, 10}, {50, 10}}, 0, 2}};
    EXPECT_EQ(HitTestGizmo(geometry, {30, 10}, 4), GizmoHandle::Y);
    EXPECT_EQ(HitTestGizmo(geometry, {470, 300}, 4), GizmoHandle::NONE);
    geometry.front().points.front().x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(ValidateGizmoGeometry(geometry, error));
    EXPECT_FALSE(error.empty());
    geometry = {{GizmoHandle::XY, {{0, 0}, {50, 0}, {20, 20}, {50, 50}, {0, 50}}, 0, 2, true, true}};
    EXPECT_FALSE(ValidateGizmoGeometry(geometry, error));
    geometry = {{GizmoHandle::XY, {{0, 0}, {50, 0}, {50, 50}, {0, 50}}, 0, 2, true, true}};
    EXPECT_TRUE(ValidateGizmoGeometry(geometry, error));
    EXPECT_EQ(HitTestGizmo(geometry, {25, 25}, 0), GizmoHandle::XY);
    geometry.front().closed = false;
    EXPECT_EQ(HitTestGizmo(geometry, {-2, 25}, 3), GizmoHandle::XY);
    geometry.front().filled = false;
    EXPECT_EQ(HitTestGizmo(geometry, {-2, 25}, 3), GizmoHandle::NONE);
}

TEST(ViewportControls, PitchedFlightKeepsSpeedForVerticalAndForwardCombinations)
{
    for (const float pitch : {-.7853982f, .7853982f, 1.553343f}) {
        for (const auto input : {Vector3{0, 1, 1}, Vector3{0, -1, 1}, Vector3{1, 1, 1}, Vector3{0, .5f, 0}}) {
            EditorCamera camera;
            camera.pitch      = pitch;
            camera.yaw        = .3f;
            const auto before = camera.position;
            const auto pivot  = camera.pivot;
            camera.Fly(input, 1.f, 5.f);
            EXPECT_NEAR((camera.position - before).Length(), std::min(input.Length(), 1.f) * 5.f, 1.e-5f);
            EXPECT_LT((camera.position - before - (camera.pivot - pivot)).Length(), 1.e-5f);
        }
    }
}

TEST(ViewportControls, MinimumRotationSnapCommitsAndUndoRedoPreserveIt)
{
    WorldDocument          document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto                  *actor     = document.GetWorld()->CreateActor("Small rotation");
    auto                  *transform = actor->GetComponent<TransformComponent>();
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    controller.SetTool(GizmoTool::ROTATE);
    controller.ToggleSnap();
    controller.settings.rotationStep = .1f;
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::Z, {480, 300}, {800, 600}, {}));
    const float angle = .1f * .01745329252f;
    controller.MovePointer({400 + 80 * std::cos(angle), 300 - 80 * std::sin(angle)});
    controller.Tick(0);
    const auto expected = transform->GetLocalTransform().rotation;
    EXPECT_NEAR((expected * Vector3{1, 0, 0}).y, std::sin(angle), 1.e-6f);
    controller.Release();
    controller.Tick(0);
    ASSERT_EQ(commands.GetUndoCount(), 1u);
    EXPECT_TRUE(document.IsDirty());
    EXPECT_FLOAT_EQ(transform->GetLocalTransform().rotation.z, expected.z);
    ASSERT_TRUE(commands.Undo());
    EXPECT_FLOAT_EQ(transform->GetLocalTransform().rotation.z, 0.f);
    ASSERT_TRUE(commands.Redo());
    EXPECT_FLOAT_EQ(transform->GetLocalTransform().rotation.z, expected.z);
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::Z, {480, 300}, {800, 600}, {}));
    controller.MovePointer({480, 300});
    controller.Tick(0);
    controller.Release();
    controller.Tick(0);
    EXPECT_EQ(commands.GetUndoCount(), 1u);
    controller.Bind(nullptr);
}

TEST(ViewportControls, ParentedTranslationSnapAndSingularParent)
{
    Transform parent, local;
    parent.rotation   = Quaternion(.7f, Vector3{0, 0, 1});
    parent.scale      = {2, 3, 4};
    local.translation = {.13f, .17f, 0};
    GizmoDrawContext context;
    context.extent = {800, 600};
    context.world  = parent * local;
    Vector2 start;
    ASSERT_TRUE(context.camera.Project(context.world.translation, context.extent, start));
    GizmoDrag   drag;
    std::string error;
    ASSERT_TRUE(drag.Begin(context, GizmoHandle::X, start, local, parent, error));
    Transform               output;
    ViewportControlSettings settings;
    ASSERT_TRUE(drag.Update(start + Vector2{90, 0}, true, settings, output));
    const auto movement = (parent * output).translation - context.world.translation;
    EXPECT_NEAR(movement.y, 0.f, 1.e-5f);
    EXPECT_NEAR(movement.x / settings.translationStep, std::round(movement.x / settings.translationStep), 1.e-4f);
    parent.scale.x = 0;
    EXPECT_FALSE(drag.Begin(context, GizmoHandle::X, start, local, parent, error));
}

TEST(ViewportControls, PreviewCancelCommitUndoAndLostTarget)
{
    WorldDocument          document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto                  *actor     = document.GetWorld()->CreateActor("Target");
    auto                  *transform = actor->GetComponent<TransformComponent>();
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    EXPECT_GT(transform->GetLocalTranslation().x, 0.f);
    EXPECT_EQ(commands.GetUndoCount(), 0u);
    EXPECT_FALSE(document.IsDirty());
    controller.Cancel();
    EXPECT_EQ(transform->GetLocalTranslation().x, 0.f);
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    const float finalX = transform->GetLocalTranslation().x;
    controller.Release();
    controller.Tick(0);
    EXPECT_EQ(commands.GetUndoCount(), 1u);
    EXPECT_TRUE(document.IsDirty());
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(transform->GetLocalTranslation().x, 0.f);
    ASSERT_TRUE(commands.Redo());
    EXPECT_EQ(transform->GetLocalTranslation().x, finalX);
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({450, 300});
    controller.Tick(0);
    auto removed = document.GetWorld()->DetachFromWorld(actor);
    removed.reset();
    controller.Tick(.01f);
    EXPECT_FALSE(controller.HasGesture());
    bool reportedMissingTarget = false;
    Logger::SetOutputCallback([&](const char *, const char *level, const char *message) {
        reportedMissingTarget = std::string(level) == "ERROR" && std::string(message).find("target") != std::string::npos;
    });
    EXPECT_FALSE(commands.Undo());
    Logger::SetOutputCallback({});
    EXPECT_TRUE(reportedMissingTarget);
    controller.Bind(nullptr);
    commands.Clear();
}

TEST(ViewportControls, CommittedTransformSurvivesSaveAndReopen)
{
    const auto             path = std::filesystem::temp_directory_path() / "sky_gizmo_transform_roundtrip.world";
    WorldDocument          document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    auto                  *actor = document.GetWorld()->CreateActor("Saved gizmo target");
    const auto             id    = actor->GetUuid();
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, id}});
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({510, 300});
    controller.Tick(0);
    controller.Release();
    controller.Tick(0);
    const auto expected = actor->GetComponent<TransformComponent>()->GetLocalTranslation();
    ASSERT_TRUE(document.Save());
    EXPECT_FALSE(document.IsDirty());
    WorldDocument reopened(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    ASSERT_TRUE(reopened.Load());
    auto *saved = reopened.GetWorld()->GetActorByUuid(id);
    ASSERT_NE(saved, nullptr);
    EXPECT_LT((saved->GetComponent<TransformComponent>()->GetLocalTranslation() - expected).Length(), 1.e-6f);
    controller.Bind(nullptr);
    std::error_code error;
    std::filesystem::remove(path, error);
    EXPECT_FALSE(error);
}

TEST(ViewportControls, CameraSpeedBoostAndCancellation)
{
    WorldDocument          document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    controller.settings.speed = 2.f;
    controller.BeginNavigation(ViewportNavigation::LOOK, {}, 600);
    EXPECT_TRUE(controller.NavigationKey('W', true));
    controller.Tick(1);
    EXPECT_NEAR(controller.camera.position.z, 3.f, 1.e-5f);
    controller.NavigationKey(0x10, true);
    controller.Tick(1);
    EXPECT_NEAR(controller.camera.position.z, -5.f, 1.e-5f);
    controller.Cancel();
    controller.Tick(1);
    EXPECT_NEAR(controller.camera.position.z, -5.f, 1.e-5f);
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(commands.GetUndoCount(), 0u);
}

TEST(ViewportControls, LookPanOrbitFocusAndPlayRemainEditorOnly)
{
    WorldDocument document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto         *actor = document.GetWorld()->CreateActor("Focus target");
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({2, 1, 0});
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    controller.BeginNavigation(ViewportNavigation::LOOK, {400, 300}, 600);
    controller.MovePointer({440, 280});
    controller.Tick(0);
    EXPECT_NEAR(controller.camera.yaw, 10.f * .01745329252f, 1.e-5f);
    EXPECT_GT(controller.camera.pitch, 0);
    controller.Release();
    controller.Tick(0);
    const auto before = controller.camera.position;
    controller.BeginNavigation(ViewportNavigation::PAN, {400, 300}, 600);
    controller.MovePointer({430, 300});
    controller.Tick(0);
    EXPECT_LT((controller.camera.position - before).Dot(controller.camera.Right()), 0);
    EXPECT_TRUE(controller.FocusSelection());
    Vector2 projected;
    ASSERT_TRUE(controller.camera.Project({2, 1, 0}, {800, 600}, projected));
    EXPECT_NEAR(projected.x, 400, .001f);
    EXPECT_NEAR(projected.y, 300, .001f);
    controller.BeginNavigation(ViewportNavigation::ORBIT, {400, 300}, 600);
    const float distance = (controller.camera.position - controller.camera.pivot).Length();
    controller.MovePointer({460, 320});
    controller.Tick(0);
    EXPECT_NEAR((controller.camera.position - controller.camera.pivot).Length(), distance, .0001f);
    const auto editPosition = controller.camera.position;
    controller.SetEditing(false);
    EXPECT_FALSE(controller.HasGesture());
    controller.BeginNavigation(ViewportNavigation::LOOK, {}, 600);
    EXPECT_FALSE(controller.HasGesture());
    controller.SetEditing(true);
    EXPECT_LT((controller.camera.position - editPosition).Length(), .0001f);
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(commands.GetUndoCount(), 0u);
}

TEST(ViewportControls, RotationSnapAndScalePreserveSigns)
{
    GizmoDrawContext context;
    context.extent = {800, 600};
    context.tool   = GizmoTool::ROTATE;
    GizmoDrag   drag;
    std::string error;
    ASSERT_TRUE(drag.Begin(context, GizmoHandle::Z, {480, 300}, {}, {}, error));
    Transform output;
    ASSERT_TRUE(drag.Update({400, 220}, true, {}, output));
    EXPECT_LT((output.rotation * Vector3{1, 0, 0} - Vector3{0, 1, 0}).Length(), 1.e-5f);
    context.tool        = GizmoTool::SCALE;
    context.world.scale = {-1, 2, 3};
    ASSERT_TRUE(drag.Begin(context, GizmoHandle::UNIFORM, {400, 300}, context.world, {}, error));
    ASSERT_TRUE(drag.Update({440, 260}, false, {}, output));
    EXPECT_FLOAT_EQ(output.scale.x, -2);
    EXPECT_FLOAT_EQ(output.scale.y, 4);
    ASSERT_TRUE(drag.Update({0, 700}, false, {}, output));
    EXPECT_LT(output.scale.x, 0);
    EXPECT_GT(output.scale.y, 0);
}

TEST(ViewportControls, HistoryCancelsPreviewBeforeUndoAndDocumentSwitchClearsCommands)
{
    WorldDocument          document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto                  *actor = document.GetWorld()->CreateActor("Target");
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    controller.Release();
    controller.Tick(0);
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({550, 300});
    controller.Tick(0);
    ASSERT_TRUE(commands.Undo());
    EXPECT_FALSE(controller.HasGesture());
    EXPECT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 0);
    controller.Bind(nullptr);
    EXPECT_FALSE(commands.CanRedo());
}

namespace {
    class DeferredSceneDocument final : public WorldDocument {
    public:
        DeferredSceneDocument() : WorldDocument("", WorldDocument::Access::LEGACY_EDITABLE)
        {
        }
        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override
        {
            auto command = WorldDocument::MakeTransformCommand(expected, after);
            return command ? std::make_unique<DeferredCommand>(std::move(command), committed) : nullptr;
        }
        std::function<void()> committed;

    private:
        class DeferredCommand final : public UndoCommand {
        public:
            DeferredCommand(UndoCommandPtr command, std::function<void()> committed)
                : UndoCommand(command->GetName()), command(std::move(command)), committed(std::move(committed))
            {
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                return command->TryDo();
            }
            bool TryUndo() override
            {
                return command->TryUndo();
            }
            CommandExecutionMode GetExecutionMode() const override
            {
                return CommandExecutionMode::HOST_SAFE_TICK;
            }
            std::function<void()> TakeCommittedNotification() override
            {
                return committed;
            }

        private:
            UndoCommandPtr        command;
            std::function<void()> committed;
        };
    };

    class MaskedSceneDocument final : public WorldDocument {
    public:
        MaskedSceneDocument() : WorldDocument("", WorldDocument::Access::LEGACY_EDITABLE)
        {
        }
        uint64_t GetEditRevision() const override
        {
            return revision;
        }
        bool CanEditTransform(const Uuid &id, SceneTransformOperation operation) const override
        {
            return operation == SceneTransformOperation::TRANSLATE && WorldDocument::CanEditTransform(id, operation);
        }
        bool PreviewTransform(const SceneTransformState &expected, const Transform &value) override
        {
            if (expected.revision != revision) {
                return false;
            }
            preview = value;
            ++previewCalls;
            return true;
        }
        bool IsTransformPreviewCurrent(const SceneTransformState &expected, const Transform &last) const override
        {
            return expected.revision == revision && SameSceneTransform(preview ? *preview : expected.local, last);
        }
        bool CancelTransformPreview(const SceneTransformState &expected, const Transform &last) override
        {
            if (!IsTransformPreviewCurrent(expected, last)) {
                return false;
            }
            preview.reset();
            ++cancelCalls;
            if (cancelled)
                cancelled();
            return true;
        }
        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override
        {
            if (expected.revision != revision || preview) {
                return {};
            }
            ++commandCalls;
            return std::make_unique<MaskedCommand>(*this, after);
        }
        std::optional<Transform> opinion;
        std::optional<Transform> preview;
        int                      previewCalls = 0;
        int                      cancelCalls  = 0;
        int                      commandCalls = 0;
        std::function<void()>    cancelled;

    private:
        class MaskedCommand final : public UndoCommand {
        public:
            MaskedCommand(MaskedSceneDocument &document, Transform after)
                : UndoCommand("Set masked opinion"), document(document), lifetime(document.GetEditLifetime()), before(document.opinion), after(after)
            {
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                return Apply(after);
            }
            bool TryUndo() override
            {
                return Apply(before);
            }

        private:
            bool Apply(const std::optional<Transform> &value)
            {
                if (lifetime.expired()) {
                    return false;
                }
                document.opinion = value;
                ++document.revision;
                document.MarkDirty();
                return true;
            }
            MaskedSceneDocument     &document;
            std::weak_ptr<void>      lifetime;
            std::optional<Transform> before;
            Transform                after;
        };
        uint64_t revision = 0;
    };
} // namespace

TEST(ViewportControls, SceneProviderOwnsMaskedPreviewCommitUndoAndCapabilities)
{
    MaskedSceneDocument    document;
    auto                  *actor     = document.GetWorld()->CreateActor("Masked reference");
    auto                  *transform = actor->GetComponent<TransformComponent>();
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    controller.SetTool(GizmoTool::ROTATE);
    EXPECT_FALSE(controller.CanTransform(GizmoTool::ROTATE));
    EXPECT_FALSE(controller.BeginDrag(GizmoHandle::Z, {480, 300}, {800, 600}, {}));
    controller.SetTool(GizmoTool::TRANSLATE);
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {460, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.MovePointer({520, 300});
    EXPECT_EQ(document.previewCalls, 0);
    EXPECT_EQ(transform->GetLocalTransform().translation, Vector3(0, 0, 0));
    EXPECT_FALSE(document.IsDirty());
    controller.Release();
    EXPECT_EQ(document.previewCalls, 0);
    EXPECT_EQ(commands.GetUndoCount(), 0U);
    controller.Tick(0);
    EXPECT_EQ(document.previewCalls, 1);
    ASSERT_EQ(commands.GetUndoCount(), 1U);
    ASSERT_TRUE(document.opinion);
    EXPECT_GT(document.opinion->translation.x, 0.f);
    EXPECT_EQ(document.commandCalls, 1);
    EXPECT_EQ(transform->GetLocalTransform().translation, Vector3(0, 0, 0));
    ASSERT_TRUE(commands.Undo());
    EXPECT_FALSE(document.opinion);
    ASSERT_TRUE(commands.Redo());
    EXPECT_TRUE(document.opinion);
    controller.Bind(nullptr);
}

TEST(ViewportControls, DestroyedSceneCancelsWithoutDereferencingDocument)
{
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    {
        auto  document = std::make_unique<WorldDocument>("", WorldDocument::Access::LEGACY_EDITABLE);
        auto *actor    = document->GetWorld()->CreateActor("Closing document");
        controller.Bind(document.get());
        selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
        ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {460, 300}, {800, 600}, {}));
        controller.MovePointer({500, 300});
        controller.Tick(0);
    }
    EXPECT_FALSE(controller.IsEditing());
    controller.Cancel();
    EXPECT_FALSE(controller.HasGesture());
    EXPECT_EQ(commands.GetUndoCount(), 0U);
    controller.Bind(nullptr);
}

TEST(ViewportControls, PendingPreviewCancelsWithoutCallingProviderAndEachTickEvaluatesOnlyLatestValue)
{
    MaskedSceneDocument    document;
    auto                  *actor = document.GetWorld()->CreateActor("Coalesced preview");
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {460, 300}, {800, 600}, {}));
    controller.MovePointer({480, 300});
    controller.MovePointer({500, 300});
    controller.Cancel();
    controller.Tick(0);
    EXPECT_EQ(document.previewCalls, 0);
    EXPECT_EQ(document.commandCalls, 0);
    EXPECT_FALSE(document.IsDirty());
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {460, 300}, {800, 600}, {}));
    for (int x = 480; x < 520; ++x)
        controller.MovePointer({static_cast<float>(x), 300});
    EXPECT_EQ(document.previewCalls, 0);
    controller.Tick(0);
    EXPECT_EQ(document.previewCalls, 1);
    for (int x = 520; x < 560; ++x)
        controller.MovePointer({static_cast<float>(x), 300});
    controller.Release();
    EXPECT_EQ(document.previewCalls, 1);
    EXPECT_FALSE(commands.CanUndo());
    controller.Tick(0);
    EXPECT_EQ(document.previewCalls, 2);
    EXPECT_EQ(document.commandCalls, 1);
    EXPECT_EQ(commands.GetUndoCount(), 1U);
    EXPECT_FALSE(controller.HasGesture());
}

TEST(ViewportControls, SelectionChangeWhileRestoringPreviewCancelsThePendingCommit)
{
    MaskedSceneDocument    document;
    auto                  *actor = document.GetWorld()->CreateActor("Target");
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    ASSERT_EQ(document.previewCalls, 1);
    document.cancelled = [&]() { selection.Clear(); };
    controller.Release();
    controller.Tick(0);
    EXPECT_FALSE(controller.HasGesture());
    EXPECT_EQ(document.commandCalls, 0);
    EXPECT_FALSE(commands.CanUndo());
    EXPECT_FALSE(document.IsDirty());
}

TEST(ViewportControls, DeferredReleaseRestoresPreviewAndPublishesHistoryBeforeNotification)
{
    DeferredSceneDocument  document;
    auto                  *actor     = document.GetWorld()->CreateActor("Deferred target");
    auto                  *transform = actor->GetComponent<TransformComponent>();
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    UndoCommandPtr                     queued;
    CommandService::CompletionCallback complete;
    commands.SetExecutionDispatcher([&](UndoCommandPtr command, CommandService::CompletionCallback completion) {
        queued   = std::move(command);
        complete = std::move(completion);
        return true;
    });
    uint32_t notifications = 0;
    document.committed     = [&]() {
        EXPECT_EQ(commands.GetUndoCount(), 1U);
        EXPECT_TRUE(document.IsDirty());
        EXPECT_GT(transform->GetLocalTranslation().x, 0.0F);
        ++notifications;
    };
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    const auto after = transform->GetLocalTransform();
    controller.Release();
    controller.Tick(0);
    ASSERT_NE(queued, nullptr);
    EXPECT_EQ(queued->GetExecutionMode(), CommandExecutionMode::HOST_SAFE_TICK);
    EXPECT_EQ(commands.GetUndoCount(), 0U);
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(transform->GetLocalTranslation(), Vector3{});
    EXPECT_EQ(notifications, 0U);
    ASSERT_TRUE(commands.Execute(std::move(queued)));
    complete(CommandCompletion::SUCCEEDED);
    EXPECT_EQ(notifications, 1U);
    EXPECT_TRUE(SameSceneTransform(transform->GetLocalTransform(), after));
    EXPECT_TRUE(controller.Error().empty());
}

TEST(ViewportControls, DeferredReleaseWithoutDispatcherRejectsWithoutLeavingPreview)
{
    DeferredSceneDocument  document;
    auto                  *actor = document.GetWorld()->CreateActor("Rejected target");
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    controller.Release();
    controller.Tick(0);
    EXPECT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation(), Vector3{});
    EXPECT_FALSE(document.IsDirty());
    EXPECT_FALSE(commands.CanUndo());
    EXPECT_FALSE(controller.Error().empty());
}

TEST(ViewportControls, DeferredNotificationCanDestroyViewportBeforeCompletion)
{
    DeferredSceneDocument  document;
    auto                  *actor = document.GetWorld()->CreateActor("Closing viewport");
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    auto                   controller = std::make_unique<ViewportController>(selection, commands, changes);
    controller->Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    UndoCommandPtr                     queued;
    CommandService::CompletionCallback complete;
    commands.SetExecutionDispatcher([&](UndoCommandPtr command, CommandService::CompletionCallback completion) {
        queued   = std::move(command);
        complete = std::move(completion);
        return true;
    });
    document.committed = [&]() {
        EXPECT_EQ(commands.GetUndoCount(), 1U);
        controller.reset();
    };
    ASSERT_TRUE(controller->BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller->MovePointer({500, 300});
    controller->Tick(0);
    controller->Release();
    controller->Tick(0);
    ASSERT_NE(queued, nullptr);
    const auto revision = changes.GetRevision();
    ASSERT_TRUE(commands.Execute(std::move(queued)));
    EXPECT_EQ(controller, nullptr);
    complete(CommandCompletion::SUCCEEDED);
    EXPECT_EQ(changes.GetRevision(), revision);
}

TEST(ViewportControls, DeferredCompletionDoesNotNotifyAReplacementBinding)
{
    DeferredSceneDocument  document;
    WorldDocument          replacement("", WorldDocument::Access::LEGACY_EDITABLE);
    auto                  *actor = document.GetWorld()->CreateActor("Previous document");
    SelectionService       selection;
    CommandService         commands;
    PropertyChangeNotifier changes;
    ViewportController     controller(selection, commands, changes);
    controller.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    UndoCommandPtr                     queued;
    CommandService::CompletionCallback complete;
    commands.SetExecutionDispatcher([&](UndoCommandPtr command, CommandService::CompletionCallback completion) {
        queued   = std::move(command);
        complete = std::move(completion);
        return true;
    });
    ASSERT_TRUE(controller.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    controller.MovePointer({500, 300});
    controller.Tick(0);
    controller.Release();
    controller.Tick(0);
    ASSERT_NE(queued, nullptr);
    controller.Bind(&replacement);
    const auto revision = changes.GetRevision();
    queued.reset();
    complete(CommandCompletion::CANCELLED);
    EXPECT_EQ(changes.GetRevision(), revision);
    EXPECT_TRUE(controller.Error().empty());
    EXPECT_FALSE(commands.CanUndo());
}
