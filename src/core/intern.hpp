#pragma once

#include "core/handles.hpp"

#include <cassert>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aw {

struct SymStrTag {};
using SymStr = Id<SymStrTag>;

// Arena-backed string interner with pointer-stable std::string_view storage.
class StringInterner {
public:
    SymStr intern(std::string_view sv) {
        if (auto it = map_.find(sv); it != map_.end()) {
            return it->second;
        }
        std::string& stored = storage_.emplace_back(sv);
        std::string_view view = stored;
        SymStr id{static_cast<uint32_t>(views_.size())};
        views_.push_back(view);
        map_.emplace(view, id);
        return id;
    }

    [[nodiscard]] SymStr lookup(std::string_view sv) const {
        if (auto it = map_.find(sv); it != map_.end()) {
            return it->second;
        }
        return SymStr::invalid();
    }

    [[nodiscard]] std::string_view view(SymStr id) const noexcept {
        assert(id.is_valid() && id.raw < views_.size());
        return views_[id.raw];
    }

    [[nodiscard]] uint32_t size() const noexcept {
        return static_cast<uint32_t>(views_.size());
    }

private:
    std::deque<std::string> storage_;
    std::vector<std::string_view> views_;
    std::unordered_map<std::string_view, SymStr> map_;
};

}  // namespace aw
