#pragma once

#include "core/handles.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace aw {

struct FileIdTag {};
using FileId = Id<FileIdTag>;

struct SourceSpan {
    FileId file = FileId::invalid();
    uint32_t offset = 0;
    uint32_t length = 0;

    [[nodiscard]] constexpr bool is_valid() const noexcept { return file.is_valid(); }
    [[nodiscard]] constexpr uint32_t end() const noexcept { return offset + length; }

    [[nodiscard]] static constexpr SourceSpan merge(SourceSpan a, SourceSpan b) noexcept {
        if (!a.is_valid()) return b;
        if (!b.is_valid() || a.file != b.file) return a;
        uint32_t lo = std::min(a.offset, b.offset);
        uint32_t hi = std::max(a.end(), b.end());
        return SourceSpan{a.file, lo, hi - lo};
    }

    constexpr bool operator==(const SourceSpan&) const noexcept = default;
};

struct LineCol {
    uint32_t line = 1;
    uint32_t col = 1;
    constexpr bool operator==(const LineCol&) const noexcept = default;
};

class SourceFile {
public:
    SourceFile(std::string path, std::string content)
        : path_(std::move(path)), content_(std::move(content)) {
        line_starts_.push_back(0);
        for (uint32_t i = 0; i < content_.size(); ++i) {
            if (content_[i] == '\n') {
                line_starts_.push_back(i + 1);
            }
        }
    }

    [[nodiscard]] std::string_view path() const noexcept { return path_; }
    [[nodiscard]] std::string_view content() const noexcept { return content_; }

    [[nodiscard]] LineCol line_col(uint32_t offset) const noexcept {
        if (offset > content_.size()) offset = static_cast<uint32_t>(content_.size());
        auto it = std::upper_bound(line_starts_.begin(), line_starts_.end(), offset);
        uint32_t line_idx = static_cast<uint32_t>(std::distance(line_starts_.begin(), it) - 1);
        uint32_t col = offset - line_starts_[line_idx] + 1;
        return LineCol{line_idx + 1, col};
    }

    [[nodiscard]] std::string_view line_text(uint32_t line_1based) const noexcept {
        if (line_1based == 0 || line_1based > line_starts_.size()) return {};
        uint32_t start = line_starts_[line_1based - 1];
        uint32_t end = (line_1based < line_starts_.size())
                           ? line_starts_[line_1based]
                           : static_cast<uint32_t>(content_.size());
        while (end > start && (content_[end - 1] == '\n' || content_[end - 1] == '\r')) {
            --end;
        }
        return std::string_view{content_.data() + start, end - start};
    }

    [[nodiscard]] std::string_view slice(SourceSpan span) const noexcept {
        if (span.offset >= content_.size()) return {};
        uint32_t len = std::min(span.length, static_cast<uint32_t>(content_.size()) - span.offset);
        return std::string_view{content_.data() + span.offset, len};
    }

private:
    std::string path_;
    std::string content_;
    std::vector<uint32_t> line_starts_;
};

class SourceManager {
public:
    FileId add_file(std::string path, std::string content) {
        FileId id{static_cast<uint32_t>(files_.size())};
        files_.emplace_back(std::move(path), std::move(content));
        return id;
    }

    [[nodiscard]] const SourceFile& file(FileId id) const noexcept {
        assert(id.raw < files_.size());
        return files_[id.raw];
    }
    [[nodiscard]] uint32_t file_count() const noexcept {
        return static_cast<uint32_t>(files_.size());
    }

    [[nodiscard]] LineCol line_col(SourceSpan span) const noexcept {
        if (!span.is_valid()) return {};
        return files_[span.file.raw].line_col(span.offset);
    }

private:
    // Use std::deque for reference/pointer stability across multi-file imports
    // (small SSO std::string buffers would otherwise invalidate string_views on vector growth).
    std::deque<SourceFile> files_;
};

}  // namespace aw
