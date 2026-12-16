//
// Aurora-owned domain budget pool names and lifecycle helpers.
// Core/Framework own only physical root pools; Aurora registers its own VRAM/RAM child pools here.
//

#pragma once

#include <core/budget/BudgetRegistry.h>
#include <core/budget/BudgetTypes.h>
#include <core/environment/Singleton.h>

#include <cstdint>
#include <mutex>
#include <string_view>

namespace sky::aurora {

    namespace AuroraBudgetNames {
        inline constexpr std::string_view GPU_VRAM_TEXTURES  = "gpu.vram.textures";
        inline constexpr std::string_view GPU_VRAM_GEOMETRY  = "gpu.vram.geometry";
        inline constexpr std::string_view GPU_VRAM_TRANSIENT = "gpu.vram.transient";
        inline constexpr std::string_view GPU_VRAM_LIGHTING  = "gpu.vram.lighting";
        inline constexpr std::string_view CPU_RAM_RENDER     = "cpu.ram.render_cache";
    } // namespace AuroraBudgetNames

    struct AuroraBudgetPools {
        BudgetPoolId vramRoot                = INVALID_BUDGET_POOL;
        BudgetPoolId vramTextures            = INVALID_BUDGET_POOL;
        BudgetPoolId vramGeometry            = INVALID_BUDGET_POOL;
        BudgetPoolId vramTransient           = INVALID_BUDGET_POOL;
        BudgetPoolId vramLighting            = INVALID_BUDGET_POOL;
        bool         ownsVramRoot            = false;
        bool         acquired                = false;
        uint64_t     transientAccountedBytes = 0;
    };

    // Process-wide ref-counted owner for Aurora's VRAM child pools so coexisting renderers share pool IDs safely.
    class AuroraBudgetPoolState : public Singleton<AuroraBudgetPoolState> {
    public:
        AuroraBudgetPools Acquire(uint64_t fallbackVramRootBytes, uint64_t minTextureBytes, uint64_t transientPoolBytes)
        {
            std::lock_guard lock(mutex_);
            auto           *reg = BudgetRegistry::Get();

            const bool poolsMissing = refCount_ == 0 || shared_.vramTextures == INVALID_BUDGET_POOL ||
                                      reg->FindPool(AuroraBudgetNames::GPU_VRAM_TEXTURES) != shared_.vramTextures;
            if (poolsMissing) {
                shared_          = {};
                shared_.vramRoot = reg->FindPool(BudgetRootNames::GPU_VRAM);
                if (shared_.vramRoot == INVALID_BUDGET_POOL) {
                    shared_.vramRoot     = reg->RegisterPool(BudgetRootNames::GPU_VRAM, BudgetKind::CAPACITY, {.hardCap = fallbackVramRootBytes});
                    shared_.ownsVramRoot = shared_.vramRoot != INVALID_BUDGET_POOL;
                }
                if (shared_.vramRoot == INVALID_BUDGET_POOL) {
                    return {};
                }

                // Textures yield borrowed VRAM slack first (priority 10), geometry yields second (priority 20).
                shared_.vramTextures = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TEXTURES,
                                                         BudgetKind::CAPACITY,
                                                         {.guaranteedMin       = minTextureBytes,
                                                          .weight              = 0.50F,
                                                          .reclaimPriority     = 10,
                                                          .canBorrowSlack      = true,
                                                          .deriveCapFromParent = true},
                                                         shared_.vramRoot);
                shared_.vramGeometry = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_GEOMETRY,
                                                         BudgetKind::CAPACITY,
                                                         {.guaranteedMin       = 32ull * 1024 * 1024,
                                                          .weight              = 0.20F,
                                                          .reclaimPriority     = 20,
                                                          .canBorrowSlack      = true,
                                                          .deriveCapFromParent = true},
                                                         shared_.vramRoot);
                shared_.vramLighting = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_LIGHTING,
                                                         BudgetKind::CAPACITY,
                                                         {.guaranteedMin       = 16ull * 1024 * 1024,
                                                          .weight              = 0.10F,
                                                          .reclaimPriority     = 30,
                                                          .canBorrowSlack      = false,
                                                          .deriveCapFromParent = true},
                                                         shared_.vramRoot);
                shared_.vramTransient = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TRANSIENT,
                                                          BudgetKind::CAPACITY,
                                                          {.guaranteedMin       = transientPoolBytes,
                                                           .weight              = 0.20F,
                                                           .reclaimPriority     = 50,
                                                           .canBorrowSlack      = false,
                                                           .deriveCapFromParent = true},
                                                          shared_.vramRoot);
                refCount_ = 0;
            }
            ++refCount_;

            AuroraBudgetPools handle       = shared_;
            handle.acquired                = true;
            handle.transientAccountedBytes = 0;
            if (handle.vramTransient != INVALID_BUDGET_POOL && transientPoolBytes > 0) {
                auto res = reg->TryReserve(handle.vramTransient, transientPoolBytes, BudgetReservePolicy::EXEMPT);
                if (res.IsValid() && reg->Commit(res, transientPoolBytes)) {
                    handle.transientAccountedBytes = transientPoolBytes;
                }
            }
            return handle;
        }

        void Release(AuroraBudgetPools &pools)
        {
            std::lock_guard lock(mutex_);
            auto           *reg = BudgetRegistry::Get();
            if (pools.vramTransient != INVALID_BUDGET_POOL && pools.transientAccountedBytes > 0) {
                reg->Release(pools.vramTransient, pools.transientAccountedBytes);
                pools.transientAccountedBytes = 0;
            }
            if (pools.acquired && refCount_ > 0) {
                --refCount_;
                if (refCount_ == 0) {
                    if (shared_.vramTextures != INVALID_BUDGET_POOL) {
                        reg->UnregisterPool(shared_.vramTextures);
                    }
                    if (shared_.vramGeometry != INVALID_BUDGET_POOL) {
                        reg->UnregisterPool(shared_.vramGeometry);
                    }
                    if (shared_.vramLighting != INVALID_BUDGET_POOL) {
                        reg->UnregisterPool(shared_.vramLighting);
                    }
                    if (shared_.vramTransient != INVALID_BUDGET_POOL) {
                        reg->UnregisterPool(shared_.vramTransient);
                    }
                    if (shared_.ownsVramRoot && shared_.vramRoot != INVALID_BUDGET_POOL) {
                        reg->UnregisterPool(shared_.vramRoot);
                    }
                    shared_ = {};
                }
            }
            pools = {};
        }

        uint32_t OwnerCount() const noexcept
        {
            std::lock_guard lock(mutex_);
            return refCount_;
        }

    private:
        friend class Singleton<AuroraBudgetPoolState>;
        AuroraBudgetPoolState() = default;

        mutable std::mutex mutex_;
        AuroraBudgetPools  shared_;
        uint32_t           refCount_ = 0;
    };

    inline AuroraBudgetPools RegisterAuroraBudgetPools(uint64_t fallbackVramRootBytes, uint64_t minTextureBytes, uint64_t transientPoolBytes)
    {
        return AuroraBudgetPoolState::Get()->Acquire(fallbackVramRootBytes, minTextureBytes, transientPoolBytes);
    }

    inline void UnregisterAuroraBudgetPools(AuroraBudgetPools &pools)
    {
        AuroraBudgetPoolState::Get()->Release(pools);
    }

} // namespace sky::aurora
