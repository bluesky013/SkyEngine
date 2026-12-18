//
// Created on 2026/12/02.
//

#pragma once

#include <algorithm>
#include <cmath>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace sky::pcg::city::json {
    using Value     = rapidjson::Value;
    using Allocator = rapidjson::Document::AllocatorType;
    inline Value Text(std::string_view text, Allocator &allocator)
    {
        return Value(text.data(), static_cast<rapidjson::SizeType>(text.size()), allocator);
    }
    inline Value Copy(const Value &value, Allocator &allocator)
    {
        return Value(value, allocator);
    }
    inline Value Object(std::initializer_list<std::pair<const char *, Value>> members, Allocator &allocator)
    {
        Value result(rapidjson::kObjectType);
        for (const auto &item : members)
            result.AddMember(Text(item.first, allocator), Copy(item.second, allocator), allocator);
        return result;
    }
    inline Value Array(std::initializer_list<Value> values, Allocator &allocator)
    {
        Value result(rapidjson::kArrayType);
        for (const auto &v : values)
            result.PushBack(Copy(v, allocator), allocator);
        return result;
    }
    template <typename T>
    Value Numbers(const T &values, Allocator &allocator)
    {
        Value result(rapidjson::kArrayType);
        for (auto v : values)
            result.PushBack(Value(static_cast<double>(v)), allocator);
        return result;
    }
    inline Value *Find(Value &value, std::initializer_list<const char *> path)
    {
        auto *p = &value;
        for (const auto *name : path) {
            if (!p->IsObject())
                return nullptr;
            const auto found = p->FindMember(name);
            if (found == p->MemberEnd())
                return nullptr;
            p = &found->value;
        }
        return p;
    }
    inline const Value *Find(const Value &value, std::initializer_list<const char *> path)
    {
        const auto *p = &value;
        for (const auto *name : path) {
            if (!p->IsObject())
                return nullptr;
            const auto found = p->FindMember(name);
            if (found == p->MemberEnd())
                return nullptr;
            p = &found->value;
        }
        return p;
    }
    inline bool Parse(std::string_view bytes, rapidjson::Document &doc)
    {
        doc.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag | rapidjson::kParseFullPrecisionFlag>(bytes.data(),
                                                                                                                               bytes.size());
        if (doc.HasParseError())
            return false;
        std::vector<std::pair<const Value *, uint32_t>> stack{{&doc, 0}};
        while (!stack.empty()) {
            const auto [v, depth] = stack.back();
            stack.pop_back();
            if (depth > 64)
                return false;
            if (v->IsObject()) {
                std::set<std::string> keys;
                for (const auto &m : v->GetObject()) {
                    if (!keys.emplace(m.name.GetString(), m.name.GetStringLength()).second)
                        return false;
                    stack.emplace_back(&m.value, depth + 1);
                }
            } else if (v->IsArray())
                for (const auto &e : v->GetArray())
                    stack.emplace_back(&e, depth + 1);
        }
        return true;
    }
    inline void Sort(Value &root, Allocator &allocator)
    {
        std::vector<Value *> pending{&root};
        while (!pending.empty()) {
            auto *v = pending.back();
            pending.pop_back();
            if (v->IsObject()) {
                std::vector<Value::MemberIterator> members;
                for (auto it = v->MemberBegin(); it != v->MemberEnd(); ++it)
                    members.push_back(it);
                std::sort(members.begin(), members.end(), [](auto a, auto b) {
                    return std::string_view(a->name.GetString(), a->name.GetStringLength()) <
                           std::string_view(b->name.GetString(), b->name.GetStringLength());
                });
                Value sorted(rapidjson::kObjectType);
                for (auto member : members)
                    sorted.AddMember(member->name, member->value, allocator);
                v->Swap(sorted);
                for (auto &member : v->GetObject())
                    pending.push_back(&member.value);
            } else if (v->IsArray())
                for (auto &item : v->GetArray())
                    pending.push_back(&item);
        }
    }
    inline bool Encode(const Value &value, std::string &out, bool sorted = false)
    {
        rapidjson::Document copy;
        copy.CopyFrom(value, copy.GetAllocator());
        if (sorted)
            Sort(copy, copy.GetAllocator());
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        if (!copy.Accept(writer))
            return false;
        out.assign(buffer.GetString(), buffer.GetSize());
        return true;
    }
} // namespace sky::pcg::city::json
