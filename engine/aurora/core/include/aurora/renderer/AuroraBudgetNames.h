//
// Aurora-owned domain budget pool names and lifecycle helpers.
// Core/Framework own only physical root pools; Aurora registers its own VRAM/RAM child pools here.
//

#pragma once

#include <core/budget/BudgetRegistry.h>
#include <core/budget/BudgetTypes.h>

#include <cstdint>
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
        BudgetPoolId vramRoot         = INVALID_BUDGET_POOL;
        BudgetPoolId vramTextures     = INVALID_BUDGET_POOL;
        BudgetPoolId vramGeometry     = INVALID_BUDGET_POOL;
        BudgetPoolId vramTransient    = INVALID_BUDGET_POOL;
        BudgetPoolId vramLighting     = INVALID_BUDGET_POOL;
        bool         ownsVramRoot     = false;
        uint64_t     transientAccountedBytes = 0;
    };

    inline AuroraBudgetPools RegisterAuroraBudgetPools(uint64_t fallbackVramRootBytes, uint64_t minTextureBytes, uint64_t transientPoolBytes)
    {
        AuroraBudgetPools pools;
        auto             *reg = BudgetRegistry::Get();

        pools.vramRoot = reg->FindPool(BudgetRootNames::GPU_VRAM);
        if (pools.vramRoot == INVALID_BUDGET_POOL) {
            pools.vramRoot     = reg->RegisterPool(BudgetRootNames::GPU_VRAM, BudgetKind::CAPACITY, {.hardCap = fallbackVramRootBytes});
            pools.ownsVramRoot = pools.vramRoot != INVALID_BUDGET_POOL;
        }
        if (pools.vramRoot == INVALID_BUDGET_POOL) {
            return pools;
        }

        // Textures yield borrowed VRAM slack first (priority 10), geometry yields second (priority 20).
        pools.vramTextures = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TEXTURES,
                                               BudgetKind::CAPACITY,
                                               {.guaranteedMin       = minTextureBytes,
                                                .weight              = 0.50F,
                                                .reclaimPriority     = 10,
                                                .canBorrowSlack      = true,
                                                .deriveCapFromParent = true},
                                               pools.vramRoot);
        pools.vramGeometry = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_GEOMETRY,
                                               BudgetKind::CAPACITY,
                                               {.guaranteedMin       = 32ull * 1024 * 1024,
                                                .weight              = 0.20F,
                                                .reclaimPriority     = 20,
                                                .canBorrowSlack      = true,
                                                .deriveCapFromParent = true},
                                               pools.vramRoot);
        pools.vramLighting = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_LIGHTING,
                                               BudgetKind::CAPACITY,
                                               {.guaranteedMin       = 16ull * 1024 * 1024,
                                                .weight              = 0.10F,
                                                .reclaimPriority     = 30,
                                                .canBorrowSlack      = false,
                                                .deriveCapFromParent = true},
                                               pools.vramRoot);
        pools.vramTransient = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TRANSIENT,
                                                BudgetKind::CAPACITY,
                                                {.guaranteedMin       = transientPoolBytes,
                                                 .weight              = 0.20F,
                                                 .reclaimPriority     = 50,
                                                 .canBorrowSlack      = false,
                                                 .deriveCapFromParent = true},
                                                pools.vramRoot);

        if (pools.vramTransient != INVALID_BUDGET_POOL && transientPoolBytes > 0) {
            auto res = reg->TryReserve(pools.vramTransient, transientPoolBytes, BudgetReservePolicy::EXEMPT);
            if (res.IsValid() && reg->Commit(res, transientPoolBytes)) {
                pools.transientAccountedBytes = transientPoolBytes;
            }
        }
        return pools;
    }

    inline void UnregisterAuroraBudgetPools(AuroraBudgetPools &pools)
    {
        auto *reg = BudgetRegistry::Get();
        if (pools.vramTransient != INVALID_BUDGET_POOL && pools.transientAccountedBytes > 0) {
            reg->Release(pools.vramTransient, pools.transientAccountedBytes);
            pools.transientAccountedBytes = 0;
        }
        if (pools.vramTextures != INVALID_BUDGET_POOL) {
            reg->UnregisterPool(pools.vramTextures);
            pools.vramTextures = INVALID_BUDGET_POOL;
        }
        if (pools.vramGeometry != INVALID_BUDGET_POOL) {
            reg->UnregisterPool(pools.vramGeometry);
            pools.vramGeometry = INVALID_BUDGET_POOL;
        }
        if (pools.vramLighting != INVALID_BUDGET_POOL) {
            reg->UnregisterPool(pools.vramLighting);
            pools.vramLighting = INVALID_BUDGET_POOL;
        }
        if (pools.vramTransient != INVALID_BUDGET_POOL) {
            reg->UnregisterPool(pools.vramTransient);
            pools.vramTransient = INVALID_BUDGET_POOL;
        }
        if (pools.ownsVramRoot && pools.vramRoot != INVALID_BUDGET_POOL) {
            reg->UnregisterPool(pools.vramRoot);
        }
        pools.vramRoot     = INVALID_BUDGET_POOL;
        pools.ownsVramRoot = false;
    }

} // namespace sky::aurora
