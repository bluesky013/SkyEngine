//
// Created by blues on 2024/10/5.
//

#pragma once

#include <core/type/Rtti.h>

namespace sky {

    class SequenceVisitor {
    public:
        SequenceVisitor() = default;
        SequenceVisitor(const ContainerInfo *containerInfo, void *ptr) : info(containerInfo), object(ptr) {}

        SequenceVisitor(const SequenceVisitor &)            = default;
        SequenceVisitor &operator=(const SequenceVisitor &) = default;

        SequenceVisitor(SequenceVisitor &&) noexcept            = default;
        SequenceVisitor &operator=(SequenceVisitor &&) noexcept = default;

        void       *Emplace();
        void        Erase(size_t index);
        void        Clear();
        void        Reserve(size_t count);

        void       *GetByIndex(size_t index);
        const void *GetConstByIndex(size_t index) const;
        size_t      Count() const;
        void        ForEachConst(void (*fn)(const void *elem, void *user), void *user) const;

        const Uuid       &GetValueType() const;
        const TypeInfoRT *GetValueTypeInfo() const;

    private:
        const ContainerInfo *info   = nullptr;
        void                *object = nullptr;
    };


} // namespace sky
