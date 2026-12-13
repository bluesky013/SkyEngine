//
// Created by blues on 2024/10/5.
//

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>

namespace sky {

    template <typename T>
    struct IsBasicString : std::false_type {};

    template <typename CharT, typename Traits, typename Alloc>
    struct IsBasicString<std::basic_string<CharT, Traits, Alloc>> : std::true_type {};

    template <typename T>
    struct IsStdArray : std::false_type {};

    template <typename T, size_t N>
    struct IsStdArray<std::array<T, N>> : std::true_type {};

    template <typename T>
    struct IsStdOptional : std::false_type {};

    template <typename T>
    struct IsStdOptional<std::optional<T>> : std::true_type {};

    template <typename T, typename Enable = void>
    struct CheckViewType : std::false_type {};

    template <typename T>
    struct CheckViewType<T, std::enable_if_t<std::is_same_v<typename T::iterator, typename T::const_iterator>>>
        : std::true_type {};

    struct ContainerTraitsBase {
        using YesType = uint16_t;
        using NoType  = uint8_t;

        template <class U>
        static constexpr YesType CheckKeyType(typename U::key_type *);

        template <class U>
        static constexpr NoType CheckKeyType(...);

        template <class U>
        static constexpr YesType CheckValueType(typename U::value_type *);

        template <class U>
        static constexpr NoType CheckValueType(...);

        template <class U>
        static constexpr YesType CheckIterator(typename U::iterator *);

        template <class U>
        static constexpr NoType CheckIterator(...);

        template <class U>
        static constexpr YesType CheckConstIterator(typename U::const_iterator *);

        template <class U>
        static constexpr NoType CheckConstIterator(...);
    };

    template <class T>
    struct ContainerTraits : ContainerTraitsBase {
        using Decayed = std::remove_cv_t<T>;

        static constexpr bool IS_FIXED_ARRAY = IsStdArray<Decayed>::value;
        static constexpr bool IS_OPTIONAL    = IsStdOptional<Decayed>::value;

        static constexpr bool IS_ASSOCIATIVE =
            sizeof(CheckValueType<Decayed>(nullptr)) == sizeof(YesType) &&
            sizeof(CheckIterator<Decayed>(nullptr)) == sizeof(YesType) &&
            sizeof(CheckConstIterator<Decayed>(nullptr)) == sizeof(YesType) &&
            sizeof(CheckKeyType<Decayed>(nullptr)) == sizeof(YesType);

        static constexpr bool IS_SEQUENCE =
            sizeof(CheckValueType<Decayed>(nullptr)) == sizeof(YesType) &&
            sizeof(CheckIterator<Decayed>(nullptr)) == sizeof(YesType) &&
            sizeof(CheckConstIterator<Decayed>(nullptr)) == sizeof(YesType) &&
            sizeof(CheckKeyType<Decayed>(nullptr)) == sizeof(NoType) &&
            !CheckViewType<Decayed>::value &&
            !IsBasicString<Decayed>::value &&
            !IS_FIXED_ARRAY;
    };

    template <class T>
    struct SequenceContainerMap {
        using ValueType = typename T::value_type;
    };

    template <typename T, typename Enable = void>
    struct AssociativeContainerMap {
        static constexpr bool IS_MAP = false;
        using KeyType                = typename T::key_type;
        using ValueType              = typename T::value_type;
    };

    template <typename T>
    struct AssociativeContainerMap<T, std::void_t<typename T::mapped_type>> {
        static constexpr bool IS_MAP = true;
        using KeyType                = typename T::key_type;
        using ValueType              = typename T::mapped_type;
    };

} // namespace sky
