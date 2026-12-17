#include <particle/editor/ParticleEditor.h>

#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetPreviewProvider.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <editor/ui/UiDraw.h>
#include <editor/ui/UiTheme.h>
#include <editor/widgets/ReflectedFormView.h>
#include <editor/widgets/UiSkin.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <particle/ParticleKernels.h>
#include <particle/ParticlePool.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/assets/ParticlePreviewEffectRegistry.h>
#include <particle/assets/ParticleReflectJson.h>
#include <particle/assets/ParticleReflection.h>
#include <ui/text/UITextSystem.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string_view>

namespace sky::particle::editor {
    namespace {
        constexpr const char *TAG = "ParticleEditor";

        uint32_t PackColor(const Color &color)
        {
            const auto channel = [](float value) { return uint32_t(std::clamp(value, 0.f, 1.f) * 255.f + .5f); };
            return sky::editor::uidraw::RGB(channel(color.r), channel(color.g), channel(color.b), channel(color.a));
        }

        std::vector<ParticleStageOpNode> *GetStageOpVector(ParticleEmitterDesc &emitter, ParticleStage stage) noexcept
        {
            switch (stage) {
            case ParticleStage::EMITTER_INIT:   return &emitter.emitterInit;
            case ParticleStage::EMITTER_UPDATE: return &emitter.emitterUpdate;
            case ParticleStage::PARTICLE_SPAWN: return &emitter.particleSpawn;
            case ParticleStage::SOLVER_UPDATE:  return &emitter.solverUpdate;
            default:                            return nullptr;
            }
        }

        const std::vector<ParticleStageOpNode> *GetStageOpVector(const ParticleEmitterDesc &emitter, ParticleStage stage) noexcept
        {
            switch (stage) {
            case ParticleStage::EMITTER_INIT:   return &emitter.emitterInit;
            case ParticleStage::EMITTER_UPDATE: return &emitter.emitterUpdate;
            case ParticleStage::PARTICLE_SPAWN: return &emitter.particleSpawn;
            case ParticleStage::SOLVER_UPDATE:  return &emitter.solverUpdate;
            default:                            return nullptr;
            }
        }

        std::string StageDisplayName(ParticleStage stage)
        {
            switch (stage) {
            case ParticleStage::EMITTER_INIT:   return "Emitter Init";
            case ParticleStage::EMITTER_UPDATE: return "Emitter Update";
            case ParticleStage::PARTICLE_SPAWN: return "Particle Spawn";
            case ParticleStage::SOLVER_UPDATE:  return "Solver Update";
            case ParticleStage::RENDER:         return "Renderers";
            default:                            return "Stage";
            }
        }

        std::string OpNodeLabel(const ParticleStageOpNode &node)
        {
            const auto *entry = ParticleOpCatalog::Get()->FindOpByCode(GetOpCode(node.payload));
            const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
            std::string label = tNode && tNode->info ? std::string(tNode->info->name) : std::string("Op");
            if (!node.name.GetStr().empty())
                label = std::string(node.name.GetStr()) + " (" + label + ")";
            if (!node.enabled)
                label = "[OFF] " + label;
            return label;
        }

        std::string RendererNodeLabel(const ParticleRendererNode &node)
        {
            const auto *entry = ParticleOpCatalog::Get()->FindRendererByType(GetRendererType(node.payload));
            const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
            std::string label = tNode && tNode->info ? std::string(tNode->info->name) : std::string("Renderer");
            if (!node.name.GetStr().empty())
                label = std::string(node.name.GetStr()) + " (" + label + ")";
            if (!node.enabled)
                label = "[OFF] " + label;
            return label;
        }
    } // namespace

    ParticleSourceStorage ParticleEffectStorage(const Uuid &asset)
    {
        return sky::editor::MakeAssetSourceStorage(asset, MAX_PARTICLE_SOURCE_BYTES);
    }

    class ParticleDocument::Edit final : public sky::editor::UndoCommand {
    public:
        Edit(ParticleDocument &document, std::string label, ParticleSystemDesc next)
            : UndoCommand(std::move(label)), document(document), before(document.Effect()), after(std::move(next))
        {
        }
        void Do() override
        {
            document.SetEffect(after);
        }
        void Undo() override
        {
            document.SetEffect(before);
        }

    private:
        ParticleDocument   &document;
        ParticleSystemDesc  before, after;
    };

    ParticleDocument::ParticleDocument(Uuid inAsset, ParticleSourceStorage inStorage)
        : Document(inAsset.ToString()), asset(inAsset), storage(std::move(inStorage))
    {
    }
    ParticleDocument::ParticleDocument(Uuid inAsset) : ParticleDocument(inAsset, ParticleEffectStorage(inAsset))
    {
    }
    ParticleDocument::~ParticleDocument()
    {
        commands.Clear();
    }
    bool ParticleDocument::Load()
    {
        std::string text, error;
        const auto  status = storage.read ? storage.read(text) : FileOperationStatus{FileOperationError::Unsupported, "Particle reader unavailable"};
        if (!status) {
            lastError = status.message;
            return false;
        }
        ParticleSystemDesc next;
        if (!ParseParticleSystemJson(text, next, error)) {
            lastError = error;
            return false;
        }
        auto nextCompiled = CompileParticleSystem(next);
        if (!nextCompiled.succeeded) {
            lastError = nextCompiled.diagnostics.empty() ? "Particle compilation failed" : nextCompiled.diagnostics.front().message;
            return false;
        }
        if (!WriteParticleSystemJson(next, text, error)) {
            lastError = error.empty() ? "Particle source cannot be serialized" : error;
            return false;
        }
        effect   = std::move(next);
        compiled = std::move(nextCompiled);
        lastError.clear();
        state.Loaded(*this, commands, std::move(text));
        return true;
    }
    bool ParticleDocument::Save()
    {
        if (!state.BeginSave(lastError))
            return false;
        compiled = CompileParticleSystem(effect);
        if (!compiled.succeeded) {
            lastError = compiled.diagnostics.empty() ? "Particle compilation failed" : compiled.diagnostics.front().message;
            return false;
        }
        std::string text, serErr;
        if (!WriteParticleSystemJson(effect, text, serErr)) {
            lastError = serErr.empty() ? "Particle source cannot be serialized" : serErr;
            return false;
        }
        const auto status = storage.write ? storage.write(text) : FileOperationStatus{FileOperationError::Unsupported, "Particle writer unavailable"};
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
    void ParticleDocument::RequestSave()
    {
        state.RequestSave();
    }
    bool ParticleDocument::FlushPendingSave()
    {
        if (!state.IsSavePending())
            return true;
        return Save();
    }
    bool ParticleDocument::IsSavePending() const
    {
        return state.IsSavePending();
    }
    bool ParticleDocument::IsLoaded() const
    {
        return state.IsLoaded();
    }
    const ParticleSystemDesc &ParticleDocument::Effect() const
    {
        return effect;
    }
    ParticleSystemDesc &ParticleDocument::Effect()
    {
        return effect;
    }
    const ParticleCompileResult &ParticleDocument::Compiled() const
    {
        return compiled;
    }
    const std::string &ParticleDocument::LastError() const
    {
        return lastError;
    }
    uint64_t ParticleDocument::Revision() const
    {
        return state.Revision();
    }
    const Uuid &ParticleDocument::AssetId() const
    {
        return asset;
    }
    sky::editor::CommandService &ParticleDocument::Commands()
    {
        return commands;
    }
    void ParticleDocument::MarkEdited()
    {
        compiled = CompileParticleSystem(effect);
        if (!compiled.succeeded)
            lastError = compiled.diagnostics.empty() ? "Particle compilation failed" : compiled.diagnostics.front().message;
        else
            lastError.clear();
        std::string encoded, serErr;
        const bool  valid = WriteParticleSystemJson(effect, encoded, serErr);
        state.Changed(*this, encoded, valid);
    }
    void ParticleDocument::SetEffect(const ParticleSystemDesc &next)
    {
        effect = next;
        MarkEdited();
    }
    sky::editor::UndoCommandPtr ParticleDocument::MakeEdit(std::string label, ParticleSystemDesc next)
    {
        std::string current, encoded, errA, errB;
        if (WriteParticleSystemJson(effect, current, errA) && WriteParticleSystemJson(next, encoded, errB) && current == encoded) {
            lastError.clear();
            return {};
        }
        return std::make_unique<Edit>(*this, std::move(label), std::move(next));
    }
    bool ParticleDocument::Apply(std::string label, ParticleSystemDesc next)
    {
        auto command = MakeEdit(std::move(label), std::move(next));
        return command ? commands.Execute(std::move(command)) : lastError.empty();
    }
    void ParticleDocument::ReplaceEffect(ParticleSystemDesc next)
    {
        Apply("Edit Particle system", std::move(next));
    }

    class ParticlePreviewSession {
    public:
        class Preview;
        class RenderPreview;

        explicit ParticlePreviewSession(ParticleDocument &document);
        ~ParticlePreviewSession();
        void                   Tick(float delta);
        void                   Resize(uint32_t width, uint32_t height);
        void                   Paint(sky::ui::UIPaintContext &context, const sky::ui::UIRect &rect, sky::ui::UITextSystem *text) const;
        sky::ui::UIEventResult Pointer(const sky::ui::UIPointerEvent &event, const sky::ui::UIRect &rect);
        bool                   WantsPointerCapture() const;
        const std::string     &Diagnostic() const;

    private:
        void SyncEffect();

        ParticleDocument              &document;
        std::unique_ptr<Preview>       preview;
        std::unique_ptr<RenderPreview> render;
        uint64_t                       revision     = 0u;
        float                          lastPointerX = 0.f, lastPointerY = 0.f;
        bool                           orbiting     = false;
    };

    class ParticlePreviewSession::Preview {
    public:
        struct SimEmitter {
            CompiledEmitterProgram program;
            EmitterRuntimeState    state;
            CpuParticlePool        pool;
            bool                   active = true;
        };

        void Reset(const ParticleCompileResult &compiled)
        {
            emitters.clear();
            defaultParams.clear();
            if (!compiled.succeeded)
                return;
            for (const auto &def : compiled.system.userParameters)
                defaultParams.push_back(
                    ParticleUserParamValue{def.name, def.type, def.floatDefault, def.vec3Default, def.colorDefault, def.boolDefault});
            bool hasSolo = false;
            for (const auto &prog : compiled.system.emitters) {
                if (prog.solo) {
                    hasSolo = true;
                    break;
                }
            }
            uint32_t seed = 1337u;
            for (const auto &prog : compiled.system.emitters) {
                SimEmitter em;
                em.program = prog;
                em.active  = hasSolo ? prog.solo : prog.enabled;
                ParticleKernels::ExecuteEmitterInit(em.program, seed++, em.state);
                em.pool.Init(em.program.capacity);
                if (em.active && em.program.control.warmupSeconds > 0.f) {
                    EmitterFrameInput warmIn;
                    warmIn.resolvedUserParams = defaultParams;
                    ParticleKernels::ExecuteCpuWarmup(em.program, warmIn, em.state, em.pool);
                }
                emitters.push_back(std::move(em));
            }
        }
        void Tick(float delta)
        {
            const auto start = std::chrono::steady_clock::now();
            const float dt   = std::max(0.f, delta);
            for (auto &em : emitters) {
                if (!em.active)
                    continue;
                EmitterFrameInput in;
                in.deltaSeconds       = dt;
                in.resolvedUserParams = defaultParams;
                EmitterStepOutput out;
                ParticleKernels::ExecuteEmitterUpdate(em.program, in, em.pool.aliveCount, em.state, out);
                if (out.shouldSimulate) {
                    ParticleKernels::ExecuteParticleSpawn(em.program, out.header, out.dynamicArena, em.pool, nullptr);
                    ParticleKernels::ExecuteSolverUpdate(em.program, out.header, out.dynamicArena, em.pool, nullptr);
                }
            }
            simMilliseconds = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
        }
        uint32_t Alive() const
        {
            uint32_t count = 0u;
            for (const auto &em : emitters)
                count += em.pool.aliveCount;
            return count;
        }
        float SimMilliseconds() const
        {
            return simMilliseconds;
        }
        void Paint(sky::ui::UIPaintContext &context, const sky::ui::UIRect &rect, sky::ui::UITextSystem *text) const
        {
            const auto &theme = sky::editor::GetDefaultUiTheme();
            context.AddRect(rect, sky::editor::uidraw::color::Field);
            const sky::ui::UIPoint center{(rect.left + rect.right) * .5f, (rect.top + rect.bottom) * .5f};
            const float            scale = std::min(rect.Width(), rect.Height()) / 24.f;
            for (const auto &em : emitters) {
                if (!em.active)
                    continue;
                for (const uint32_t slot : em.pool.alive) {
                    const float size = std::max(theme.metrics.controlPad * .5f, em.pool.sizes[slot] * scale);
                    const float x    = center.x + em.pool.positions[slot].x * scale;
                    const float y    = center.y - em.pool.positions[slot].y * scale;
                    if (x < rect.left - size || x > rect.right + size || y < rect.top - size || y > rect.bottom + size)
                        continue;
                    context.AddRect({x - size * .5f, y - size * .5f, x + size * .5f, y + size * .5f}, PackColor(em.pool.colors[slot]));
                }
            }
            if (text) {
                const std::string stats = "Particles " + std::to_string(Alive()) + "  emitters " + std::to_string(emitters.size()) + "  sim " +
                                          std::to_string(SimMilliseconds()) + " ms";
                sky::editor::uidraw::Text(
                    context, stats, theme.fonts.label,
                    {rect.left + theme.metrics.controlPad, rect.top + theme.metrics.controlPad, rect.right, rect.top + theme.metrics.rowHeight},
                    theme.colors.text, text);
            }
        }

    private:
        std::vector<SimEmitter>             emitters;
        std::vector<ParticleUserParamValue> defaultParams;
        float                               simMilliseconds = 0.f;
    };

    namespace {
        const TypeNode *ParticleComponentType()
        {
            const auto *node = SerializationContext::Get()->FindType("ParticleComponent");
            if (!node || !node->info || !ComponentFactory::Get()->Contains(node->info->registeredId))
                return nullptr;
            return node;
        }
        bool SetParticleField(ComponentBase *component, const TypeNode &, std::string_view name, const Any &value)
        {
            return component && component->SetPersistentField(name, value);
        }
    } // namespace

    class ParticlePreviewSession::RenderPreview {
    public:
        bool Init(const Uuid &effect, uint32_t inWidth, uint32_t inHeight)
        {
            Close();
            effectUuid     = effect;
            width          = std::max(1u, inWidth);
            height         = std::max(1u, inHeight);
            auto *provider = sky::editor::AssetPreviewProviderRegistry::Get()->GetProvider();
            if (!provider) {
                diagnostic = "Preview renderer is unavailable";
                return false;
            }
            const auto *registration = WorldSubSystemRegistry::Get().GetRegistration(Name("Particle"));
            if (!registration) {
                diagnostic = "Particle.World provider is unavailable";
                return false;
            }
            auto next   = WorldPtr(World::CreateWorld());
            auto system = registration->factory(*next, {});
            if (!system) {
                diagnostic = "Cannot create preview Particle subsystem";
                return false;
            }
            next->AddSubSystem(Name("Particle"), system.release());
            auto character = std::make_unique<Actor>(Uuid::Create());
            character->SetName("Particle preview");
            const auto *type      = ParticleComponentType();
            auto       *component = type ? character->AddComponent(type->info->registeredId) : nullptr;
            if (!component || !SetParticleField(component, *type, "effect", Any(effect)) ||
                !SetParticleField(component, *type, "autoplay", Any(true)) || !SetParticleField(component, *type, "loop", Any(true))) {
                diagnostic = "Registered Particle component does not provide the preview property contract";
                return false;
            }
            if (!next->AttachToWorld(std::move(character))) {
                diagnostic = "Cannot attach preview particle actor";
                return false;
            }
            camera.Focus({0.f, 0.f, 0.f});
            auto created = provider->CreateSession({next, camera, width, height});
            if (const auto *error = std::get_if<sky::editor::AssetPreviewError>(&created)) {
                diagnostic = error->message;
                return false;
            }
            session      = std::get<sky::editor::AssetPreviewHandle>(created);
            world        = std::move(next);
            previewWorld = world->GetRuntimeId();
            world->StartSimulation();
            return true;
        }
        void SetEffect(std::shared_ptr<const ParticleEffectAssetData> data)
        {
            if (previewWorld)
                ParticlePreviewEffectRegistry::Get()->Set(previewWorld, effectUuid, std::move(data));
        }
        void Close()
        {
            ParticlePreviewEffectRegistry::Get()->Clear(previewWorld, effectUuid);
            previewWorld = {};
            if (world) {
                world->StopSimulation();
                if (auto *provider = sky::editor::AssetPreviewProviderRegistry::Get()->GetProvider())
                    provider->CloseSession(session);
            }
            session = {};
            world.Reset(nullptr);
            texture = 0u;
            ready   = false;
        }
        void Resize(uint32_t inWidth, uint32_t inHeight)
        {
            width  = std::max(1u, inWidth);
            height = std::max(1u, inHeight);
        }
        void Tick(float delta)
        {
            if (!world)
                return;
            world->Tick(std::isfinite(delta) && delta >= 0.f ? delta : 0.f);
            auto *provider = sky::editor::AssetPreviewProviderRegistry::Get()->GetProvider();
            if (!provider) {
                diagnostic = "Preview renderer was closed";
                texture    = 0u;
                ready      = false;
                return;
            }
            const auto resized = provider->Resize(session, width, height);
            const auto updated = provider->Update(session, camera);
            const auto state   = provider->Status(session);
            if (const auto *error = std::get_if<sky::editor::AssetPreviewError>(&resized))
                diagnostic = error->message;
            if (const auto *error = std::get_if<sky::editor::AssetPreviewError>(&updated))
                diagnostic = error->message;
            if (const auto *error = std::get_if<sky::editor::AssetPreviewError>(&state)) {
                diagnostic = error->message;
                texture    = 0u;
                ready      = false;
            } else {
                const auto &status = std::get<sky::editor::AssetPreviewStatus>(state);
                texture            = status.texture;
                ready              = status.state == sky::editor::AssetPreviewState::Ready && texture != 0u;
                if (!status.diagnostic.empty())
                    diagnostic = status.diagnostic;
            }
        }
        bool Available() const { return world != nullptr; }
        sky::editor::EditorCamera &Camera() { return camera; }
        bool Ready() const { return ready; }
        uint32_t Texture() const { return texture; }
        const std::string &Diagnostic() const { return diagnostic; }

    private:
        WorldPtr                        world;
        Uuid                            effectUuid;
        Uuid                            previewWorld;
        sky::editor::AssetPreviewHandle session;
        sky::editor::EditorCamera       camera;
        uint32_t                        width = 512u, height = 512u;
        uint32_t                        texture = 0u;
        bool                            ready   = false;
        std::string                     diagnostic;
    };

    ParticlePreviewSession::ParticlePreviewSession(ParticleDocument &inDocument)
        : document(inDocument), preview(std::make_unique<Preview>()), render(std::make_unique<RenderPreview>())
    {
        if (!render->Init(document.AssetId(), 512u, 512u))
            LOG_W(TAG, "render preview unavailable: %s", render->Diagnostic().c_str());
        SyncEffect();
        preview->Reset(document.Compiled());
        revision = document.Revision();
    }
    ParticlePreviewSession::~ParticlePreviewSession()
    {
        render->Close();
    }
    void ParticlePreviewSession::SyncEffect()
    {
        auto        data     = std::make_shared<ParticleEffectAssetData>();
        const auto &compiled = document.Compiled();
        data->version        = document.Effect().schemaVersion;
        data->system         = compiled.system;
        data->valid          = compiled.succeeded;
        render->SetEffect(std::move(data));
    }
    void ParticlePreviewSession::Tick(float delta)
    {
        if (revision != document.Revision()) {
            revision = document.Revision();
            SyncEffect();
            preview->Reset(document.Compiled());
        }
        const bool useRender = render->Available();
        if (useRender)
            render->Tick(delta);
        if (!useRender || !render->Ready())
            preview->Tick(delta);
    }
    void ParticlePreviewSession::Resize(uint32_t width, uint32_t height)
    {
        render->Resize(width, height);
    }
    void ParticlePreviewSession::Paint(sky::ui::UIPaintContext &context, const sky::ui::UIRect &rect, sky::ui::UITextSystem *text) const
    {
        const auto &theme = sky::editor::GetDefaultUiTheme();
        if (render->Ready() && render->Texture())
            context.AddTexturedQuad(rect, {0.f, 0.f, 1.f, 1.f}, render->Texture(), theme.colors.white);
        else
            preview->Paint(context, rect, text);
        std::string message = document.LastError();
        if (message.empty() && !render->Available())
            message = Diagnostic();
        if (!message.empty() && text)
            sky::editor::uidraw::Text(context, message, theme.fonts.label, rect, theme.colors.error, text,
                                      sky::editor::uidraw::HAlign::Center, sky::editor::uidraw::VAlign::Bottom);
    }
    sky::ui::UIEventResult ParticlePreviewSession::Pointer(const sky::ui::UIPointerEvent &event, const sky::ui::UIRect &rect)
    {
        if (event.action == sky::ui::UIPointerAction::UP && orbiting) {
            orbiting = false;
            return sky::ui::UIEventResult::HANDLED;
        }
        if (!render->Available() || !rect.Contains(event.x, event.y))
            return sky::ui::UIEventResult::UNHANDLED;
        if (event.action == sky::ui::UIPointerAction::DOWN && event.button == 0) {
            orbiting     = true;
            lastPointerX = event.x;
            lastPointerY = event.y;
            return sky::ui::UIEventResult::HANDLED;
        }
        if (event.action == sky::ui::UIPointerAction::MOVE && orbiting) {
            render->Camera().Look(event.x - lastPointerX, event.y - lastPointerY, .005f, true);
            lastPointerX = event.x;
            lastPointerY = event.y;
            return sky::ui::UIEventResult::HANDLED;
        }
        if (event.action == sky::ui::UIPointerAction::WHEEL && event.wheelDelta != 0.f) {
            render->Camera().Dolly(event.wheelDelta * .1f);
            return sky::ui::UIEventResult::HANDLED;
        }
        return sky::ui::UIEventResult::UNHANDLED;
    }
    bool ParticlePreviewSession::WantsPointerCapture() const { return orbiting; }
    const std::string &ParticlePreviewSession::Diagnostic() const { return render->Diagnostic(); }

    class ParticlePreviewView final : public sky::ui::UIElement {
    public:
        ParticlePreviewView(ParticlePreviewSession &session, sky::ui::UITextSystem *text) : session(session), text(text) {}
        void OnPaint(sky::ui::UIPaintContext &context) override { session.Paint(context, GetBounds(), text); }
        void ArrangeChildren(const sky::ui::UIRect &content) override
        {
            session.Resize(static_cast<uint32_t>(std::max(1.f, content.Width())), static_cast<uint32_t>(std::max(1.f, content.Height())));
        }
        sky::ui::UIEventResult OnPointerEvent(const sky::ui::UIPointerEvent &event) override { return session.Pointer(event, GetBounds()); }
        bool WantsPointerCapture() const override { return session.WantsPointerCapture(); }

    private:
        ParticlePreviewSession &session;
        sky::ui::UITextSystem  *text = nullptr;
    };

    class ParticleEditorView::StackView final : public sky::ui::UIElement {
    public:
        struct Selection {
            int           emitter  = -1;
            ParticleStage stage    = ParticleStage::END;
            int           stageIdx = -1;
        };
        using Command = std::function<void(Selection)>;

        StackView(ParticleDocument &document, Command command) : document(document), command(std::move(command)) {}
        void SetSelection(int emitter, ParticleStage stage, int stageIdx)
        {
            selectedEmitter  = emitter;
            selectedStage    = stage;
            selectedStageIdx = stageIdx;
            MarkPaintDirty();
        }
        void ArrangeChildren(const sky::ui::UIRect &) override { MarkPaintDirty(); }
        sky::ui::UIEventResult OnPointerEvent(const sky::ui::UIPointerEvent &event) override
        {
            if (!GetBounds().Contains(event.x, event.y))
                return sky::ui::UIEventResult::UNHANDLED;
            if (event.action == sky::ui::UIPointerAction::WHEEL) {
                scroll = std::clamp(scroll - event.wheelDelta * sky::editor::GetDefaultUiTheme().metrics.rowHeight, 0.f, maxScroll);
                MarkPaintDirty();
                return sky::ui::UIEventResult::HANDLED;
            }
            if (event.action != sky::ui::UIPointerAction::DOWN)
                return sky::ui::UIEventResult::UNHANDLED;
            for (const auto &row : rows) {
                if (!row.rect.Contains(event.x, event.y))
                    continue;
                command(row.selection);
                return sky::ui::UIEventResult::HANDLED;
            }
            return sky::ui::UIEventResult::UNHANDLED;
        }
        void OnPaint(sky::ui::UIPaintContext &context) override
        {
            const auto               &theme = sky::editor::GetDefaultUiTheme();
            const sky::editor::UiSkin skin(theme, text);
            skin.DrawPanel(context, GetBounds(), {}, false);
            const auto content = GetBounds();
            context.PushClip(content);
            rows.clear();
            scroll                = std::clamp(scroll, 0.f, maxScroll);
            float       y         = content.top + theme.metrics.controlPad - scroll;
            const float rowHeight = theme.metrics.rowHeight;
            const float indent    = theme.metrics.indentX;

            auto row = [&](Selection sel, int depth, const std::string &label, bool selected) {
                sky::ui::UIRect rect{content.left + theme.metrics.controlPad + depth * indent, y, content.right - theme.metrics.controlPad,
                                     y + rowHeight};
                skin.DrawRow(context, rect, selected ? sky::editor::RowState::Selected : sky::editor::RowState::Normal);
                if (text)
                    sky::editor::uidraw::Text(context, label, theme.fonts.label,
                                              {rect.left + theme.metrics.controlPad, rect.top, rect.right, rect.bottom},
                                              selected ? theme.colors.textOnAccent : theme.colors.text, text, sky::editor::uidraw::HAlign::Left,
                                              sky::editor::uidraw::VAlign::Middle, true);
                rows.push_back({sel, rect});
                y += rowHeight;
            };

            row(Selection{-1, ParticleStage::END, -1}, 0, "Particle System", selectedEmitter < 0);

            const auto &emitters = document.Effect().emitters;
            for (int e = 0; e < static_cast<int>(emitters.size()); ++e) {
                const auto &em    = emitters[e];
                std::string label = std::string(em.name.GetStr());
                label += (em.simTarget == ParticleSimTarget::GPU) ? " [GPU]" : " [CPU]";
                if (em.solo)
                    label += " [S]";
                else if (!em.enabled)
                    label += " [OFF]";
                row(Selection{e, ParticleStage::END, -1}, 1, label, selectedEmitter == e && selectedStage == ParticleStage::END);
                if (selectedEmitter != e)
                    continue;

                for (const ParticleStage stage :
                     {ParticleStage::EMITTER_INIT, ParticleStage::EMITTER_UPDATE, ParticleStage::PARTICLE_SPAWN, ParticleStage::SOLVER_UPDATE}) {
                    const auto *ops = GetStageOpVector(em, stage);
                    row(Selection{e, stage, -1}, 2, StageDisplayName(stage) + " (" + std::to_string(ops ? ops->size() : 0u) + ")",
                        selectedEmitter == e && selectedStage == stage && selectedStageIdx < 0);
                    if (!ops)
                        continue;
                    for (int i = 0; i < static_cast<int>(ops->size()); ++i) {
                        row(Selection{e, stage, i}, 3, OpNodeLabel((*ops)[i]),
                            selectedEmitter == e && selectedStage == stage && selectedStageIdx == i);
                    }
                }
                row(Selection{e, ParticleStage::RENDER, -1}, 2, "Renderers (" + std::to_string(em.renderers.size()) + ")",
                    selectedEmitter == e && selectedStage == ParticleStage::RENDER && selectedStageIdx < 0);
                for (int r = 0; r < static_cast<int>(em.renderers.size()); ++r) {
                    row(Selection{e, ParticleStage::RENDER, r}, 3, RendererNodeLabel(em.renderers[r]),
                        selectedEmitter == e && selectedStage == ParticleStage::RENDER && selectedStageIdx == r);
                }
            }

            context.PopClip();
            maxScroll = std::max(0.f, (y - content.top - theme.metrics.controlPad) - content.Height());
        }
        void SetText(sky::ui::UITextSystem *value) { text = value; }

    private:
        struct Row {
            Selection       selection;
            sky::ui::UIRect rect;
        };
        ParticleDocument      &document;
        Command                command;
        sky::ui::UITextSystem *text = nullptr;
        std::vector<Row>       rows;
        float                  scroll           = 0.f;
        float                  maxScroll        = 0.f;
        int                    selectedEmitter  = -1;
        ParticleStage          selectedStage    = ParticleStage::END;
        int                    selectedStageIdx = -1;
    };

    ParticleEditorView::ParticleEditorView(ParticleDocument &inDocument, sky::ui::UITextSystem *inText, std::string scope)
        : document(inDocument), text(inText), actionScope(std::move(scope))
    {
        const sky::editor::ReflectedFormContext context{document.Commands(), sky::editor::EditorCore::GetPropertyEditors(),
                                                        sky::editor::EditorCore::GetPropertyChanges(), sky::editor::GetDefaultUiTheme()};
        auto stackView = std::make_unique<StackView>(document, [this](StackView::Selection sel) {
            selectedEmitter  = sel.emitter;
            selectedStage    = sel.stage;
            selectedStageIdx = sel.stageIdx;
            BindSelection();
        });
        stack = static_cast<StackView *>(AddChild(std::move(stackView)));
        stack->SetText(text);
        form = static_cast<sky::editor::ReflectedFormView *>(
            AddChild(std::make_unique<sky::editor::ReflectedFormView>(text, "Selected Particle Object", context)));
        form->Form().SetEditCommandFactory([this](const sky::editor::PropertyDescriptor &field, Any value) {
            if (!field.SetValue(value))
                return sky::editor::UndoCommandPtr{};
            return document.MakeEdit("Edit Particle property", editSnapshot);
        });
        form->SetOnEdited([this] { MarkPaintDirty(); });
        beforeHistory = document.Commands().AddBeforeHistoryCallback([this] { Cancel(); });
        if (!actionScope.empty()) {
            const auto addAction = [&](std::string id, std::string label, std::string icon, int order, std::function<void()> invoke) {
                sky::editor::EditorAction action;
                action.id      = std::move(id);
                action.label   = std::move(label);
                action.icon    = std::move(icon);
                action.group   = sky::editor::EditorGroup::History;
                action.menu    = sky::editor::EditorMenu::Edit;
                action.submenu = "Particle";
                action.scope   = actionScope;
                action.order   = order;
                action.enabled = [this] { return !Editing(); };
                action.invoke  = std::move(invoke);
                sky::editor::EditorActionRegistry::Get()->Add(std::move(action));
            };
            addAction("particle.addEmitter", "Add emitter", "speed-up", 30, [this] { AddEmitter(); });
            addAction("particle.addOp", "Add stage op", "speed-up", 31, [this] { AddStageOp(); });
            addAction("particle.addRenderer", "Add renderer", "speed-up", 32, [this] { AddRenderer(); });
            addAction("particle.remove", "Remove selection", "speed-down", 33, [this] { RemoveSelection(); });
            addAction("particle.moveUp", "Move stage item up", "translate", 34, [this] { MoveStageItem(-1); });
            addAction("particle.moveDown", "Move stage item down", "translate", 35, [this] { MoveStageItem(1); });
        }
        BindSelection();
    }

    void ParticleEditorView::AddEmitter()
    {
        auto next   = document.Effect();
        auto preset = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name(("Emitter_" + std::to_string(next.emitters.size() + 1)).c_str()));
        next.emitters.push_back(std::move(preset));
        document.Apply("Add Particle emitter", std::move(next));
        selectedEmitter  = static_cast<int>(document.Effect().emitters.size()) - 1;
        selectedStage    = ParticleStage::END;
        selectedStageIdx = -1;
    }

    void ParticleEditorView::AddStageOp()
    {
        auto next = document.Effect();
        if (selectedEmitter < 0 || selectedEmitter >= static_cast<int>(next.emitters.size()))
            return;
        const ParticleStage targetStage =
            (selectedStage < ParticleStage::RENDER) ? selectedStage : ParticleStage::SOLVER_UPDATE;
        auto *vec = GetStageOpVector(next.emitters[selectedEmitter], targetStage);
        if (!vec)
            return;
        ParticleStageOpNode node;
        node.enabled = true;
        switch (targetStage) {
        case ParticleStage::EMITTER_INIT:   node.name = Name("Lifecycle"); node.payload = EmitterLifecycleOp{}; break;
        case ParticleStage::EMITTER_UPDATE: node.name = Name("SpawnRate"); node.payload = SpawnRateOp{}; break;
        case ParticleStage::PARTICLE_SPAWN: node.name = Name("Init"); node.payload = InitAttributesOp{}; break;
        case ParticleStage::SOLVER_UPDATE:  node.name = Name("Gravity"); node.payload = GravityForceOp{}; break;
        default:                            return;
        }
        vec->push_back(std::move(node));
        selectedStage    = targetStage;
        selectedStageIdx = static_cast<int>(vec->size()) - 1;
        document.Apply("Add Particle stage op", std::move(next));
    }

    void ParticleEditorView::AddRenderer()
    {
        if (selectedEmitter < 0 || selectedEmitter >= static_cast<int>(document.Effect().emitters.size()))
            return;
        auto                 next = document.Effect();
        ParticleRendererNode rNode;
        rNode.name    = Name("Sprite");
        rNode.enabled = true;
        rNode.payload = SpriteRendererConfig{};
        next.emitters[selectedEmitter].renderers.push_back(std::move(rNode));
        selectedStage    = ParticleStage::RENDER;
        selectedStageIdx = static_cast<int>(next.emitters[selectedEmitter].renderers.size()) - 1;
        document.Apply("Add Particle renderer", std::move(next));
    }

    void ParticleEditorView::RemoveSelection()
    {
        auto next = document.Effect();
        if (selectedEmitter < 0 || selectedEmitter >= static_cast<int>(next.emitters.size()))
            return;
        auto &emitter = next.emitters[selectedEmitter];
        if (selectedStage == ParticleStage::RENDER && selectedStageIdx >= 0 && selectedStageIdx < static_cast<int>(emitter.renderers.size())) {
            emitter.renderers.erase(emitter.renderers.begin() + selectedStageIdx);
        } else if (auto *vec = GetStageOpVector(emitter, selectedStage);
                   vec && selectedStageIdx >= 0 && selectedStageIdx < static_cast<int>(vec->size())) {
            vec->erase(vec->begin() + selectedStageIdx);
        } else if (next.emitters.size() > 1u) {
            next.emitters.erase(next.emitters.begin() + selectedEmitter);
        } else {
            return;
        }
        document.Apply("Remove Particle selection", std::move(next));
        selectedEmitter  = std::min(selectedEmitter, static_cast<int>(document.Effect().emitters.size()) - 1);
        selectedStage    = ParticleStage::END;
        selectedStageIdx = -1;
    }

    void ParticleEditorView::MoveStageItem(int direction)
    {
        auto next = document.Effect();
        if (selectedEmitter < 0 || selectedEmitter >= static_cast<int>(next.emitters.size()))
            return;
        auto &emitter = next.emitters[selectedEmitter];
        if (selectedStage == ParticleStage::RENDER) {
            const int target = selectedStageIdx + direction;
            if (selectedStageIdx < 0 || target < 0 || selectedStageIdx >= static_cast<int>(emitter.renderers.size()) ||
                target >= static_cast<int>(emitter.renderers.size()))
                return;
            std::swap(emitter.renderers[selectedStageIdx], emitter.renderers[target]);
            document.Apply("Move Particle renderer", std::move(next));
            selectedStageIdx = target;
            return;
        }
        if (auto *vec = GetStageOpVector(emitter, selectedStage)) {
            const int target = selectedStageIdx + direction;
            if (selectedStageIdx < 0 || target < 0 || selectedStageIdx >= static_cast<int>(vec->size()) || target >= static_cast<int>(vec->size()))
                return;
            std::swap((*vec)[selectedStageIdx], (*vec)[target]);
            document.Apply("Move Particle stage op", std::move(next));
            selectedStageIdx = target;
        }
    }

    void ParticleEditorView::BindSelection()
    {
        if (!form)
            return;
        form->CancelInteractions();
        editSnapshot = document.Effect();
        if (selectedEmitter < 0 || selectedEmitter >= static_cast<int>(editSnapshot.emitters.size())) {
            selectedEmitter  = -1;
            selectedStage    = ParticleStage::END;
            selectedStageIdx = -1;
        }

        const sky::editor::PropertyObject object = [&]() -> sky::editor::PropertyObject {
            if (selectedEmitter >= 0 && selectedEmitter < static_cast<int>(editSnapshot.emitters.size())) {
                auto &emitter = editSnapshot.emitters[selectedEmitter];
                if (selectedStage == ParticleStage::RENDER && selectedStageIdx >= 0 &&
                    selectedStageIdx < static_cast<int>(emitter.renderers.size())) {
                    auto       &rNode = emitter.renderers[selectedStageIdx];
                    const auto *entry = ParticleOpCatalog::Get()->FindRendererByType(GetRendererType(rNode.payload));
                    if (entry)
                        return {entry->extractMut(rNode.payload), sky::GetTypeNode(entry->typeId)};
                } else if (auto *vec = GetStageOpVector(emitter, selectedStage);
                           vec && selectedStageIdx >= 0 && selectedStageIdx < static_cast<int>(vec->size())) {
                    auto       &opNode = (*vec)[selectedStageIdx];
                    const auto *entry  = ParticleOpCatalog::Get()->FindOpByCode(GetOpCode(opNode.payload));
                    if (entry)
                        return {entry->extractMut(opNode.payload), sky::GetTypeNode(entry->typeId)};
                }
                return {&emitter, sky::GetTypeNode(TypeInfo<ParticleEmitterDesc>::RegisteredId())};
            }
            return {&editSnapshot.settings, sky::GetTypeNode(TypeInfo<ParticleSystemSettings>::RegisteredId())};
        }();

        form->Bind(object);
        if (stack)
            stack->SetSelection(selectedEmitter, selectedStage, selectedStageIdx);
        error = document.LastError();
        MarkPaintDirty();
    }

    ParticleEditorView::~ParticleEditorView()
    {
        document.Commands().RemoveBeforeHistoryCallback(beforeHistory);
        for (const auto *id : {"particle.addEmitter", "particle.addOp", "particle.addRenderer", "particle.remove", "particle.moveUp",
                               "particle.moveDown"}) {
            if (!actionScope.empty())
                sky::editor::EditorActionRegistry::Get()->Remove(actionScope, id);
        }
    }

    void ParticleEditorView::OnPaint(sky::ui::UIPaintContext &context)
    {
        context.AddRect(GetBounds(), sky::editor::GetDefaultUiTheme().colors.panel);
    }
    sky::ui::UISize ParticleEditorView::OnMeasure(const sky::ui::UIConstraints &constraints)
    {
        sky::ui::UISize size = constraints.maxSize;
        if (!std::isfinite(size.width))
            size.width = 320.f;
        if (!std::isfinite(size.height))
            size.height = 240.f;
        return size;
    }
    void ParticleEditorView::ArrangeChildren(const sky::ui::UIRect &content)
    {
        if (!form)
            return;
        const auto           &theme = sky::editor::GetDefaultUiTheme();
        const float           pad   = theme.metrics.controlPad;
        const sky::ui::UIRect inner{content.left + pad, content.top + pad, content.right - pad, content.bottom - pad};
        const auto            stackBottom = inner.top + inner.Height() * .45f;
        if (stack)
            stack->Arrange({inner.left, inner.top, inner.right, stackBottom});
        form->Arrange({inner.left, stackBottom + pad, inner.right, inner.bottom});
    }
    sky::ui::UIEventResult ParticleEditorView::OnPointerEvent(const sky::ui::UIPointerEvent &event)
    {
        if (form && (form->WantsPointerCapture() || form->GetBounds().Contains(event.x, event.y))) {
            const auto result = form->OnPointerEvent(event);
            if (result == sky::ui::UIEventResult::HANDLED || form->WantsPointerCapture())
                return result;
        }
        if (stack && stack->GetBounds().Contains(event.x, event.y))
            return stack->OnPointerEvent(event);
        return sky::ui::UIEventResult::UNHANDLED;
    }
    bool ParticleEditorView::WantsPointerCapture() const { return form && form->WantsPointerCapture(); }
    sky::ui::UIEventResult ParticleEditorView::OnKeyEvent(const sky::ui::UIKeyEvent &event)
    {
        return form && form->OnKeyEvent(event) == sky::ui::UIEventResult::HANDLED ? sky::ui::UIEventResult::HANDLED
                                                                                  : sky::ui::UIEventResult::UNHANDLED;
    }
    sky::ui::UIEventResult ParticleEditorView::OnTextInput(const sky::ui::UITextInputEvent &event)
    {
        return form && form->OnTextInput(event) == sky::ui::UIEventResult::HANDLED ? sky::ui::UIEventResult::HANDLED
                                                                                   : sky::ui::UIEventResult::UNHANDLED;
    }
    void ParticleEditorView::OnPointerCancel(uint32_t pointer)
    {
        if (form)
            form->OnPointerCancel(pointer);
    }
    void ParticleEditorView::OnPointerLeave(const sky::ui::UIPointerEvent &event)
    {
        if (form)
            form->OnPointerLeave(event);
    }
    void ParticleEditorView::Tick(float)
    {
        if (boundRevision != document.Revision() && !Editing()) {
            BindSelection();
            boundRevision = document.Revision();
        }
    }
    bool ParticleEditorView::Editing() const { return form && form->HasActiveInteraction(); }
    void ParticleEditorView::Cancel()
    {
        if (form)
            form->CancelInteractions();
    }
    sky::editor::CommandService &ParticleEditorView::History() { return document.Commands(); }
    const std::string &ParticleEditorView::Error() const { return error; }

    namespace {
        class ParticleEditorDocument final : public sky::editor::IAssetViewDocument {
        public:
            explicit ParticleEditorDocument(std::unique_ptr<ParticleDocument> document) : document(std::move(document)) {}
            void SetActionScope(std::string scope) override { actionScope = std::move(scope); }
            bool FitsContentToViewport() const override { return true; }
            std::unique_ptr<sky::ui::UIElement> CreateContent(sky::ui::UITextSystem *text) override
            {
                auto content = std::make_unique<ParticleEditorView>(*document, text, actionScope);
                view         = content.get();
                return content;
            }
            std::unique_ptr<sky::ui::UIElement> CreatePreview(sky::ui::UITextSystem *text) override
            {
                if (!preview)
                    preview = std::make_unique<ParticlePreviewSession>(*document);
                return std::make_unique<ParticlePreviewView>(*preview, text);
            }
            sky::editor::CommandService &History() override { return document->Commands(); }
            bool IsDirty() const override { return document->IsDirty(); }
            bool IsEditing() const override { return view && view->Editing(); }
            void CancelInteractions() override
            {
                if (view)
                    view->Cancel();
            }
            void RequestSave() override { document->RequestSave(); }
            bool IsSavePending() const override { return document->IsSavePending(); }
            std::string Status() const override
            {
                std::string status = document->IsDirty() ? "Unsaved draft. " : "Saved. ";
                if (!document->LastError().empty())
                    return status + document->LastError();
                const auto &compiled = document->Compiled();
                if (!compiled.succeeded && !compiled.diagnostics.empty())
                    return status + compiled.diagnostics.front().message;
                return status + "Particle source is valid";
            }
            void Tick(float delta) override
            {
                if (!IsEditing())
                    document->FlushPendingSave();
                if (view)
                    view->Tick(delta);
                if (preview)
                    preview->Tick(delta);
            }

        private:
            std::unique_ptr<ParticleDocument>       document;
            std::unique_ptr<ParticlePreviewSession> preview;
            std::string                             actionScope;
            ParticleEditorView                     *view = nullptr;
        };

        class ParticleViewProvider final : public sky::editor::IAssetViewProvider {
        public:
            bool UsesDocumentWindow() const override { return true; }
            sky::editor::AssetViewDocument OpenDocument(const Uuid &asset, const std::string &type) override
            {
                if (type != "ParticleEffect")
                    return {};
                auto document = std::make_unique<ParticleDocument>(asset);
                if (!document->Load()) {
                    LOG_W(TAG, "particle document %s load failed: %s", asset.ToString().c_str(), document->LastError().c_str());
                    return {};
                }
                return sky::editor::AssetViewDocument{std::make_unique<ParticleEditorDocument>(std::move(document))};
            }
        };
    } // namespace

    std::unique_ptr<sky::editor::IAssetViewDocument> CreateParticleEditorDocument(const Uuid &asset, const std::string &type)
    {
        ParticleViewProvider provider;
        auto                 opened = provider.OpenDocument(asset, type);
        return std::move(opened.document);
    }
    std::unique_ptr<sky::editor::IAssetViewProvider> CreateParticleViewProvider()
    {
        return std::make_unique<ParticleViewProvider>();
    }
} // namespace sky::particle::editor
