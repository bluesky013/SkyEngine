//
// Created by Zach Lee on 2021/12/9.
//

#include <algorithm>
#include <core/memory/Allocator.h>
#include <cstring>
#include <framework/serialization/Any.h>
#include <framework/serialization/SerializationContext.h>
#include <memory>

namespace sky {

    namespace {
        constexpr uint32_t MAX_EQUALS_DEPTH = 32;

        size_t EffectiveAlignment(const TypeInfoRT *info)
        {
            const size_t align = (info != nullptr && info->staticInfo != nullptr) ? info->staticInfo->alignment : alignof(void *);
            return std::max<size_t>(align, sizeof(void *));
        }

        size_t EffectiveAllocSize(const TypeInfoRT *info)
        {
            const size_t size = (info != nullptr && info->staticInfo != nullptr) ? info->staticInfo->size : 0;
            return std::max<size_t>(size, 1);
        }

        bool EqualsRawImpl(const TypeInfoRT *type, const void *lhs, const void *rhs, uint32_t depth)
        {
            if (type == nullptr || type->staticInfo == nullptr || depth > MAX_EQUALS_DEPTH) {
                return false;
            }
            if (lhs == nullptr || rhs == nullptr) {
                return lhs == rhs;
            }
            if (lhs == rhs) {
                return true;
            }
            if (detail::SameTypeInfo(type, TypeInfo<Any>::RtInfo())) {
                return static_cast<const Any *>(lhs)->Equals(*static_cast<const Any *>(rhs));
            }
            if (type->equals != nullptr) {
                return type->equals(lhs, rhs);
            }
            if (type->staticInfo->isEnum && type->readEnum != nullptr) {
                int64_t  ls = 0, rs = 0;
                uint64_t lu = 0, ru = 0;
                return type->readEnum(lhs, ls, lu) && type->readEnum(rhs, rs, ru) && ls == rs && lu == ru;
            }
            if (type->containerInfo != nullptr && type->containerInfo->sequenceView != nullptr) {
                const auto *view     = type->containerInfo->sequenceView;
                const auto  lhsCount = view->Count(lhs);
                const auto  rhsCount = view->Count(rhs);
                if (lhsCount != rhsCount) {
                    return false;
                }
                const TypeInfoRT *elemInfo = type->containerInfo->valueTypeInfo;
                if (elemInfo == nullptr) {
                    const auto *elemNode = GetTypeNode(type->containerInfo->GetValueTypeId());
                    elemInfo             = elemNode != nullptr ? elemNode->info : nullptr;
                }
                if (elemInfo == nullptr) {
                    return false;
                }
                for (size_t i = 0; i < lhsCount; ++i) {
                    if (!EqualsRawImpl(elemInfo, view->GetConstByIndex(lhs, i), view->GetConstByIndex(rhs, i), depth + 1)) {
                        return false;
                    }
                }
                return true;
            }
            if (type->containerInfo != nullptr && type->containerInfo->fixedArrayView != nullptr) {
                const auto       *view     = type->containerInfo->fixedArrayView;
                const TypeInfoRT *elemInfo = type->containerInfo->valueTypeInfo;
                if (elemInfo == nullptr) {
                    const auto *elemNode = GetTypeNode(type->containerInfo->GetValueTypeId());
                    elemInfo             = elemNode != nullptr ? elemNode->info : nullptr;
                }
                if (elemInfo == nullptr) {
                    return false;
                }
                const size_t count = view->Count();
                for (size_t i = 0; i < count; ++i) {
                    if (!EqualsRawImpl(elemInfo, view->GetConstByIndex(lhs, i), view->GetConstByIndex(rhs, i), depth + 1)) {
                        return false;
                    }
                }
                return true;
            }
            if (type->containerInfo != nullptr && type->containerInfo->optionalView != nullptr) {
                const auto *view    = type->containerInfo->optionalView;
                const bool  lhsHas  = view->HasValue(lhs);
                const bool  rhsHas  = view->HasValue(rhs);
                if (lhsHas != rhsHas) {
                    return false;
                }
                if (!lhsHas) {
                    return true;
                }
                const TypeInfoRT *elemInfo = type->containerInfo->valueTypeInfo;
                if (elemInfo == nullptr) {
                    const auto *elemNode = GetTypeNode(type->containerInfo->GetValueTypeId());
                    elemInfo             = elemNode != nullptr ? elemNode->info : nullptr;
                }
                return elemInfo != nullptr && EqualsRawImpl(elemInfo, view->GetConstValue(lhs), view->GetConstValue(rhs), depth + 1);
            }
            if (type->containerInfo != nullptr && type->containerInfo->associativeView != nullptr) {
                const auto *view = type->containerInfo->associativeView;
                if (view->Count(lhs) != view->Count(rhs)) {
                    return false;
                }
                const TypeInfoRT *valInfo = type->containerInfo->valueTypeInfo;
                if (valInfo == nullptr) {
                    const auto *valNode = GetTypeNode(type->containerInfo->GetValueTypeId());
                    valInfo             = valNode != nullptr ? valNode->info : nullptr;
                }
                if (view->IsMap() && valInfo == nullptr) {
                    return false;
                }
                struct AssocEqCtx {
                    const AssociativeViewBase *view;
                    const void                *rhs;
                    const TypeInfoRT          *valInfo;
                    uint32_t                   depth;
                    bool                       equal = true;
                };
                AssocEqCtx ctx{view, rhs, valInfo, depth, true};
                view->ForEachConst(
                    lhs,
                    [](const void *key, const void *lhsVal, void *user) {
                        auto *c = static_cast<AssocEqCtx *>(user);
                        if (!c->equal) {
                            return;
                        }
                        const void *rhsVal = c->view->FindConst(c->rhs, key);
                        if (rhsVal == nullptr) {
                            c->equal = false;
                            return;
                        }
                        if (c->view->IsMap() && !EqualsRawImpl(c->valInfo, lhsVal, rhsVal, c->depth + 1)) {
                            c->equal = false;
                        }
                    },
                    &ctx);
                return ctx.equal;
            }
            if (const TypeNode *node = GetTypeNode(type); node != nullptr && !node->members.empty()) {
                bool comparedAny = false;
                for (const auto &[memberName, member] : node->members) {
                    (void)memberName;
                    if (member.isStatic || member.info == nullptr) {
                        continue;
                    }
                    comparedAny = true;
                    if (member.addressFn != nullptr) {
                        const void *lhsMember = member.addressFn(const_cast<void *>(lhs));
                        const void *rhsMember = member.addressFn(const_cast<void *>(rhs));
                        if (!EqualsRawImpl(member.info, lhsMember, rhsMember, depth + 1)) {
                            return false;
                        }
                    } else if (member.getterConstFn != nullptr) {
                        const Any lhsMember = member.getterConstFn(lhs);
                        const Any rhsMember = member.getterConstFn(rhs);
                        if (!EqualsRawImpl(member.info, lhsMember.Data(), rhsMember.Data(), depth + 1)) {
                            return false;
                        }
                    } else {
                        return false;
                    }
                }
                if (comparedAny) {
                    return true;
                }
            }
            if (type->staticInfo->isTrivial && type->staticInfo->size > 0) {
                return std::memcmp(lhs, rhs, type->staticInfo->size) == 0;
            }
            return false;
        }
    } // namespace

    bool Any::IsHeapAllocated(const TypeInfoRT *typeInfo)
    {
        return typeInfo != nullptr && typeInfo->staticInfo != nullptr &&
               (typeInfo->staticInfo->size > BLOCK_SIZE || typeInfo->staticInfo->alignment > INLINE_ALIGNMENT);
    }

    void *Any::Data()
    {
        if (info == nullptr) {
            return nullptr;
        }
        return IsHeapAllocated(info) ? ptr : &data[0];
    }

    const void *Any::Data() const
    {
        if (info == nullptr) {
            return nullptr;
        }
        return IsHeapAllocated(info) ? ptr : &data[0];
    }

    bool Any::CheckMemory()
    {
        if (!IsHeapAllocated(info)) {
            return info != nullptr;
        }
        ptr = AlignMalloc(EffectiveAllocSize(info), EffectiveAlignment(info));
        return ptr != nullptr;
    }

    void Any::Destructor()
    {
        if (info == nullptr) {
            return;
        }

        auto *instance = Data();
        if (instance != nullptr && info->destructor != nullptr) {
            info->destructor(instance);
        }

        if (IsHeapAllocated(info) && ptr != nullptr) {
            AlignFree(ptr);
            ptr = nullptr;
        }
        std::memset(data, 0, BLOCK_SIZE);
        info = nullptr;
    }

    void Any::CopyFrom(const Any &any)
    {
        const void *src = any.Data();
        if (any.info == nullptr || src == nullptr) {
            return;
        }
        const bool canCopy = any.info->copy != nullptr || (any.info->staticInfo != nullptr && any.info->staticInfo->isTrivial);
        if (!canCopy) {
            return;
        }
        info = any.info;
        if (!CheckMemory()) {
            info = nullptr;
            return;
        }
        if (info->copy != nullptr) {
            info->copy(src, Data());
        } else {
            std::memcpy(Data(), src, info->staticInfo->size);
        }
    }

    void Any::MoveFrom(Any &any) noexcept
    {
        if (any.info == nullptr || any.Data() == nullptr) {
            any.info = nullptr;
            return;
        }

        if (IsHeapAllocated(any.info)) {
            info     = any.info;
            ptr      = any.ptr;
            any.ptr  = nullptr;
            any.info = nullptr;
            return;
        }

        info = any.info;
        if (info->move != nullptr) {
            info->move(any.Data(), Data());
        } else if (info->copy != nullptr) {
            info->copy(any.Data(), Data());
        } else if (info->staticInfo != nullptr && info->staticInfo->isTrivial) {
            std::memcpy(Data(), any.Data(), info->staticInfo->size);
        } else {
            info = nullptr;
        }
        any.Destructor();
    }

    Any Any::Create(const TypeInfoRT *info, const void *value)
    {
        Any any;
        if (info == nullptr || info->staticInfo == nullptr || value == nullptr) {
            return any;
        }
        const bool canCopy = info->copy != nullptr || info->staticInfo->isTrivial;
        if (!canCopy) {
            return any;
        }

        const bool                                    heapAllocated = IsHeapAllocated(info);
        std::unique_ptr<void, decltype(&AlignFree)>   allocation(nullptr, &AlignFree);
        void                                         *storage = any.data;
        if (heapAllocated) {
            allocation.reset(AlignMalloc(EffectiveAllocSize(info), EffectiveAlignment(info)));
            if (allocation == nullptr) {
                return any;
            }
            storage = allocation.get();
        }
        if (info->copy != nullptr) {
            info->copy(value, storage);
        } else {
            std::memcpy(storage, value, info->staticInfo->size);
        }
        if (heapAllocated) {
            any.ptr = allocation.release();
        }
        any.info = info;
        return any;
    }

    Any Any::CreateEnum(const TypeInfoRT *info, int64_t raw)
    {
        Any any;
        if (info == nullptr || info->staticInfo == nullptr || !info->staticInfo->isEnum || info->writeEnum == nullptr) {
            return any;
        }
        const bool                                  heapAllocated = IsHeapAllocated(info);
        std::unique_ptr<void, decltype(&AlignFree)> allocation(nullptr, &AlignFree);
        void                                       *storage = any.data;
        if (heapAllocated) {
            allocation.reset(AlignMalloc(EffectiveAllocSize(info), EffectiveAlignment(info)));
            if (allocation == nullptr) {
                return any;
            }
            storage = allocation.get();
        }
        if (!info->writeEnum(storage, raw)) {
            return any;
        }
        if (heapAllocated) {
            any.ptr = allocation.release();
        }
        any.info = info;
        return any;
    }

    bool Any::TryReadEnumInt64(int64_t &out) const
    {
        if (info == nullptr || info->staticInfo == nullptr || !info->staticInfo->isEnum || info->readEnum == nullptr || Data() == nullptr) {
            return false;
        }
        uint64_t unsignedVal = 0;
        return info->readEnum(Data(), out, unsignedVal);
    }

    bool Any::TryReadEnumUint64(uint64_t &out) const
    {
        if (info == nullptr || info->staticInfo == nullptr || !info->staticInfo->isEnum || info->readEnum == nullptr || Data() == nullptr) {
            return false;
        }
        int64_t signedVal = 0;
        return info->readEnum(Data(), signedVal, out);
    }

    bool Any::Equals(const Any &other) const
    {
        if (info == nullptr && other.info == nullptr) {
            return true;
        }
        if (!detail::SameTypeInfo(info, other.info)) {
            return false;
        }
        return EqualsRawImpl(info, Data(), other.Data(), 0);
    }

    bool Any::EqualsRaw(const TypeInfoRT *type, const void *lhs, const void *rhs)
    {
        return EqualsRawImpl(type, lhs, rhs, 0);
    }

} // namespace sky
