//
// Created by Zach Lee on 2023/1/18.
//

#pragma once

#include <core/archive/StreamArchive.h>
#include <core/platform/Platform.h>
#include <framework/serialization/Any.h>
#include <iostream>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/rapidjson.h>
#include <string>
#include <utility>
#include <vector>

namespace sky {

    namespace impl {

        class InputStreamWrapper {
        public:
            using Ch = std::istream::char_type;
            explicit InputStreamWrapper(IInputArchive &s) : stream(s)
            {
            }

            InputStreamWrapper(const InputStreamWrapper &)            = delete;
            InputStreamWrapper &operator=(const InputStreamWrapper &) = delete;

            Ch Peek() const
            {
                int c = stream.Peek();
                return c == std::char_traits<char>::eof() ? '\0' : static_cast<Ch>(c);
            }

            Ch Take()
            {
                int c = stream.Get();
                return c == std::char_traits<char>::eof() ? '\0' : static_cast<Ch>(c);
            }

            size_t Tell() const
            {
                return static_cast<size_t>(stream.Tell());
            }

            Ch *PutBegin()
            {
                SKY_ASSERT(false);
                return nullptr;
            } // NOLINT
            void Put(Ch)
            {
                SKY_ASSERT(false);
            } // NOLINT
            void Flush()
            {
                SKY_ASSERT(false);
            } // NOLINT
            size_t PutEnd(Ch *)
            {
                SKY_ASSERT(false);
                return 0;
            } // NOLINT

        private:
            IInputArchive &stream;
        };

        class OutputStreamWrapper {
        public:
            using Ch = std::istream::char_type;
            explicit OutputStreamWrapper(IOutputArchive &s) : stream(s)
            {
            }

            OutputStreamWrapper(const OutputStreamWrapper &)            = delete;
            OutputStreamWrapper &operator=(const OutputStreamWrapper &) = delete;

            void Put(Ch c)
            {
                stream.Put(c);
            }

            void Flush()
            {
                stream.Flush();
            }

        private:
            IOutputArchive &stream;
        };
    } // namespace impl

    class JsonInputArchive {
    public:
        using Value  = rapidjson::GenericValue<rapidjson::UTF8<>>;
        using Stream = impl::InputStreamWrapper;

        explicit JsonInputArchive(IInputArchive &archive) : stream(archive)
        {
            document.ParseStream(stream);
            PushValue(&document);
        }

        ~JsonInputArchive() = default;

        bool Start(const std::string &name)
        {
            if (!error.empty())
                return false;
            const auto *current = CurrentValue();
            if (!current || !current->IsObject()) {
                SetError("Expected a JSON object with a named member");
                return false;
            }
            const auto &parent = *current;
            auto        iter   = parent.FindMember(name.c_str());
            if (iter == parent.MemberEnd()) {
                return false;
            }
            if (iter->value.IsArray()) {
                PushArray(iter->value, true);
            } else {
                PushValue(&iter->value);
            }
            return true;
        }

        uint32_t StartArray(const std::string &name)
        {
            const auto *current = CurrentValue();
            if (!error.empty() || !current || !current->IsObject())
                return 0;
            const auto &parent = *current;
            auto        iter   = parent.FindMember(name.c_str());
            if (iter != parent.MemberEnd() && iter->value.IsArray()) {
                PushArray(iter->value, false);
                return iter->value.Size();
            }
            return 0;
        }

        // True when the current object has `name` (used to distinguish "absent" from an
        // empty array, which StartArray cannot: both return 0).
        bool HasMember(const std::string &name) const
        {
            const auto *parent = CurrentValue();
            return parent && parent->IsObject() && parent->HasMember(name.c_str());
        }

        // Root or nested array nodes; Start(name) already enters a named array.
        bool IsRootArray() const
        {
            const auto *value = CurrentValue();
            return value && !arrays.back().named && value->IsArray();
        }

        uint32_t StartRootArray()
        {
            if (!error.empty() || !IsRootArray()) {
                return 0;
            }
            const auto *root = CurrentValue();
            PushArray(*root, false);
            return root->Size();
        }

        // Fixed-width values must begin at the first element of an entered array.
        bool RequireArraySize(uint32_t count)
        {
            if (!error.empty())
                return false;
            if (arrays.empty() || !arrays.back().value || arrays.back().index != 0 || arrays.back().value->Size() != count) {
                SetError("JSON array does not have the required number of elements");
                return false;
            }
            return true;
        }

        template <class Func>
        void ForEachMember(Func &&func)
        {
            if (!error.empty())
                return;
            const auto *current = CurrentValue();
            if (!current || !current->IsObject()) {
                SetError("Expected a JSON object");
                return;
            }
            const auto &parent = *current;
            for (auto iter = parent.MemberBegin(); iter != parent.MemberEnd(); ++iter) {
                const auto &member = *iter;

                if constexpr (std::is_invocable_v<Func, const std::string>) {
                    func(member.name.GetString());
                } else {
                    func(member.name.GetString(), member.value);
                }
            }
        }

        void End()
        {
            if (!stack.empty()) {
                stack.pop_back();
                arrays.pop_back();
            }
        }

        bool        LoadBool();
        int32_t     LoadInt();
        uint32_t    LoadUint();
        int64_t     LoadInt64();
        uint64_t    LoadUint64();
        bool        TryLoadUint64(uint64_t &value);
        double      LoadDouble();
        std::string LoadString();
        void        SetError(std::string message)
        {
            if (error.empty())
                error = std::move(message);
        }
        const std::string &GetError() const
        {
            return error;
        }

        template <typename T>
        void LoadArrayElement(T &value)
        {
            if (!RequireArrayElement())
                return;
            const auto depth    = arrays.size();
            const bool named    = arrays.back().named;
            arrays.back().named = false;
            LoadValueById(&value, TypeInfo<T>::RegisteredId());
            if (arrays.size() != depth) {
                SetError("JSON element loader left unbalanced scopes");
                return;
            }
            arrays.back().named = named;
            if (error.empty())
                NextArrayElement();
        }

        void NextArrayElement()
        {
            if (!RequireArrayElement())
                return;
            auto &array = arrays.back();
            ++array.index;
            stack.back() = array.index < array.value->Size() ? &(*array.value)[array.index] : array.value;
        }

        Any  LoadValueById(const Uuid &typeId);
        void LoadValueById(void *ptr, const Uuid &typeId);

        template <typename T>
        void LoadValueObject(T &value)
        {
            if (!CurrentValue()) {
                SetError("JSON input has no current value");
                return;
            }
            LoadValueById(&value, TypeInfo<T>::RegisteredId());
        }

        template <typename T>
        void LoadKeyValue(const std::string &name, T &value)
        {
            if (!Start(name))
                return;
            if constexpr (std::is_enum_v<T>) {
                if (!TryLoadRegisteredEnum(&value, TypeInfo<T>::RegisteredId())) {
                    using UType = std::underlying_type_t<T>;
                    UType v     = 0;
                    LoadValueObject(v);
                    if (error.empty())
                        value = static_cast<T>(v);
                }
            } else {
                LoadValueObject(value);
            }

            End();
        }

    private:
        bool         TryLoadRegisteredEnum(void *ptr, const Uuid &typeId);
        const Value *ScalarValue();
        template <typename T>
        bool LoadScalarValue(T &value);
        bool EnterCurrentArray(uint32_t &outSize)
        {
            if (!error.empty()) {
                return false;
            }
            if (!arrays.empty() && arrays.back().value != nullptr && arrays.back().named && arrays.back().index == 0) {
                PushArray(*arrays.back().value, false);
                outSize = arrays.back().value->Size();
                return true;
            }
            if (IsRootArray()) {
                outSize = StartRootArray();
                return true;
            }
            return false;
        }
        bool IsCurrentNull() const
        {
            const auto *val = CurrentValue();
            return !arrays.empty() && !arrays.back().named && val != nullptr && val->IsNull();
        }
        void LoadValueByInfo(void *ptr, const TypeInfoRT *info, uint32_t depth);
        void LoadCompositeContainer(void *storage, const ContainerInfo *containerInfo, uint32_t depth);

        struct ArrayCursor {
            const Value *value = nullptr;
            uint32_t     index = 0;
            bool         named = false;
        };
        const Value *CurrentValue() const
        {
            if (stack.empty())
                return nullptr;
            const auto &array = arrays.back();
            return array.value && array.index >= array.value->Size() ? nullptr : stack.back();
        }
        void PushValue(const Value *value)
        {
            stack.push_back(value);
            arrays.emplace_back();
        }
        void PushArray(const Value &value, bool named)
        {
            // Keep an exhausted cursor on its owner, never on a one-past-end pointer.
            stack.push_back(value.Empty() ? &value : &value[0]);
            arrays.push_back({&value, 0, named});
        }
        bool RequireArrayElement()
        {
            if (!error.empty())
                return false;
            if (arrays.empty() || !arrays.back().value || !CurrentValue()) {
                SetError("JSON array has no current element");
                return false;
            }
            return true;
        }

        Stream                     stream;
        rapidjson::Document        document;
        std::vector<const Value *> stack;
        std::vector<ArrayCursor>   arrays;
        std::string                error;
    };

    class JsonOutputArchive {
    public:
        using Stream  = impl::OutputStreamWrapper;
        using Writter = rapidjson::PrettyWriter<Stream>;

        explicit JsonOutputArchive(IOutputArchive &s) : stream(s), writer(stream)
        {
        }
        ~JsonOutputArchive() = default;

        void StartObject()
        {
            writer.StartObject();
        }
        void EndObject()
        {
            writer.EndObject();
        };

        void StartArray()
        {
            writer.StartArray();
        }
        void EndArray()
        {
            writer.EndArray();
        }

        template <typename T>
        void SaveEnum(const T &v)
        {
            static_assert(std::is_enum_v<T>);
            SaveValue(static_cast<std::underlying_type_t<T>>(v));
        }

        void SaveValue(bool v)
        {
            writer.Bool(v);
        }
        void SaveValue(uint32_t v)
        {
            writer.Uint(v);
        }
        void SaveValue(int32_t v)
        {
            writer.Int(v);
        }
        void SaveValue(int64_t i64)
        {
            writer.Int64(i64);
        }
        void SaveValue(uint64_t u64)
        {
            writer.Uint64(u64);
        }
        void SaveValue(double v)
        {
            writer.Double(v);
        }

        void SaveValue(std::string const &s)
        {
            writer.String(s.c_str(), static_cast<rapidjson::SizeType>(s.size()));
        }
        void SaveValue(std::string_view const &s)
        {
            writer.String(s.data(), static_cast<rapidjson::SizeType>(s.size()));
        }
        void SaveValue(char const *s)
        {
            writer.String(s);
        }
        void SaveValue(std::nullptr_t)
        {
            writer.Null();
        }

        void SaveValueObject(const Any &any);
        void SaveValueObject(const void *ptr, const Uuid &id);
        template <typename T, typename = std::enable_if<!std::is_same_v<T, Any>, void>>
        void SaveValueObject(const T &value)
        {
            SaveValueObject(&value, TypeInfo<T>::RegisteredId());
        }

        template <typename T>
        void SaveValueObject(const std::string &key, const T &value)
        {
            Key(key.c_str());
            if constexpr (std::is_enum_v<T>) {
                SaveValueObject(static_cast<std::underlying_type_t<T>>(value));
            } else {
                SaveValueObject(value);
            }
        }

        void Key(const char *key)
        {
            writer.Key(key);
        }

    protected:
        void SaveValueByInfo(const void *ptr, const TypeInfoRT *info, uint32_t depth);
        void SaveCompositeContainer(const void *storage, const ContainerInfo *containerInfo, uint32_t depth);

        Stream  stream;
        Writter writer;
    };

} // namespace sky
