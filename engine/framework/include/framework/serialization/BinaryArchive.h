//
// Created by Zach Lee on 2023/2/19.
//

#pragma once

#include <core/archive/StreamArchive.h>
#include <core/template/Flags.h>
#include <core/util/Uuid.h>
#include <iostream>

namespace sky {
    struct ContainerInfo;
    struct TypeInfoRT;

    class BinaryInputArchive {
    public:
        explicit BinaryInputArchive(IStreamArchive &arc) : archive(arc)
        {
        }

        ~BinaryInputArchive() = default;

        void LoadValue(char *data, size_t size)
        {
            if (valid) {
                valid = archive.LoadRaw(data, size);
            }
        }
        bool IsValid() const
        {
            return valid;
        }
        void Invalidate()
        {
            valid = false;
        }

        template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T> || is_binary_serializable_v<T> || std::is_enum_v<T>>>
        void LoadValue(T &v)
        {
            LoadValue(reinterpret_cast<char *>(std::addressof(v)), sizeof(T));
        }

        uint64_t GetRemainingBytes()
        {
            if (!valid) {
                return 0;
            }
            auto      &stream   = archive.GetStream();
            const auto position = stream.tellg();
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(position);
            if (!stream || position < 0 || end < position) {
                valid = false;
                return 0;
            }
            return static_cast<uint64_t>(end - position);
        }

        template <typename E, typename = std::enable_if_t<std::is_enum_v<E>>>
        void LoadEnumU32(E &v, E end = E::END)
        {
            uint32_t raw = 0;
            LoadValue(raw);
            if (!valid || raw >= static_cast<uint32_t>(end)) {
                valid = false;
                return;
            }
            v = static_cast<E>(raw);
        }

        void LoadValue(std::string &v)
        {
            uint32_t length = 0;
            LoadValue(length);
            if (!valid) {
                return;
            }
            if (GetRemainingBytes() < length) {
                valid = false;
                return;
            }
            std::string candidate(length, '\0');
            LoadValue(candidate.data(), length);
            if (valid)
                v = std::move(candidate);
        }

        void LoadObject(void *ptr, const Uuid &id);

        const IStreamArchive &GetStream() const
        {
            return archive;
        }

    protected:
        void LoadObjectByInfo(void *ptr, const TypeInfoRT *info, uint32_t depth);
        void LoadCompositeContainer(void *storage, const ContainerInfo *containerInfo, uint32_t depth);

        IStreamArchive &archive;
        bool            valid = true;
    };

    class BinaryOutputArchive {
    public:
        explicit BinaryOutputArchive(OStreamArchive &arc) : archive(arc)
        {
        }
        ~BinaryOutputArchive() = default;

        void SaveValue(const char *data, size_t size)
        {
            if (valid) {
                valid = archive.SaveRaw(data, size);
            }
        }
        bool IsValid() const
        {
            return valid;
        }
        void Invalidate()
        {
            valid = false;
        }

        template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T> || is_binary_serializable_v<T> || std::is_enum_v<T>>>
        void SaveValue(const T &v)
        {
            SaveValue(reinterpret_cast<const char *>(std::addressof(v)), sizeof(T));
        }

        template <typename E, typename = std::enable_if_t<std::is_enum_v<E>>>
        void SaveEnumU32(E v)
        {
            SaveValue(static_cast<uint32_t>(v));
        }

        void SaveValue(const std::string &v)
        {
            SaveValue(static_cast<uint32_t>(v.length()));
            SaveValue(v.data(), static_cast<uint32_t>(v.length()));
        }

        void SaveValue(const std::string_view &v)
        {
            SaveValue(static_cast<uint32_t>(v.length()));
            SaveValue(v.data(), static_cast<uint32_t>(v.length()));
        }

        void SaveObject(const void *data, const Uuid &id);

        const OStreamArchive &GetStream() const
        {
            return archive;
        }

    protected:
        void SaveObjectByInfo(const void *ptr, const TypeInfoRT *info, uint32_t depth);
        void SaveCompositeContainer(const void *storage, const ContainerInfo *containerInfo, uint32_t depth);

        OStreamArchive &archive;
        bool            valid = true;
    };
} // namespace sky
