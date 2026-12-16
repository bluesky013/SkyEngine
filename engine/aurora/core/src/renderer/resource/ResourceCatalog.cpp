//
// Created on 2026/10/16.
//

#include "resource/ResourceCatalog.h"

#include "scene/CpuSceneStore.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <tuple>

namespace sky::aurora {
    namespace {
        struct KeyLess {
            bool operator()(const RenderResourceKey &a, const RenderResourceKey &b) const noexcept
            {
                return std::tie(a.product, a.usageVariant, a.deviceEpoch, a.revision) <
                       std::tie(b.product, b.usageVariant, b.deviceEpoch, b.revision);
            }
        };
        using SubscriberSlot = std::tuple<uint32_t, uint32_t, ResourceBindingSlot>;
        SubscriberSlot Slot(const ResourceSubscriber &subscriber)
        {
            return {subscriber.entity.scene.index, subscriber.entity.entity.index, subscriber.slot};
        }
        const RenderResourceBinding *Current(const CpuSceneStore &store, const ResourceSubscriber &subscriber)
        {
            return store.FindMeshResourceBinding(subscriber.entity, subscriber.slot, subscriber.bindingRevision);
        }
        bool Compatible(const RenderResourceKey &candidate, const RenderResourceKey &desired)
        {
            return candidate.product == desired.product && candidate.usageVariant == desired.usageVariant &&
                   candidate.deviceEpoch == desired.deviceEpoch && candidate.revision <= desired.revision;
        }
        RendererError Stale()
        {
            return {RendererErrorCode::STALE_HANDLE, "Resource ticket or subscription is stale"};
        }
        RendererError Invalid()
        {
            return {RendererErrorCode::INVALID_ARGUMENT, "Invalid resource request or state"};
        }
        RendererError Full()
        {
            return {RendererErrorCode::OUT_OF_MEMORY, "Resource catalog budget exceeded"};
        }

    } // namespace

    struct ResourceCatalog::State {
        struct Entry {
            ResourceTicket                               ticket;
            ResourceCatalogStatus                        status;
            Name                                         format;
            uint32_t                                     subscribers    = 0;
            uint32_t                                     standaloneRefs = 0;
            bool                                         released       = false;
            std::shared_ptr<const RenderResourcePayload> payload;
            std::shared_ptr<const ResourceVersionData>   candidate;
            std::shared_ptr<const ResourceVersionLease>  resident;
        };
        struct Subscription {
            ResourceSubscriber subscriber;
            RenderResourceKey  desired;
            bool               active = false;
        };
        ResourceCatalogInit                         limits;
        Uuid                                        identity;
        uint64_t                                    sequence                 = 0;
        uint64_t                                    cpuBytes                 = 0;
        uint64_t                                    mutationVersion          = 1;
        uint64_t                                    residentVersion          = 1;
        uint64_t                                    failureVersion           = 1;
        uint32_t                                    cpuReadyCount            = 0;
        uint32_t                                    unreferencedCount        = 0;
        uint64_t                                    lastRefreshedStoreId     = 0;
        uint64_t                                    lastRefreshedMeshVersion = 0;
        std::vector<RenderResourceKey>              dirtyKeys;
        bool                                        allDirty                 = true;
        std::map<RenderResourceKey, Entry, KeyLess> entries;
        std::map<SubscriberSlot, Subscription>      subscriptions;

        void MarkDirty(const RenderResourceKey &key)
        {
            if (allDirty)
                return;
            if (dirtyKeys.size() >= 128) {
                dirtyKeys.clear();
                allDirty = true;
                return;
            }
            for (const auto &existing : dirtyKeys)
                if (existing == key)
                    return;
            dirtyKeys.push_back(key);
        }
        void SetState(Entry &entry, RenderResourceState next)
        {
            const bool wasCpuReady = entry.status.state == RenderResourceState::CPU_READY;
            const bool isCpuReady  = next == RenderResourceState::CPU_READY;
            if (wasCpuReady && !isCpuReady)
                --cpuReadyCount;
            else if (!wasCpuReady && isCpuReady)
                ++cpuReadyCount;
            entry.status.state = next;
            if (wasCpuReady != isCpuReady)
                ++residentVersion;
            if (next == RenderResourceState::FAILED || next == RenderResourceState::CANCELLED)
                ++failureVersion;
            ++mutationVersion;
            MarkDirty(entry.ticket.resource);
        }
        void SetOwnership(Entry &entry, uint32_t nextSubscribers, uint32_t nextStandaloneRefs) noexcept
        {
            const bool wasUnref  = entry.subscribers == 0 && entry.standaloneRefs == 0;
            const bool isUnref   = nextSubscribers == 0 && nextStandaloneRefs == 0;
            entry.subscribers    = nextSubscribers;
            entry.standaloneRefs = nextStandaloneRefs;
            if (wasUnref && !isUnref)
                --unreferencedCount;
            else if (!wasUnref && isUnref)
                ++unreferencedCount;
        }

        Entry *Find(const ResourceTicket &ticket)
        {
            const auto it = entries.find(ticket.resource);
            return it != entries.end() && it->second.ticket == ticket ? &it->second : nullptr;
        }
        const Entry *Find(const ResourceTicket &ticket) const
        {
            const auto it = entries.find(ticket.resource);
            return it != entries.end() && it->second.ticket == ticket ? &it->second : nullptr;
        }
        void DropPayload(Entry &entry)
        {
            if (entry.payload) {
                cpuBytes -= RenderResourceCpuBytes(*entry.payload);
                entry.payload.reset();
            }
        }
        static bool IsTerminal(RenderResourceState state) noexcept
        {
            return state == RenderResourceState::FAILED || state == RenderResourceState::CANCELLED;
        }
        static bool IsPending(RenderResourceState state) noexcept
        {
            return state == RenderResourceState::REQUESTED || state == RenderResourceState::CPU_READY ||
                   state == RenderResourceState::UPLOAD_QUEUED || state == RenderResourceState::UPLOAD_SUBMITTED;
        }
        static bool IsRetainedRelease(const Entry &entry) noexcept
        {
            // Candidate has one catalog owner plus one resident owner; extra owners belong to queued frames.
            return entry.released &&
                   (entry.candidate.use_count() > (entry.resident ? 2 : 1) || entry.status.state == RenderResourceState::UPLOAD_QUEUED ||
                    entry.status.state == RenderResourceState::UPLOAD_SUBMITTED);
        }
        Entry &ResetEntry(const RenderResourceKey &key)
        {
            const auto [it, inserted] = entries.try_emplace(key);
            Entry     &entry          = it->second;
            const auto format         = entry.format;
            const auto subscribers    = entry.subscribers;
            const auto standaloneRefs = entry.standaloneRefs;
            if (inserted)
                ++unreferencedCount;
            DropPayload(entry);
            entry                = {};
            entry.format         = format;
            entry.subscribers    = subscribers;
            entry.standaloneRefs = standaloneRefs;
            entry.ticket         = {identity, ++sequence, key};
            return entry;
        }
        void PinExternalInto(FrozenResourceCatalog                &frozen,
                             std::span<const RenderResourceKey>    external,
                             bool                                  includeCandidates,
                             std::set<RenderResourceKey, KeyLess> *pinnedSet) const
        {
            for (const auto &key : external) {
                const auto found = entries.find(key);
                if (found == entries.end())
                    continue;
                auto version = found->second.resident;
                if (!version && includeCandidates && found->second.candidate && found->second.payload)
                    version = std::make_shared<const ResourceVersionLease>(ResourceVersionLease{found->second.candidate, {}});
                if (!version)
                    continue;
                if (pinnedSet) {
                    if (pinnedSet->insert(key).second)
                        frozen.pins.push_back(std::move(version));
                } else {
                    const bool alreadyPinned = std::any_of(frozen.pins.begin(), frozen.pins.end(),
                                                           [&](const auto &pin) { return pin && pin->cpu && pin->cpu->resource == key; });
                    if (!alreadyPinned)
                        frozen.pins.push_back(std::move(version));
                }
            }
        }
        void Deactivate(Subscription &subscription)
        {
            if (!subscription.active)
                return;
            subscription.active = false;
            auto &entry         = entries.at(subscription.desired);
            SetOwnership(entry, entry.subscribers - 1, entry.standaloneRefs);
            ++residentVersion;
            ++mutationVersion;
            if (!entry.subscribers && !entry.standaloneRefs && IsPending(entry.status.state)) {
                DropPayload(entry);
                SetState(entry, RenderResourceState::CANCELLED);
            }
        }
        void Refresh(const CpuSceneStore &store)
        {
            const uint64_t storeId     = store.StoreId();
            const uint64_t meshVersion = store.MeshBindingVersion();
            if (lastRefreshedStoreId == storeId && lastRefreshedMeshVersion == meshVersion)
                return;
            for (auto &[slot, subscription] : subscriptions) {
                if (!subscription.active)
                    continue;
                const auto *current = Current(store, subscription.subscriber);
                if (!current || current->resource != subscription.desired)
                    Deactivate(subscription);
            }
            lastRefreshedStoreId     = storeId;
            lastRefreshedMeshVersion = meshVersion;
        }
        std::shared_ptr<const ResourceVersionLease> Select(const RenderResourceKey &desired) const
        {
            const auto exact = entries.find(desired);
            if (exact != entries.end() && exact->second.resident)
                return exact->second.resident;
            auto it = entries.upper_bound(desired);
            while (it != entries.begin()) {
                const auto &[key, entry] = *--it;
                if (!Compatible(key, desired))
                    break;
                if (!entry.resident)
                    continue;
                if (exact != entries.end() && !exact->second.format.Empty() && entry.resident->cpu->format != exact->second.format)
                    continue;
                if (exact != entries.end() && exact->second.candidate &&
                    bool(entry.resident->cpu->metadata.image) != bool(exact->second.candidate->metadata.image))
                    continue;
                return entry.resident;
            }
            return {};
        }
    };

    ResourceCatalog::ResourceCatalog() : state(std::make_unique<State>())
    {
    }
    ResourceCatalog::~ResourceCatalog() = default;
    std::variant<RendererError, std::unique_ptr<ResourceCatalog>> ResourceCatalog::Create(const ResourceCatalogInit &info)
    {
        if (!info.deviceEpoch || !info.maxCpuBytes || !info.maxTickets || !info.maxSubscribers)
            return Invalid();
        auto catalog             = std::unique_ptr<ResourceCatalog>(new ResourceCatalog());
        catalog->state->limits   = info;
        catalog->state->identity = Uuid::Create();
        if (!catalog->state->identity)
            return RendererError{RendererErrorCode::INTERNAL_ERROR, "Could not allocate catalog identity"};
        return catalog;
    }
    std::variant<RendererError, ResourceRequest>
    ResourceCatalog::Request(const CpuSceneStore &store, const ResourceSubscriber &subscriber, bool retry)
    {
        const auto *current = Current(store, subscriber);
        if (!current)
            return Stale();
        const auto &key = current->resource;
        if (!subscriber.requestSequence || !key.product || !key.revision || key.deviceEpoch != state->limits.deviceEpoch)
            return Invalid();
        const auto found = state->subscriptions.find(Slot(subscriber));
        if (found != state->subscriptions.end() && found->second.subscriber.entity == subscriber.entity &&
            subscriber.requestSequence <= found->second.subscriber.requestSequence) {
            if (!retry && found->second.active && found->second.subscriber == subscriber && found->second.desired == key)
                return ResourceRequest{state->entries.at(key).ticket, false};
            return Stale();
        }
        if (!retry && found != state->subscriptions.end() && found->second.active && found->second.subscriber.entity == subscriber.entity &&
            found->second.subscriber.slot == subscriber.slot && found->second.subscriber.bindingRevision == subscriber.bindingRevision &&
            found->second.desired == key) {
            const auto existing = state->entries.find(key);
            if (existing != state->entries.end() && !State::IsTerminal(existing->second.status.state)) {
                // No-op re-sync updates requestSequence without bumping ResidentVersion (consumers ignore requestSequence).
                if (state->lastRefreshedStoreId != store.StoreId())
                    state->lastRefreshedStoreId = 0;
                found->second.subscriber.requestSequence = subscriber.requestSequence;
                return ResourceRequest{existing->second.ticket, false};
            }
        }
        auto       entry   = state->entries.find(key);
        const bool restart = entry != state->entries.end() && State::IsTerminal(entry->second.status.state);
        if (restart && !retry)
            return RendererError{RendererErrorCode::NOT_READY, "Failed or cancelled resources require an explicit retry"};
        const bool isNew  = entry == state->entries.end();
        const bool create = isNew || restart;
        if ((isNew && state->entries.size() >= state->limits.maxTickets) ||
            (found == state->subscriptions.end() && state->subscriptions.size() >= state->limits.maxSubscribers) ||
            (create && state->sequence == UINT64_MAX))
            return Full();
        State::Entry &target = create ? state->ResetEntry(key) : entry->second;
        state->SetOwnership(target, target.subscribers + 1, 0);
        if (found != state->subscriptions.end())
            state->Deactivate(found->second);
        state->subscriptions[Slot(subscriber)] = {subscriber, key, true};
        if (state->lastRefreshedStoreId != store.StoreId())
            state->lastRefreshedStoreId = 0;
        ++state->mutationVersion;
        ++state->residentVersion;
        state->MarkDirty(key);
        return ResourceRequest{target.ticket, create};
    }
    std::variant<RendererError, ResourceRequest> ResourceCatalog::Request(const RenderResourceKey &key, bool retry)
    {
        if (!key.product || !key.revision || key.deviceEpoch != state->limits.deviceEpoch)
            return Invalid();
        const auto found = state->entries.find(key);
        if (found != state->entries.end()) {
            auto &entry = found->second;
            if (!State::IsTerminal(entry.status.state)) {
                if (entry.subscribers == 0) {
                    if (entry.standaloneRefs == UINT32_MAX)
                        return Full();
                    const bool wasUnowned = entry.standaloneRefs == 0;
                    state->SetOwnership(entry, 0, entry.standaloneRefs + 1);
                    entry.released = false;
                    ++state->mutationVersion;
                    if (wasUnowned)
                        ++state->residentVersion;
                    state->MarkDirty(key);
                }
                return ResourceRequest{entry.ticket, entry.status.state == RenderResourceState::REQUESTED};
            }
            if (!retry)
                return RendererError{RendererErrorCode::NOT_READY, "Failed or cancelled resources require an explicit retry"};
            if (state->sequence == UINT64_MAX)
                return Full();
            auto          &reset          = state->ResetEntry(key);
            const uint32_t nextStandalone = reset.subscribers == 0 ? std::max(reset.standaloneRefs, 1u) : 0u;
            state->SetOwnership(reset, reset.subscribers, nextStandalone);
            ++state->mutationVersion;
            ++state->residentVersion;
            state->MarkDirty(key);
            return ResourceRequest{reset.ticket, true};
        }
        if (state->entries.size() >= state->limits.maxTickets || state->sequence == UINT64_MAX)
            return Full();
        auto &entry = state->ResetEntry(key);
        state->SetOwnership(entry, 0, 1);
        ++state->mutationVersion;
        ++state->residentVersion;
        state->MarkDirty(key);
        return ResourceRequest{entry.ticket, true};
    }
    ResourceCatalogResult ResourceCatalog::Cancel(const ResourceSubscriber &subscriber)
    {
        const auto found = state->subscriptions.find(Slot(subscriber));
        if (found == state->subscriptions.end() || found->second.subscriber != subscriber)
            return Stale();
        state->Deactivate(found->second);
        return {};
    }
    ResourceCatalogResult ResourceCatalog::Supply(const ResourceTicket &ticket, RenderResourcePayload &payload)
    {
        auto *entry = state->Find(ticket);
        if (!entry)
            return Stale();
        if (entry->status.state != RenderResourceState::REQUESTED || payload.resource != ticket.resource || payload.format.Empty() ||
            (!entry->format.Empty() && payload.format != entry->format) || !IsValidRenderResourceMetadata(payload.metadata))
            return Invalid();
        if (payload.metadata.image && RenderImageByteSize(*payload.metadata.image) != payload.bytes.size())
            return Invalid();
        if (RenderResourceCpuBytes(payload) > state->limits.maxCpuBytes - state->cpuBytes)
            return Full();
        auto owned = std::make_shared<const RenderResourcePayload>(std::move(payload));
        state->cpuBytes += RenderResourceCpuBytes(*owned);
        entry->format               = owned->format;
        RenderResourceMetadata meta = owned->metadata;
        if (owned->mesh && meta.lodSectionCounts.empty()) {
            meta.lodSectionCounts.reserve(owned->mesh->lods.size());
            for (const auto &lod : owned->mesh->lods) {
                meta.lodSectionCounts.push_back(std::max<uint32_t>(1u, static_cast<uint32_t>(lod.sections.size())));
            }
        }
        entry->candidate                = std::make_shared<const ResourceVersionData>(ResourceVersionData{ticket.resource, owned->format, std::move(meta)});
        entry->status.upload.totalBytes = owned->bytes.size();
        entry->payload                  = std::move(owned);
        state->SetState(*entry, RenderResourceState::CPU_READY);
        ++state->residentVersion;
        return {};
    }
    ResourceCatalogResult ResourceCatalog::Fail(const ResourceTicket &ticket, RendererError error)
    {
        auto *entry = state->Find(ticket);
        if (!entry)
            return Stale();
        if (!State::IsPending(entry->status.state))
            return Invalid();
        state->DropPayload(*entry);
        state->SetState(*entry, RenderResourceState::FAILED);
        entry->status.error = std::move(error);
        ++state->residentVersion;
        return {};
    }
    std::variant<RendererError, ResourceCatalogStatus> ResourceCatalog::GetStatus(const ResourceTicket &ticket) const
    {
        const auto *entry = state->Find(ticket);
        return entry ? std::variant<RendererError, ResourceCatalogStatus>{entry->status} : Stale();
    }
    std::shared_ptr<const RenderResourcePayload> ResourceCatalog::BorrowPayload(const ResourceTicket &ticket) const
    {
        const auto *entry = state->Find(ticket);
        return entry ? entry->payload : nullptr;
    }
    ResourceCatalogResult ResourceCatalog::AdoptResident(const ResourceTicket                  &ticket,
                                                         const RenderResourceKey               &backingVersion,
                                                         std::shared_ptr<const ResourceBacking> backing)
    {
        auto *entry = state->Find(ticket);
        if (!entry)
            return Stale();
        if (!backing || backingVersion != ticket.resource ||
            (entry->status.state != RenderResourceState::CPU_READY && entry->status.state != RenderResourceState::UPLOAD_SUBMITTED))
            return Invalid();
        if (entry->status.state == RenderResourceState::UPLOAD_SUBMITTED && entry->status.upload.completedBytes != entry->status.upload.totalBytes)
            return Invalid();
        const auto *buffer = std::get_if<ResourceBufferBacking>(backing.get());
        const auto *image  = std::get_if<ResourceImageBacking>(backing.get());
        if (bool(image) != bool(entry->candidate->metadata.image))
            return Invalid();
        // CPU-owned resources may publish an empty backing; native uploads require completion below.
        if (entry->status.state == RenderResourceState::CPU_READY &&
            (entry->status.upload.submittedBytes || entry->status.upload.completedBytes || (buffer && buffer->buffer)))
            return Invalid();
        if (image) {
            const auto &layout = *entry->candidate->metadata.image;
            const auto &desc   = image->descriptor;
            const auto  format = layout.format == RenderImageFormat::RGBA16_FLOAT ? PixelFormat::RGBA16_SFLOAT
                                 : layout.format == RenderImageFormat::RGBA8_SRGB ? PixelFormat::RGBA8_SRGB
                                                                                  : PixelFormat::RGBA8_UNORM;
            if (!image->image || !image->tracking || image->state != ImageLayout::GENERAL || desc.imageType != ImageType::IMAGE_2D ||
                desc.extent.width != layout.width || desc.extent.height != layout.height || desc.extent.depth != 1 ||
                desc.mipLevels != layout.mipLevels || desc.arrayLayers != layout.arrayLayers || desc.format != format ||
                desc.samples != SampleCount::X1 || entry->status.state != RenderResourceState::UPLOAD_SUBMITTED ||
                image->initializedBy != entry->status.submission)
                return Invalid();
        } else if (entry->status.state == RenderResourceState::UPLOAD_SUBMITTED &&
                   (!buffer->buffer || !buffer->tracking || buffer->state != CopyBufferState::COMMON ||
                    buffer->initializedBy != entry->status.submission)) {
            return Invalid();
        }
        entry->resident = std::make_shared<const ResourceVersionLease>(ResourceVersionLease{entry->candidate, std::move(backing)});
        state->DropPayload(*entry);
        state->SetState(*entry, RenderResourceState::RESIDENT);
        entry->status.upload.submittedBytes = entry->status.upload.totalBytes;
        entry->status.upload.completedBytes = entry->status.upload.totalBytes;
        ++state->residentVersion;
        return {};
    }
    FrozenResourceCatalog ResourceCatalog::Freeze(const CpuSceneStore &store, bool includeCandidates, std::span<const RenderResourceKey> external)
    {
        state->Refresh(store);
        FrozenResourceCatalog                result;
        auto                                 cpu = std::make_shared<std::vector<ResolvedResourceBinding>>();
        std::set<RenderResourceKey, KeyLess> pinned;
        for (const auto &[slot, subscription] : state->subscriptions) {
            if (!subscription.active)
                continue;
            auto version = state->Select(subscription.desired);
            if (!version && includeCandidates) {
                const auto found = state->entries.find(subscription.desired);
                if (found != state->entries.end() && found->second.candidate && found->second.payload &&
                    found->second.status.state == RenderResourceState::CPU_READY)
                    version = std::make_shared<const ResourceVersionLease>(ResourceVersionLease{found->second.candidate, {}});
            }
            cpu->push_back({subscription.subscriber, subscription.desired, version ? version->cpu : nullptr});
            if (version && pinned.insert(version->cpu->resource).second)
                result.pins.push_back(std::move(version));
        }
        state->PinExternalInto(result, external, includeCandidates, &pinned);
        result.cpu = std::move(cpu);
        return result;
    }
    std::shared_ptr<const ResourceVersionLease> ResourceCatalog::ResolveResident(const RenderResourceKey &key) const
    {
        const auto found = state->entries.find(key);
        return found != state->entries.end() ? found->second.resident : nullptr;
    }
    void ResourceCatalog::Release(const RenderResourceKey &key)
    {
        const auto found = state->entries.find(key);
        if (found != state->entries.end()) {
            auto          &entry         = found->second;
            const bool     hadStandalone = entry.standaloneRefs != 0;
            const uint32_t nextRefs      = hadStandalone ? entry.standaloneRefs - 1 : 0;
            state->SetOwnership(entry, entry.subscribers, nextRefs);
            const bool newlyReleased = entry.subscribers == 0 && nextRefs == 0 && !entry.released;
            if (newlyReleased)
                entry.released = true;
            if (hadStandalone || newlyReleased)
                ++state->mutationVersion;
            if (hadStandalone && nextRefs == 0)
                ++state->residentVersion;
        }
    }
    void ResourceCatalog::PinExternal(FrozenResourceCatalog &frozen, std::span<const RenderResourceKey> external, bool includeCandidates) const
    {
        if (external.empty())
            return;
        std::set<RenderResourceKey, KeyLess> pinnedSet;
        const bool                           useSet = external.size() > 16 || frozen.pins.size() > 16;
        if (useSet) {
            for (const auto &pin : frozen.pins)
                if (pin && pin->cpu)
                    pinnedSet.insert(pin->cpu->resource);
        }
        state->PinExternalInto(frozen, external, includeCandidates, useSet ? &pinnedSet : nullptr);
    }
    size_t ResourceCatalog::Prune(const CpuSceneStore &store, std::span<const RenderResourceKey> external)
    {
        state->Refresh(store);
        if (state->unreferencedCount == 0)
            return 0;
        std::set<RenderResourceKey, KeyLess> keep;
        const bool                           useSet = external.size() > 16;
        if (useSet)
            keep.insert(external.begin(), external.end());
        const auto inExternal = [&](const RenderResourceKey &key) {
            if (useSet)
                return keep.contains(key);
            for (const auto &ext : external)
                if (ext == key)
                    return true;
            return false;
        };
        bool hasCandidate = false;
        for (const auto &[key, entry] : state->entries) {
            if (entry.subscribers != 0 || entry.standaloneRefs != 0 || State::IsRetainedRelease(entry))
                continue;
            if (!inExternal(key)) {
                hasCandidate = true;
                break;
            }
        }
        if (!hasCandidate)
            return 0;
        if (!useSet)
            keep.insert(external.begin(), external.end());
        for (const auto &[slot, subscription] : state->subscriptions) {
            if (!subscription.active)
                continue;
            keep.insert(subscription.desired);
            if (auto version = state->Select(subscription.desired))
                keep.insert(version->cpu->resource);
        }
        size_t removed = 0;
        for (auto it = state->entries.begin(); it != state->entries.end();) {
            if (keep.contains(it->first) || it->second.standaloneRefs != 0 || State::IsRetainedRelease(it->second)) {
                ++it;
            } else {
                const auto removedKey = it->first;
                if (it->second.status.state == RenderResourceState::CPU_READY)
                    --state->cpuReadyCount;
                if (it->second.subscribers == 0 && it->second.standaloneRefs == 0)
                    --state->unreferencedCount;
                state->DropPayload(it->second);
                it = state->entries.erase(it);
                state->MarkDirty(removedKey);
                ++removed;
            }
        }
        if (removed) {
            ++state->mutationVersion;
            ++state->residentVersion;
            ++state->failureVersion;
        }
        return removed;
    }
    void ResourceCatalog::CollectCpuReadyTickets(std::vector<ResourceTicket> &out) const
    {
        out.clear();
        if (state->cpuReadyCount == 0)
            return;
        out.reserve(state->cpuReadyCount);
        for (const auto &[key, entry] : state->entries)
            if (entry.status.state == RenderResourceState::CPU_READY)
                out.push_back(entry.ticket);
    }
    bool ResourceCatalog::DrainDirtyKeys(std::vector<RenderResourceKey> &out)
    {
        out.clear();
        if (state->allDirty) {
            state->allDirty = false;
            state->dirtyKeys.clear();
            return false;
        }
        out.swap(state->dirtyKeys);
        return true;
    }
    uint64_t ResourceCatalog::MutationVersion() const noexcept
    {
        return state->mutationVersion;
    }
    uint64_t ResourceCatalog::ResidentVersion() const noexcept
    {
        return state->residentVersion;
    }
    uint64_t ResourceCatalog::FailureVersion() const noexcept
    {
        return state->failureVersion;
    }
    bool ResourceCatalog::HasPendingUploads() const noexcept
    {
        return state->cpuReadyCount != 0;
    }
    uint64_t ResourceCatalog::CpuBytes() const noexcept
    {
        return state->cpuBytes;
    }
    uint64_t ResourceCatalog::DeviceEpoch() const noexcept
    {
        return state->limits.deviceEpoch;
    }
    bool ResourceCatalog::QueueUpload(const ResourceTicket &ticket)
    {
        auto *entry = state->Find(ticket);
        if (!entry || entry->status.state != RenderResourceState::CPU_READY ||
            entry->status.upload.submittedBytes != entry->status.upload.completedBytes ||
            entry->status.upload.completedBytes >= entry->status.upload.totalBytes)
            return false;
        state->SetState(*entry, RenderResourceState::UPLOAD_QUEUED);
        return true;
    }
    void ResourceCatalog::RollbackUpload(const ResourceTicket &ticket)
    {
        auto *entry = state->Find(ticket);
        if (entry && entry->status.state == RenderResourceState::UPLOAD_QUEUED)
            state->SetState(*entry, RenderResourceState::CPU_READY);
    }
    void ResourceCatalog::AcceptUpload(const ResourceTicket &ticket, const SubmissionToken &submission, uint64_t bytes)
    {
        auto *entry = state->Find(ticket);
        if (entry && entry->status.state == RenderResourceState::UPLOAD_QUEUED) {
            state->SetState(*entry, RenderResourceState::UPLOAD_SUBMITTED);
            entry->status.submission            = submission;
            entry->status.upload.submittedBytes = entry->status.upload.completedBytes + bytes;
            if (entry->status.upload.submittedBytes == entry->status.upload.totalBytes) {
                state->DropPayload(*entry);
                ++state->residentVersion;
            }
        }
    }
    bool ResourceCatalog::CompleteUpload(const ResourceTicket &ticket, const SubmissionToken &submission)
    {
        auto *entry = state->Find(ticket);
        if (!entry || entry->status.state != RenderResourceState::UPLOAD_SUBMITTED || entry->status.submission != submission)
            return false;
        entry->status.upload.completedBytes = entry->status.upload.submittedBytes;
        if (entry->status.upload.completedBytes < entry->status.upload.totalBytes) {
            state->SetState(*entry, RenderResourceState::CPU_READY);
            entry->status.submission = {};
        } else {
            ++state->mutationVersion;
        }
        return true;
    }
    void ResourceCatalog::RestartUpload(const ResourceTicket &ticket)
    {
        auto *entry = state->Find(ticket);
        if (entry && entry->status.state == RenderResourceState::CPU_READY) {
            entry->status.upload.submittedBytes = 0;
            entry->status.upload.completedBytes = 0;
            entry->status.submission            = {};
            ++state->mutationVersion;
        }
    }
} // namespace sky::aurora
