#pragma once

#include "core/expected.hpp"
#include "core/source.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aw {

enum class DiagSeverity : uint8_t {
    Error,
    Warning,
    Note,
};

struct DiagLabel {
    SourceSpan span{};
    std::string message;
    bool primary = true;
};

struct Diagnostic {
    std::string code;
    DiagSeverity severity = DiagSeverity::Error;
    std::string message;
    std::vector<DiagLabel> labels;
    std::string help;
};

struct DiagError {
    uint32_t index = 0;
};

template <typename T>
using Result = Expected<T, DiagError>;

class DiagEngine {
public:
    DiagError emit(Diagnostic d) {
        if (d.severity == DiagSeverity::Error) ++error_count_;
        if (d.severity == DiagSeverity::Warning) ++warning_count_;
        uint32_t idx = static_cast<uint32_t>(diags_.size());
        diags_.push_back(std::move(d));
        return DiagError{idx};
    }

    DiagError error(std::string_view code, SourceSpan span, std::string msg,
                    std::string label_msg = {}, std::string help = {}) {
        Diagnostic d;
        d.code = std::string(code);
        d.severity = DiagSeverity::Error;
        d.message = std::move(msg);
        if (span.is_valid()) {
            d.labels.push_back(DiagLabel{span, std::move(label_msg), true});
        }
        d.help = std::move(help);
        return emit(std::move(d));
    }

    DiagError warning(std::string_view code, SourceSpan span, std::string msg,
                      std::string label_msg = {}, std::string help = {}) {
        Diagnostic d;
        d.code = std::string(code);
        d.severity = DiagSeverity::Warning;
        d.message = std::move(msg);
        if (span.is_valid()) {
            d.labels.push_back(DiagLabel{span, std::move(label_msg), true});
        }
        d.help = std::move(help);
        return emit(std::move(d));
    }

    [[nodiscard]] bool has_errors() const noexcept { return error_count_ > 0; }
    [[nodiscard]] uint32_t error_count() const noexcept { return error_count_; }
    [[nodiscard]] uint32_t warning_count() const noexcept { return warning_count_; }
    [[nodiscard]] std::span<const Diagnostic> all() const noexcept { return diags_; }
    void clear() noexcept {
        diags_.clear();
        error_count_ = 0;
        warning_count_ = 0;
    }

    [[nodiscard]] std::string render_all(const SourceManager& sm) const {
        std::string out;
        for (const auto& d : diags_) {
            out += render_one(d, sm);
        }
        return out;
    }

    [[nodiscard]] static std::string render_one(const Diagnostic& d, const SourceManager& sm) {
        std::string_view sev_str = "error";
        if (d.severity == DiagSeverity::Warning) sev_str = "warning";
        else if (d.severity == DiagSeverity::Note) sev_str = "note";

        std::string out;
        if (!d.code.empty()) {
            out += std::format("{}[{}]: {}\n", sev_str, d.code, d.message);
        } else {
            out += std::format("{}: {}\n", sev_str, d.message);
        }

        for (const auto& lbl : d.labels) {
            if (!lbl.span.is_valid()) continue;
            const auto& file = sm.file(lbl.span.file);
            auto lc = file.line_col(lbl.span.offset);
            auto line_txt = file.line_text(lc.line);
            std::string ln = std::to_string(lc.line);
            std::string pad(ln.size(), ' ');

            out += std::format("{}--> {}:{}:{}\n", pad, file.path(), lc.line, lc.col);
            out += std::format("{} |\n", pad);
            out += std::format("{} | {}\n", ln, line_txt);

            uint32_t col0 = lc.col > 0 ? lc.col - 1 : 0;
            uint32_t caret_len = std::max<uint32_t>(1, lbl.span.length);
            if (col0 < line_txt.size()) {
                caret_len = std::min<uint32_t>(caret_len, static_cast<uint32_t>(line_txt.size() - col0));
            }
            char ch = lbl.primary ? '^' : '-';
            std::string caret_pad(col0, ' ');
            std::string carets(caret_len, ch);
            if (!lbl.message.empty()) {
                out += std::format("{} | {}{} {}\n", pad, caret_pad, carets, lbl.message);
            } else {
                out += std::format("{} | {}{}\n", pad, caret_pad, carets);
            }
        }

        if (!d.help.empty()) {
            out += std::format("  = help: {}\n", d.help);
        }
        return out;
    }

private:
    std::vector<Diagnostic> diags_;
    uint32_t error_count_ = 0;
    uint32_t warning_count_ = 0;
};

}  // namespace aw
