#include "scene/FrozenCpuFrame.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sky::aurora {
    namespace {
        struct ResolvedAccess {
            bool                      recognized = false;
            bool                      derived    = false;
            std::span<const EntityId> entities;
        };

        template <typename... Ts>
        ResolvedAccess ResolveFromList(const CpuSceneState &state, const AccessDesc &access, std::tuple<Ts...> *) noexcept
        {
            ResolvedAccess result;
            (void)((access.key.identity == TypeId<Ts>() && access.tag == TypeTag<Ts>()
                        ? (result = {true, RenderComponentTraits<Ts>::DERIVED, RenderComponentTraits<Ts>::Ordered(state)}, true)
                        : false) ||
                   ...);
            return result;
        }

        ResolvedAccess ResolveSceneAccess(const CpuSceneState &state, const AccessDesc &access) noexcept
        {
            return ResolveFromList(state, access, static_cast<RenderComponentList *>(nullptr));
        }
    } // namespace

    bool PrepareAccessScope::Check() const noexcept
    {
        if (!active.load(std::memory_order_acquire) || owner != std::this_thread::get_id()) {
            return Reject("Derived component access is outside its kernel invocation");
        }
        return !Failed();
    }
    bool PrepareAccessScope::Reject(std::string_view reason) const noexcept
    {
        if (active.load(std::memory_order_acquire)) {
            failed.store(true, std::memory_order_release);
            // A foreign thread only sets the flag; the invocation owner owns the diagnostic string.
            if (owner == std::this_thread::get_id())
                diagnostic = reason;
        }
        return false;
    }

    CpuSceneState *FrozenCpuFrame::FindScene(SceneId id) const
    {
        const auto it = std::find_if(scenes.begin(), scenes.end(), [&](const auto *scene) { return scene->id == id; });
        return it == scenes.end() ? nullptr : *it;
    }

    size_t FrozenCpuFrame::SceneEntityCount(SceneId id) const
    {
        const auto *scene = FindScene(id);
        return scene ? scene->liveEntityCount : 0;
    }

    FrozenBindResult FrozenCpuFrame::Bind(const SystemDesc &system) const
    {
        FrozenPrepareContext context(shared_from_this(), system);
        std::vector<bool> bindingHasWrite;
        for (const auto &access : system.accesses) {
            if (access.key.kind == AccessKind::RESOURCE) {
                continue;
            }
            const auto owner = access.key.owner;
            if (access.key.kind != AccessKind::COMPONENT || (access.mode != AccessMode::READ && access.mode != AccessMode::WRITE) ||
                access.key.domain != "scene" || owner.instance == 0 || owner.instance > std::numeric_limits<uint32_t>::max() ||
                owner.generation == 0 || owner.generation > std::numeric_limits<uint32_t>::max()) {
                return {{}, RendererError{RendererErrorCode::INVALID_ARGUMENT, "Frozen components require a valid scene declaration"}};
            }
            const SceneId scene{static_cast<uint32_t>(owner.instance - 1), static_cast<uint32_t>(owner.generation)};
            auto         *state = FindScene(scene);
            if (!state) {
                return {{}, RendererError{RendererErrorCode::INVALID_ARGUMENT, "Frozen component declaration does not resolve to permitted storage"}};
            }
            const auto resolved = ResolveSceneAccess(*state, access);
            if (!resolved.recognized || (access.mode == AccessMode::WRITE && !resolved.derived)) {
                return {{}, RendererError{RendererErrorCode::INVALID_ARGUMENT, "Frozen component declaration does not resolve to permitted storage"}};
            }
            auto binding = context.FindBinding(scene);
            if (!binding) {
                binding           = std::make_shared<FrozenSceneBinding>();
                binding->scene    = scene;
                binding->state    = state;
                binding->entities = resolved.entities;
                binding->offset   = 0;
                binding->count    = binding->entities.size();
                context.bindings.push_back(binding);
                bindingHasWrite.push_back(access.mode == AccessMode::WRITE);
            } else {
                const size_t idx = static_cast<size_t>(
                    std::find(context.bindings.begin(), context.bindings.end(), binding) - context.bindings.begin());
                if (access.mode == AccessMode::WRITE) {
                    binding->entities    = resolved.entities;
                    binding->count       = binding->entities.size();
                    bindingHasWrite[idx] = true;
                } else if (!bindingHasWrite[idx] && resolved.entities.size() < binding->entities.size()) {
                    binding->entities = resolved.entities;
                    binding->count    = binding->entities.size();
                }
            }
        }
        return {std::move(context), {}};
    }

    bool FrozenPrepareContext::Require(const AccessDesc &access) const
    {
        const auto it = std::find_if(accesses.begin(), accesses.end(), [&](const auto &declared) {
            return declared.key == access.key && declared.tag == access.tag &&
                   (declared.mode == AccessMode::WRITE || access.mode == AccessMode::READ);
        });
        if (it == accesses.end()) {
            return scope->Reject("Undeclared frozen component access");
        }
        return true;
    }

    std::shared_ptr<FrozenSceneBinding> FrozenPrepareContext::FindBinding(SceneId scene) const
    {
        const auto it = std::find_if(bindings.begin(), bindings.end(), [&](const auto &binding) { return binding->scene == scene; });
        return it == bindings.end() ? nullptr : *it;
    }

    bool FrozenPrepareContext::Fail(std::string_view diagnostic) const noexcept
    {
        if (!scope->active.load(std::memory_order_acquire) || scope->owner != std::this_thread::get_id()) {
            return false;
        }
        scope->failed     = true;
        scope->diagnostic = diagnostic;
        return true;
    }

    bool FrozenPrepareContext::Emit(uint64_t channel, std::span<const std::byte> bytes) const noexcept
    {
        if (!scope->active.load(std::memory_order_acquire) || scope->owner != std::this_thread::get_id())
            return false;
        if (scope->failed)
            return false;
        if (!products || channel == 0 || products->data.records.size() >= products->limits.maxRecordsPerTask ||
            bytes.size() > products->limits.maxBytesPerTask - products->data.bytes.size()) {
            Fail("Invalid output channel or task output budget exceeded");
            return false;
        }
        auto      &data   = products->data;
        const auto offset = data.bytes.size();
        if (!bytes.empty())
            data.bytes.insert(data.bytes.end(), bytes.begin(), bytes.end());
        data.records.push_back({{system, chunk ? chunk->range.index : 0, data.records.size()}, channel, offset, bytes.size()});
        return true;
    }

    bool FrozenPrepareContext::Defer(DeferredEntityAction action) const noexcept
    {
        if (!scope->active.load(std::memory_order_acquire) || scope->owner != std::this_thread::get_id())
            return false;
        if (scope->failed)
            return false;
        if (!products || products->data.deferred.commands.size() >= products->limits.maxDeferredPerTask) {
            Fail("Task deferred command budget exceeded");
            return false;
        }
        std::optional<uint64_t> expected;
        const bool              valid = std::visit(
            [&](const auto &cmd) -> bool {
                using T = std::decay_t<decltype(cmd)>;
                if (!IsValidRenderEntityCommand(cmd))
                    return false;
                if constexpr (std::is_same_v<T, CreateRenderEntity>) {
                    return FindBinding(cmd.id.scene) != nullptr;
                } else {
                    const auto binding = FindBinding(cmd.id.scene);
                    if (!binding || !binding->state)
                        return false;
                    const auto *state = binding->state;
                    const auto  slice = binding->entities.subspan(binding->offset, binding->count);
                    const auto  it    = std::lower_bound(slice.begin(), slice.end(), cmd.id.entity.index,
                                                         [&](EntityId e, uint32_t target) { return state->ExternalId(e).index < target; });
                    if (it == slice.end() || state->ExternalId(*it) != cmd.id.entity)
                        return false;
                    expected = state->EntityRevision(*it);
                    return true;
                }
            },
            action);
        if (!valid) {
            Fail("Invalid or out-of-range deferred scene command");
            return false;
        }
        auto &commands = products->data.deferred.commands;
        commands.push_back({{system, chunk ? chunk->range.index : 0, commands.size()}, std::move(action), expected});
        return true;
    }

    std::optional<PrepareChunkRange> FrozenPrepareContext::Chunk() const
    {
        return chunk ? std::optional<PrepareChunkRange>{chunk->range} : std::nullopt;
    }

    std::span<std::byte> FrozenPrepareContext::Scratch() const noexcept
    {
        if (!chunk || !scope->active.load(std::memory_order_acquire) || scope->owner != std::this_thread::get_id())
            return {};
        return chunk->scratch;
    }

    void FrozenPrepareContext::Begin()
    {
        scope->owner      = std::this_thread::get_id();
        scope->failed     = false;
        scope->diagnostic = {};
        for (auto &binding : bindings)
            for (auto &staged : binding->staged)
                staged->Clear();
        scope->active.store(true, std::memory_order_release);
    }

    void FrozenPrepareContext::End(bool publish) noexcept
    {
        scope->active.store(false, std::memory_order_release);
        if (scope->failed) {
            for (auto &binding : bindings)
                for (auto &staged : binding->staged)
                    staged->Clear();
        } else if (publish) {
            Publish();
        }
    }

    void FrozenPrepareContext::Publish() noexcept
    {
        if (scope->failed)
            return;
        for (auto &binding : bindings) {
            if (!binding->state)
                continue;
            for (auto &staged : binding->staged)
                staged->Commit(*binding->state, frame->Sequence());
        }
    }

} // namespace sky::aurora
