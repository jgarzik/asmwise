#include "asm2aw/preprocess.hpp"
#include "asm2aw/translator.hpp"

#include "abi_tables.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {

constexpr const char* kAsm2AwVersion = "asm2aw 0.1.0 (asmwise multi-syntax assembly translator)";

bool stdin_is_tty() noexcept {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

void print_usage() {
    std::printf(
        "asm2aw — translate x86-64 / AArch64 assembly into asmwise (.aw) source\n\n"
        "Usage: asm2aw [options] <input.s | -> [input2.s ...]\n\n"
        "Options:\n"
        "  -x, --dialect <d>   Input dialect: auto | gas-att | gas-intel | gas-aarch64 |\n"
        "                      nasm | yasm | masm | ml64 | uasm | armasm64 (default: auto)\n"
        "  --abi <abi>         Emitted function ABI: sysv64 | win64 | aapcs64 | apple_arm64 | win_arm64\n"
        "  --target <triple>   Infer ABI from target triple (e.g. x86_64-windows, aarch64-macos)\n"
        "  -I, --include <dir> Add include search directory for #include/.include/%%include/INCLUDE\n"
        "  -D NAME[=VAL]       Define a preprocessor macro/constant (repeatable)\n"
        "  -U NAME             Undefine a built-in or defined macro (repeatable)\n"
        "  -E                  Preprocess only (expand macros/includes/conditionals, do not translate)\n"
        "  -o, --output <file> Output file path, or '-' for stdout (default: stdout)\n"
        "  --out-dir <dir>     Translate each input 1-to-1 into <dir>/<stem>.aw (batch mode)\n"
        "  --no-comments       Omit generator/skipped-instruction comments\n"
        "  --stats             Print translation statistics to stderr\n"
        "  --strict            Fail on any unsupported instruction instead of skipping\n"
        "  -v, --verbose       Print detected dialect and translation stats to stderr\n"
        "  -q, --quiet         Suppress non-error stderr output\n"
        "  -V, --version       Print version information and exit\n"
        "  -h, --help          Show this help message\n");
}

bool read_stdin_all(std::string& out) {
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    out = std::move(ss).str();
    return !std::cin.bad();
}

bool read_file_fast(const std::string& path, std::string& out) {
    if (path == "-") return read_stdin_all(out);
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) return false;
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    auto sz = ifs.tellg();
    constexpr std::streamoff kMaxInputBytes = static_cast<std::streamoff>(256ull * 1024ull * 1024ull);
    if (sz != std::streampos(-1) && static_cast<std::streamoff>(sz) > kMaxInputBytes) return false;
    if (sz > 0) {
        out.resize(static_cast<std::size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        ifs.read(out.data(), sz);
        out.resize(static_cast<std::size_t>(ifs.gcount()));
        return !ifs.bad();
    }
    ifs.clear();
    ifs.seekg(0, std::ios::beg);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    out = std::move(ss).str();
    return !ifs.bad();
}

bool write_file_fast(const std::string& path, std::string_view data) {
    if (path.empty() || path == "-") {
        return data.empty() ||
               std::fwrite(data.data(), 1, data.size(), stdout) == data.size();
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(ofs);
}

bool is_valid_macro_ident(std::string_view name) noexcept {
    if (name.empty()) return false;
    auto is_start = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    if (!is_start(name.front())) return false;
    for (char c : name) {
        if (!is_start(c) && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

bool parse_define_arg(std::string_view def, std::vector<std::pair<std::string, std::string>>& out) {
    if (def.empty()) return false;
    auto eq = def.find('=');
    std::string name;
    std::string val = "1";
    if (eq == std::string_view::npos) {
        name = std::string(def);
    } else {
        name = std::string(def.substr(0, eq));
        val = std::string(def.substr(eq + 1));
    }
    if (!is_valid_macro_ident(name)) return false;
    out.emplace_back(std::move(name), std::move(val));
    return true;
}

bool parse_target_abi(std::string_view s, aw::gen::AbiKind& out) noexcept {
    if (s == "x86_64-linux-elf" || s == "x86_64-linux" ||
        s == "x86_64-macos-macho" || s == "x86_64-macos") {
        out = aw::gen::AbiKind::sysv64;
        return true;
    }
    if (s == "x86_64-windows-coff" || s == "x86_64-windows") {
        out = aw::gen::AbiKind::win64;
        return true;
    }
    if (s == "aarch64-linux-elf" || s == "aarch64-linux") {
        out = aw::gen::AbiKind::aapcs64;
        return true;
    }
    if (s == "aarch64-macos-macho" || s == "aarch64-macos" ||
        s == "arm64-macos" || s == "arm64-macos-macho") {
        out = aw::gen::AbiKind::apple_arm64;
        return true;
    }
    if (s == "aarch64-windows-coff" || s == "aarch64-windows" ||
        s == "arm64-windows" || s == "arm64-windows-coff") {
        out = aw::gen::AbiKind::win_arm64;
        return true;
    }
    return false;
}

void print_stats_line(const aw::asm2aw::TranslateStats& s) {
    uint64_t total_insts = s.insts_translated + s.insts_skipped;
    double pct = total_insts > 0
                     ? (100.0 * static_cast<double>(s.insts_translated) /
                        static_cast<double>(total_insts))
                     : 100.0;
    std::fprintf(stderr,
                 "[asm2aw] lines=%llu fns=%llu labels=%llu data=%llu insts=%llu (%.1f%% translated, %llu normalized, %llu skipped) dirs=%llu\n",
                 static_cast<unsigned long long>(s.lines_read),
                 static_cast<unsigned long long>(s.functions_emitted),
                 static_cast<unsigned long long>(s.labels_emitted),
                 static_cast<unsigned long long>(s.data_items_emitted),
                 static_cast<unsigned long long>(s.insts_translated),
                 pct,
                 static_cast<unsigned long long>(s.insts_normalized),
                 static_cast<unsigned long long>(s.insts_skipped),
                 static_cast<unsigned long long>(s.directives_skipped));
}

}  // namespace

int main(int argc, char** argv) {
    aw::asm2aw::TranslateOptions opts;
    std::string output_path;
    std::string out_dir;
    bool preprocess_only = false;
    bool show_stats = false;
    bool verbose = false;
    bool quiet = false;
    std::vector<std::string> inputs;

    auto consume_opt_val = [&](int& i, std::string_view arg, std::string_view eq_prefix,
                               std::string_view& val_out) -> bool {
        if (arg.starts_with(eq_prefix)) {
            val_out = arg.substr(eq_prefix.size());
            return true;
        }
        if (i + 1 >= argc) return false;
        val_out = argv[++i];
        return true;
    };

    bool after_dashdash = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (after_dashdash) {
            inputs.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            after_dashdash = true;
        } else if (arg == "-") {
            inputs.emplace_back("-");
        } else if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else if (arg == "-V" || arg == "--version") {
            std::printf("%s\n", kAsm2AwVersion);
            return 0;
        } else if (arg == "--dialect" || arg.starts_with("--dialect=") || arg == "-x") {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--dialect=", val)) {
                std::fprintf(stderr, "asm2aw: missing argument for %.*s\n",
                             static_cast<int>(arg.size()), arg.data());
                return 1;
            }
            if (!aw::asm2aw::parse_dialect_name(val, opts.dialect)) {
                std::fprintf(stderr, "asm2aw: unknown dialect '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 1;
            }
        } else if (arg.size() > 2 && arg.starts_with("-x")) {
            std::string_view val = arg.substr(2);
            if (!aw::asm2aw::parse_dialect_name(val, opts.dialect)) {
                std::fprintf(stderr, "asm2aw: unknown dialect '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 1;
            }
        } else if (arg == "--abi" || arg.starts_with("--abi=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--abi=", val)) {
                std::fprintf(stderr, "asm2aw: missing argument for --abi\n");
                return 1;
            }
            auto a = aw::gen::parse_abi(val);
            if (!a.has_value()) {
                std::fprintf(stderr, "asm2aw: unknown ABI '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 1;
            }
            opts.abi = *a;
            opts.abi_explicit = true;
        } else if (arg == "--target" || arg.starts_with("--target=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--target=", val)) {
                std::fprintf(stderr, "asm2aw: missing argument for --target\n");
                return 1;
            }
            aw::gen::AbiKind inferred;
            if (!parse_target_abi(val, inferred)) {
                std::fprintf(stderr, "asm2aw: unknown target triple '%.*s'\n",
                             static_cast<int>(val.size()), val.data());
                return 1;
            }
            opts.abi = inferred;
            opts.abi_explicit = true;
        } else if (arg == "-I" || arg == "--include" || arg.starts_with("--include=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--include=", val) || val.empty()) {
                std::fprintf(stderr, "asm2aw: missing argument for -I\n");
                return 1;
            }
            opts.include_dirs.emplace_back(val);
        } else if (arg.size() > 2 && arg.starts_with("-I")) {
            opts.include_dirs.emplace_back(arg.substr(2));
        } else if (arg == "-D") {
            if (i + 1 >= argc || !parse_define_arg(argv[++i], opts.defines)) {
                std::fprintf(stderr, "asm2aw: invalid or missing argument for -D\n");
                return 1;
            }
            const std::string& dname = opts.defines.back().first;
            std::erase(opts.undefines, dname);
        } else if (arg.size() > 2 && arg.starts_with("-D")) {
            if (!parse_define_arg(arg.substr(2), opts.defines)) {
                std::fprintf(stderr, "asm2aw: invalid argument for -D: '%s'\n", argv[i]);
                return 1;
            }
            const std::string& dname = opts.defines.back().first;
            std::erase(opts.undefines, dname);
        } else if (arg == "-U") {
            if (i + 1 >= argc || !is_valid_macro_ident(argv[++i])) {
                std::fprintf(stderr, "asm2aw: invalid or missing argument for -U\n");
                return 1;
            }
            std::string sym(argv[i]);
            std::erase_if(opts.defines, [&](const auto& kv) { return kv.first == sym; });
            opts.undefines.push_back(std::move(sym));
        } else if (arg.size() > 2 && arg.starts_with("-U")) {
            std::string_view sym_sv = arg.substr(2);
            if (!is_valid_macro_ident(sym_sv)) {
                std::fprintf(stderr, "asm2aw: invalid argument for -U: '%s'\n", argv[i]);
                return 1;
            }
            std::string sym(sym_sv);
            std::erase_if(opts.defines, [&](const auto& kv) { return kv.first == sym; });
            opts.undefines.push_back(std::move(sym));
        } else if (arg == "-E") {
            preprocess_only = true;
        } else if (arg == "-o" || arg == "--output" || arg.starts_with("--output=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--output=", val) || val.empty()) {
                std::fprintf(stderr, "asm2aw: missing argument for -o\n");
                return 1;
            }
            output_path = std::string(val);
        } else if (arg.size() > 2 && arg.starts_with("-o")) {
            output_path = std::string(arg.substr(2));
        } else if (arg == "--out-dir" || arg.starts_with("--out-dir=")) {
            std::string_view val;
            if (!consume_opt_val(i, arg, "--out-dir=", val) || val.empty()) {
                std::fprintf(stderr, "asm2aw: missing argument for --out-dir\n");
                return 1;
            }
            out_dir = std::string(val);
        } else if (arg == "--no-comments") {
            opts.preserve_comments = false;
        } else if (arg == "--stats") {
            show_stats = true;
        } else if (arg == "--strict") {
            opts.strict = true;
        } else if (arg == "-v" || arg == "--verbose") {
            verbose = true;
            show_stats = true;
        } else if (arg == "-q" || arg == "--quiet") {
            quiet = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "asm2aw: unknown option '%s'\n", argv[i]);
            return 1;
        } else {
            inputs.emplace_back(arg);
        }
    }

    // If no input paths were provided and stdin is piped, read from stdin automatically!
    if (inputs.empty()) {
        if (!stdin_is_tty()) {
            inputs.emplace_back("-");
        } else {
            print_usage();
            return 1;
        }
    }

    if (!output_path.empty() && !out_dir.empty()) {
        std::fprintf(stderr, "asm2aw: cannot specify both -o and --out-dir\n");
        return 1;
    }

    if (preprocess_only && !out_dir.empty()) {
        std::fprintf(stderr, "asm2aw: cannot specify both -E and --out-dir\n");
        return 1;
    }

    // Preprocess-only mode (`-E`)
    if (preprocess_only) {
        std::string combined;
        for (const auto& path : inputs) {
            std::string buf;
            if (!read_file_fast(path, buf)) {
                std::fprintf(stderr, "asm2aw: cannot read '%s'\n", path.c_str());
                return 1;
            }
            if (verbose && !quiet) {
                aw::asm2aw::Dialect d =
                    (opts.dialect == aw::asm2aw::Dialect::Auto) ? aw::asm2aw::detect_dialect(buf) : opts.dialect;
                std::fprintf(stderr, "[asm2aw] input '%s' -> dialect: %.*s\n",
                             path.c_str(),
                             static_cast<int>(aw::asm2aw::dialect_name(d).size()),
                             aw::asm2aw::dialect_name(d).data());
            }
            opts.source_name = path;
            aw::asm2aw::Dialect d =
                (opts.dialect == aw::asm2aw::Dialect::Auto) ? aw::asm2aw::detect_dialect(buf) : opts.dialect;
            if (verbose && !quiet) {
                std::fprintf(stderr, "[asm2aw] preprocess '%s' (dialect: %.*s)\n",
                             path.c_str(),
                             static_cast<int>(aw::asm2aw::dialect_name(d).size()),
                             aw::asm2aw::dialect_name(d).data());
            }
            auto pp = aw::asm2aw::preprocess_source(buf, d, opts);
            if (pp.truncated && !quiet) {
                std::fprintf(stderr, "asm2aw: warning: preprocessing output truncated at safety cap for '%s'\n",
                             path.c_str());
            }
            combined.append(pp.text);
            if (!combined.empty() && combined.back() != '\n') combined.push_back('\n');
        }
        if (!write_file_fast(output_path, combined)) {
            std::fprintf(stderr, "asm2aw: cannot write '%s'\n",
                         output_path.empty() ? "stdout" : output_path.c_str());
            return 1;
        }
        return 0;
    }

    // Batch 1-to-1 mode (`--out-dir <dir>`)
    if (!out_dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(out_dir, ec);
        if (ec) {
            std::fprintf(stderr, "asm2aw: cannot create output directory '%s': %s\n",
                         out_dir.c_str(), ec.message().c_str());
            return 1;
        }

        aw::asm2aw::TranslateStats agg{};
        std::unordered_set<std::string> used_stems;
        std::string buf;

        for (const auto& path : inputs) {
            if (!read_file_fast(path, buf)) {
                std::fprintf(stderr, "asm2aw: cannot read '%s'\n", path.c_str());
                return 1;
            }
            if (verbose && !quiet) {
                aw::asm2aw::Dialect d =
                    (opts.dialect == aw::asm2aw::Dialect::Auto) ? aw::asm2aw::detect_dialect(buf) : opts.dialect;
                std::fprintf(stderr, "[asm2aw] input '%s' -> dialect: %.*s\n",
                             path.c_str(),
                             static_cast<int>(aw::asm2aw::dialect_name(d).size()),
                             aw::asm2aw::dialect_name(d).data());
            }
            opts.source_name = path;
            auto res = aw::asm2aw::translate(buf, opts);
            if (!res.ok) {
                std::fprintf(stderr, "asm2aw: error translating '%s': %s\n",
                             path.c_str(), res.error.c_str());
                return 1;
            }

            std::string stem = (path == "-") ? std::string("stdin")
                                             : std::filesystem::path(path).stem().string();
            if (stem.empty()) stem = "out";
            std::string unique_stem = stem;
            uint32_t k = 1;
            while (!used_stems.insert(unique_stem).second) {
                unique_stem = stem + "_" + std::to_string(++k);
            }

            std::filesystem::path dst = std::filesystem::path(out_dir) / (unique_stem + ".aw");
            std::string dst_str = dst.string();
            if (!write_file_fast(dst_str, res.aw_source)) {
                std::fprintf(stderr, "asm2aw: cannot write '%s'\n", dst_str.c_str());
                return 1;
            }

            agg.lines_read += res.stats.lines_read;
            agg.functions_emitted += res.stats.functions_emitted;
            agg.labels_emitted += res.stats.labels_emitted;
            agg.data_items_emitted += res.stats.data_items_emitted;
            agg.insts_translated += res.stats.insts_translated;
            agg.insts_normalized += res.stats.insts_normalized;
            agg.insts_skipped += res.stats.insts_skipped;
            agg.directives_skipped += res.stats.directives_skipped;
        }

        if (show_stats && !quiet) print_stats_line(agg);
        return 0;
    }

    // Standard single/merged output mode
    std::vector<std::string> file_bufs;
    file_bufs.reserve(inputs.size());
    std::vector<std::string_view> file_views;
    file_views.reserve(inputs.size());
    for (const auto& path : inputs) {
        std::string buf;
        if (!read_file_fast(path, buf)) {
            std::fprintf(stderr, "asm2aw: cannot read '%s'\n", path.c_str());
            return 1;
        }
        if (verbose && !quiet) {
            aw::asm2aw::Dialect d =
                (opts.dialect == aw::asm2aw::Dialect::Auto) ? aw::asm2aw::detect_dialect(buf) : opts.dialect;
            std::fprintf(stderr, "[asm2aw] input '%s' -> dialect: %.*s\n",
                         path.c_str(),
                         static_cast<int>(aw::asm2aw::dialect_name(d).size()),
                         aw::asm2aw::dialect_name(d).data());
        }
        file_bufs.push_back(std::move(buf));
    }
    for (const auto& buf : file_bufs) {
        file_views.push_back(buf);
    }

    opts.source_name = (inputs.size() == 1) ? inputs[0]
                                            : (inputs[0] + " (+" + std::to_string(inputs.size() - 1) + " files)");
    auto res = aw::asm2aw::translate_files(file_views, opts);
    if (!res.ok) {
        std::fprintf(stderr, "asm2aw: error: %s\n", res.error.c_str());
        return 1;
    }

    if (!write_file_fast(output_path, res.aw_source)) {
        std::fprintf(stderr, "asm2aw: cannot write '%s'\n",
                     output_path.empty() ? "stdout" : output_path.c_str());
        return 1;
    }

    if (show_stats && !quiet) print_stats_line(res.stats);
    return 0;
}
