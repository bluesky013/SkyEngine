//
// Created by blues on 2024/5/5.
//

#pragma once

#include <core/type/TypeInfoObj.h>

namespace sky {

    template <typename T>
    struct TypeInfo {
        static const TypeInfoRT *RtInfo()
        {
            return TypeInfoObj<std::remove_cv_t<T>>::Get()->RtInfo();
        }

        static const Uuid &RegisteredId()
        {
            return RtInfo()->registeredId;
        }
    };

} // namespace sky