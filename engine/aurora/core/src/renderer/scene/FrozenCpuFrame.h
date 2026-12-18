#pragma once

#include "prepare/PrepareProducts.h"
#include "scene/CpuSceneStore.h"
#include <atomic>
#include <core/ecs/Dependency.h>
#include <cstddef>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef OPTIONAL
#undef OPTIONAL
#endif
#ifdef REGISTERED
#undef REGISTERED
#endif

namespace sky::aurora {

    inline AccessOwner SceneAccessOwner(SceneId scene)
    {
        return {uint64_t{scene.index} + 1, scene.generation};
    }

    // Marks an optional read component in FrozenReadView / FrozenWriteView (delivered as const T *).
    template <typename T>
    struct Optional {
        using Type = T;
    };

    template <typename T>
    struct ComponentDecay {
        using Type                      = T;
        static constexpr bool OPTIONAL  = false;
    };
    template <typename T>
    struct ComponentDecay<Optional<T>> {
        using Type                      = T;
        static constexpr bool OPTIONAL  = true;
    };
    template <typename T>
    using ComponentType = typename ComponentDecay<T>::Type;
    template <typename T>
    inline constexpr bool IsOptionalRead = ComponentDecay<T>::OPTIONAL;

    // Single source of truth for Render ECS component capabilities and deterministic entity order.
    template <typename T>
    struct RenderComponentTraits {
        static constexpr bool REGISTERED = false;
        static constexpr bool DERIVED    = false;
    };
    template <>
    struct RenderComponentTraits<RenderTransform> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = false;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedAll; }
    };
    template <>
    struct RenderComponentTraits<RenderVisibility> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = false;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedAll; }
    };
    template <>
    struct RenderComponentTraits<RenderMesh> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = false;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedMeshes; }
    };
    template <>
    struct RenderComponentTraits<RenderSkinning> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = false;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedSkinned; }
    };
    template <>
    struct RenderComponentTraits<RenderInstances> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = false;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedInstanced; }
    };
    template <>
    struct RenderComponentTraits<RenderLight> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = false;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedLights; }
    };
    template <>
    struct RenderComponentTraits<PreparedMesh> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = true;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedMeshes; }
    };
    template <>
    struct RenderComponentTraits<PreparedLight> {
        static constexpr bool REGISTERED = true;
        static constexpr bool DERIVED    = true;
        static std::span<const EntityId> Ordered(const CpuSceneState &s) noexcept { return s.orderedLights; }
    };

    using RenderComponentList =
        std::tuple<RenderTransform, RenderVisibility, RenderMesh, RenderSkinning, RenderInstances, RenderLight, PreparedMesh, PreparedLight>;

    template <typename T>
    inline constexpr bool IsDerivedComponent = RenderComponentTraits<T>::DERIVED;

    struct FrozenViewInput {
        CpuViewState view;
        Extent2D     outputExtent;
        PixelFormat  outputFormat      = PixelFormat::UNDEFINED;
        uint64_t     outputRevision    = 0;
        uint64_t     sceneRevision     = 0;
        bool         outputExtentFinal = true;
    };

    struct PrepareChunkRange {
        size_t index = 0;
        size_t total = 1;
        size_t first = 0;
        size_t count = 0;
    };

    struct PrepareChunkStorage {
        PrepareChunkRange      range;
        std::vector<std::byte> scratch;
    };

    class FrozenPrepareExecutor;
    class FrozenPrepareContext;
    struct FrozenBindResult;

    class PrepareAccessScope {
    public:
        bool Check() const noexcept;
        bool Reject(std::string_view diagnostic) const noexcept;
        bool Failed() const noexcept
        {
            return failed.load(std::memory_order_acquire);
        }
        bool FailedWhileActive() const noexcept
        {
            return active.load(std::memory_order_acquire) && Failed();
        }

    private:
        friend class FrozenPrepareContext;
        friend class FrozenPrepareExecutor;
        std::atomic_bool         active = false;
        std::thread::id          owner;
        mutable std::atomic_bool failed = false;
        mutable std::string      diagnostic;
    };

    // Type-erased dirty-only staging buffer so any derived component commits atomically on system success.
    struct IStagedDerivedWrites {
        virtual ~IStagedDerivedWrites()                                          = default;
        virtual void Commit(CpuSceneState &scene, uint64_t sequence) noexcept    = 0;
        virtual void Clear() noexcept                                            = 0;
        virtual uint32_t ComponentTypeId() const noexcept                        = 0;
    };

    template <typename DerivedT>
    struct StagedDerivedWrites final : IStagedDerivedWrites {
        struct Entry {
            EntityId                 entity = INVALID_ENTITY;
            typename DerivedT::Value value;
            uint64_t                 sourceRevision = 0;
        };
        std::vector<Entry> entries;

        void Commit(CpuSceneState &scene, uint64_t sequence) noexcept override
        {
            auto *pool = scene.registry.TryPool<DerivedT>();
            if (!pool) {
                entries.clear();
                return;
            }
            for (auto &entry : entries) {
                if (auto *slot = pool->Get(entry.entity)) {
                    slot->value            = std::move(entry.value);
                    slot->sourceRevision   = entry.sourceRevision;
                    slot->preparedSequence = sequence;
                    slot->valid            = true;
                }
            }
            entries.clear();
        }
        void Clear() noexcept override
        {
            entries.clear();
        }
        uint32_t ComponentTypeId() const noexcept override
        {
            return TypeId<DerivedT>();
        }
    };

    struct FrozenSceneBinding {
        SceneId                                            scene;
        CpuSceneState                                     *state   = nullptr;
        std::span<const EntityId>                          entities;
        size_t                                             offset  = 0;
        size_t                                             count   = 0;
        bool                                               chunked = false;
        std::vector<std::unique_ptr<IStagedDerivedWrites>> staged;

        template <typename DerivedT>
        StagedDerivedWrites<DerivedT> &StageFor()
        {
            const uint32_t id = TypeId<DerivedT>();
            for (auto &item : staged) {
                if (item->ComponentTypeId() == id)
                    return *static_cast<StagedDerivedWrites<DerivedT> *>(item.get());
            }
            auto created = std::make_unique<StagedDerivedWrites<DerivedT>>();
            auto *raw    = created.get();
            staged.push_back(std::move(created));
            return *raw;
        }
    };

    namespace detail {
        template <typename T>
        std::span<const EntityId> OrderedEntitiesFor(const CpuSceneState &state) noexcept
        {
            using Raw = ComponentType<T>;
            static_assert(RenderComponentTraits<Raw>::REGISTERED, "Unregistered Render ECS component");
            return RenderComponentTraits<Raw>::Ordered(state);
        }

        template <typename... Ts>
        std::span<const EntityId> SmallestOrderedEntities(const CpuSceneState &state) noexcept
        {
            std::span<const EntityId> best = state.orderedAll;
            bool                      set  = false;
            const auto                pick = [&](std::span<const EntityId> candidate) {
                if (!set || candidate.size() < best.size()) {
                    best = candidate;
                    set  = true;
                }
            };
            ((IsOptionalRead<Ts> ? void() : pick(OrderedEntitiesFor<Ts>(state))), ...);
            return best;
        }

        template <typename T>
        decltype(auto) DerefComponentArg(const ComponentType<T> *ptr) noexcept
        {
            if constexpr (IsOptionalRead<T>) {
                return ptr;
            } else {
                return *ptr;
            }
        }
    } // namespace detail

    template <typename... Ts>
    class FrozenReadView {
    public:
        template <typename Fn>
        bool ForEach(Fn &&fn) const
        {
            if (!state || (scope && ((requireActive && !scope->Check()) || scope->FailedWhileActive())))
                return false;
            const auto &registry = state->registry;
            const auto  pools    = std::tuple{registry.TryPool<ComponentType<Ts>>()...};
            const auto  run      = [&]<size_t... Is>(std::index_sequence<Is...>) {
                if (!((IsOptionalRead<Ts> || std::get<Is>(pools) != nullptr) && ...))
                    return true;
                for (size_t i = offset; i < offset + count; ++i) {
                    const EntityId entity = entities[i];
                    const auto     ptrs   = std::tuple{(std::get<Is>(pools) ? std::get<Is>(pools)->Get(entity) : nullptr)...};
                    if (!((IsOptionalRead<Ts> || std::get<Is>(ptrs) != nullptr) && ...))
                        continue;
                    fn(state->ExternalId(entity), detail::DerefComponentArg<Ts>(std::get<Is>(ptrs))...);
                    if (scope && scope->FailedWhileActive())
                        return false;
                }
                return true;
            };
            return run(std::index_sequence_for<Ts...>{});
        }
        explicit operator bool() const noexcept
        {
            return state != nullptr;
        }
        size_t Size() const
        {
            return count;
        }
        FrozenReadView Slice(size_t first, size_t size) const
        {
            if (!state || first > count || size > count - first) {
                if (scope)
                    scope->Reject("Frozen read range exceeds its parent view");
                return {};
            }
            auto view = *this;
            view.offset += first;
            view.count = size;
            return view;
        }

    private:
        friend class FrozenPrepareContext;
        std::shared_ptr<const FrozenCpuFrame>     frame;
        const CpuSceneState                      *state = nullptr;
        std::span<const EntityId>                 entities;
        std::shared_ptr<const PrepareAccessScope> scope;
        size_t                                    offset        = 0;
        size_t                                    count         = 0;
        bool                                      requireActive = false;
    };

    template <typename T, typename... Reads>
    class FrozenWriteView {
        static_assert(IsDerivedComponent<T>, "Only registered derived components are writable");

    public:
        template <typename Fn>
        bool ForEach(Fn &&fn) const
        {
            return Visit(false, [](RenderEntityId, const T &) { return false; }, std::forward<Fn>(fn));
        }
        template <typename Fn>
        bool ForEachDirty(Fn &&fn) const
        {
            return Visit(true, [](RenderEntityId, const T &) { return false; }, std::forward<Fn>(fn));
        }
        explicit operator bool() const noexcept
        {
            return binding != nullptr;
        }
        size_t Size() const
        {
            return count;
        }
        FrozenWriteView Slice(size_t first, size_t size) const
        {
            if (!binding || first > count || size > count - first) {
                if (scope)
                    scope->Reject("Frozen write range exceeds its parent view");
                return {};
            }
            auto view = *this;
            view.offset += first;
            view.count = size;
            return view;
        }

        template <typename Predicate, typename Fn>
        bool ForEachInvalidated(Predicate &&invalidated, Fn &&fn) const
        {
            return Visit(true, std::forward<Predicate>(invalidated), std::forward<Fn>(fn));
        }

    private:
        friend class FrozenPrepareContext;
        template <typename Predicate, typename Fn>
        bool Visit(bool dirtyOnly, Predicate &&invalidated, Fn &&fn) const
        {
            if (!binding || !binding->state || !scope || !scope->Check())
                return false;
            const auto &state      = *binding->state;
            const auto &registry   = state.registry;
            const auto *targetPool = registry.TryPool<T>();
            if (!targetPool)
                return true;
            const auto readPools = std::tuple{registry.TryPool<ComponentType<Reads>>()...};
            const auto run       = [&]<size_t... Is>(std::index_sequence<Is...>) {
                if (!((IsOptionalRead<Reads> || std::get<Is>(readPools) != nullptr) && ...))
                    return true;
                auto *staged = static_cast<StagedDerivedWrites<T> *>(nullptr);
                for (size_t i = offset; i < offset + count; ++i) {
                    const EntityId entity  = entities[i];
                    const auto    *current = targetPool->Get(entity);
                    if (!current)
                        continue;
                    const auto ptrs = std::tuple{(std::get<Is>(readPools) ? std::get<Is>(readPools)->Get(entity) : nullptr)...};
                    if (!((IsOptionalRead<Reads> || std::get<Is>(ptrs) != nullptr) && ...))
                        continue;
                    const auto extId = state.ExternalId(entity);
                    const auto rev   = state.EntityRevision(entity);
                    if (!dirtyOnly || !current->valid || current->sourceRevision != rev || invalidated(extId, *current)) {
                        auto candidate = current->value;
                        fn(extId, candidate, detail::DerefComponentArg<Reads>(std::get<Is>(ptrs))...);
                        if (scope->Failed())
                            return false;
                        if (!staged)
                            staged = &binding->template StageFor<T>();
                        staged->entries.push_back({entity, std::move(candidate), rev});
                    }
                }
                return true;
            };
            return run(std::index_sequence_for<Reads...>{});
        }
        std::shared_ptr<const FrozenCpuFrame>     frame;
        std::shared_ptr<FrozenSceneBinding>       binding;
        std::span<const EntityId>                 entities;
        std::shared_ptr<const PrepareAccessScope> scope;
        size_t                                    offset = 0;
        size_t                                    count  = 0;
    };

    class FrozenCpuFrame : public std::enable_shared_from_this<FrozenCpuFrame> {
    public:
        FrozenCpuFrame(const FrozenCpuFrame &)            = delete;
        FrozenCpuFrame &operator=(const FrozenCpuFrame &) = delete;
        uint64_t        Sequence() const
        {
            return sequence;
        }
        std::span<const SceneId> Scenes() const
        {
            return selection.scenes;
        }
        size_t SceneEntityCount(SceneId id) const;
        std::span<const FrozenViewInput> Views() const
        {
            return views;
        }
        const std::shared_ptr<const std::vector<std::shared_ptr<const RenderSkinningData>>> &Skinning() const
        {
            return skinning;
        }
        const std::shared_ptr<const std::vector<std::shared_ptr<const RenderInstanceData>>> &Instances() const
        {
            return instances;
        }
        FrozenBindResult Bind(const SystemDesc &system) const;

    private:
        friend class CpuSceneStore;
        friend class FrozenPrepareExecutor;
        FrozenCpuFrame() = default;
        CpuSceneState                                                                *FindScene(SceneId id) const;
        uint64_t                                                                      sequence = 0;
        CpuPrepareSelection                                                           selection;
        std::vector<FrozenViewInput>                                                  views;
        std::vector<CpuSceneState *>                                                  scenes;
        std::shared_ptr<const std::vector<std::shared_ptr<const RenderSkinningData>>> skinning;
        std::shared_ptr<const std::vector<std::shared_ptr<const RenderInstanceData>>> instances;
        std::shared_ptr<void>                                                         lease;
        mutable std::atomic_bool                                                      prepareStarted = false;
    };

    // References cannot escape ForEach. Derived views work only on their kernel's thread, during that invocation.
    class FrozenPrepareContext {
    public:
        bool                             Fail(std::string_view diagnostic) const noexcept;
        bool                             Emit(uint64_t channel, std::span<const std::byte> bytes) const noexcept;
        bool                             Defer(DeferredEntityAction action) const noexcept;
        std::optional<PrepareChunkRange> Chunk() const;
        // Raw scratch spans, like component references, must not escape the current kernel invocation.
        std::span<std::byte> Scratch() const noexcept;
        SystemId             Id() const
        {
            return system;
        }
        uint64_t Sequence() const
        {
            return frame->Sequence();
        }
        std::span<const FrozenViewInput> Views() const
        {
            return frame->Views();
        }

        template <typename... Ts>
        FrozenReadView<Ts...> Read(SceneId scene) const
        {
            static_assert(sizeof...(Ts) != 0);
            if (!(Require(ComponentAccess<ComponentType<Ts>>("scene", SceneAccessOwner(scene), AccessMode::READ)) && ...))
                return {};
            const auto binding = FindBinding(scene);
            if (!binding || !binding->state) {
                scope->Reject("Missing frozen scene binding");
                return {};
            }
            if constexpr ((IsDerivedComponent<ComponentType<Ts>> || ...)) {
                if (!scope->Check())
                    return {};
            }
            FrozenReadView<Ts...> view;
            view.frame = frame;
            view.state = binding->state;
            if (binding->chunked) {
                view.entities = binding->entities;
                view.offset   = binding->offset;
                view.count    = binding->count;
            } else {
                view.entities = detail::SmallestOrderedEntities<Ts...>(*binding->state);
                view.offset   = 0;
                view.count    = view.entities.size();
            }
            view.scope = scope;
            if constexpr ((IsDerivedComponent<ComponentType<Ts>> || ...)) {
                view.requireActive = true;
            }
            return view;
        }

        template <typename T, typename... Reads>
        FrozenWriteView<T, Reads...> Write(SceneId scene) const
        {
            if (!Require(ComponentAccess<T>("scene", SceneAccessOwner(scene), AccessMode::WRITE)) ||
                !(Require(ComponentAccess<ComponentType<Reads>>("scene", SceneAccessOwner(scene), AccessMode::READ)) && ...) || !scope->Check())
                return {};
            auto binding = FindBinding(scene);
            if (!binding || !binding->state) {
                scope->Reject("Missing frozen scene binding");
                return {};
            }
            FrozenWriteView<T, Reads...> view;
            view.frame   = frame;
            view.binding = binding;
            if (binding->chunked) {
                view.entities = binding->entities;
                view.offset   = binding->offset;
                view.count    = binding->count;
            } else {
                view.entities = detail::OrderedEntitiesFor<T>(*binding->state);
                view.offset   = 0;
                view.count    = view.entities.size();
            }
            view.scope = scope;
            return view;
        }

    private:
        friend class FrozenCpuFrame;
        friend class FrozenPrepareExecutor;
        FrozenPrepareContext(std::shared_ptr<const FrozenCpuFrame> frame, const SystemDesc &desc)
            : frame(std::move(frame)), system(desc.id), accesses(desc.accesses), scope(std::make_shared<PrepareAccessScope>())
        {
        }
        bool                                             Require(const AccessDesc &access) const;
        std::shared_ptr<FrozenSceneBinding>              FindBinding(SceneId scene) const;
        void                                             Begin();
        void                                             End(bool success) noexcept;
        void                                             Publish() noexcept;
        std::shared_ptr<const FrozenCpuFrame>            frame;
        SystemId                                         system;
        std::vector<AccessDesc>                          accesses;
        std::vector<std::shared_ptr<FrozenSceneBinding>> bindings;
        std::shared_ptr<PrepareAccessScope>              scope;
        std::shared_ptr<PrepareChunkStorage>             chunk;
        std::shared_ptr<PrepareTaskProducts>             products;
    };

    struct FrozenBindResult {
        std::optional<FrozenPrepareContext> context;
        std::optional<RendererError>        error;
    };

} // namespace sky::aurora
