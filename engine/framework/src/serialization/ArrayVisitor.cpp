//
// Created by blues on 2024/10/5.
//

#include <framework/serialization/ArrayVisitor.h>

namespace sky {

    void *SequenceVisitor::Emplace()
    {
        return (info != nullptr && info->sequenceView != nullptr && object != nullptr) ? info->sequenceView->Emplace(object) : nullptr;
    }

    void SequenceVisitor::Erase(size_t index)
    {
        if (info != nullptr && info->sequenceView != nullptr && object != nullptr) {
            info->sequenceView->EraseByIndex(object, index);
        }
    }

    void SequenceVisitor::Clear()
    {
        if (info != nullptr && info->sequenceView != nullptr && object != nullptr) {
            info->sequenceView->Clear(object);
        }
    }

    void SequenceVisitor::Reserve(size_t count)
    {
        if (info != nullptr && info->sequenceView != nullptr && object != nullptr) {
            info->sequenceView->Reserve(object, count);
        }
    }

    void *SequenceVisitor::GetByIndex(size_t index)
    {
        return (info != nullptr && info->sequenceView != nullptr && object != nullptr) ? info->sequenceView->GetByIndex(object, index) : nullptr;
    }

    const void *SequenceVisitor::GetConstByIndex(size_t index) const
    {
        return (info != nullptr && info->sequenceView != nullptr && object != nullptr) ? info->sequenceView->GetConstByIndex(object, index) : nullptr;
    }

    size_t SequenceVisitor::Count() const
    {
        return (info != nullptr && info->sequenceView != nullptr && object != nullptr) ? info->sequenceView->Count(object) : 0;
    }

    void SequenceVisitor::ForEachConst(void (*fn)(const void *elem, void *user), void *user) const
    {
        if (info != nullptr && info->sequenceView != nullptr && object != nullptr && fn != nullptr) {
            info->sequenceView->ForEachConst(object, fn, user);
        }
    }

    const Uuid &SequenceVisitor::GetValueType() const
    {
        return (info != nullptr && info->sequenceView != nullptr) ? info->GetValueTypeId() : Uuid::GetEmpty();
    }

    const TypeInfoRT *SequenceVisitor::GetValueTypeInfo() const
    {
        return (info != nullptr && info->sequenceView != nullptr) ? info->valueTypeInfo : nullptr;
    }

} // namespace sky