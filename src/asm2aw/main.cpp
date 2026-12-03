#include "asm2aw/translator.hpp"

#include "abi_tables.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

void print_usage() {
    std::printf(
        "asm2aw — translate x86-64 / AArch64 assembly into asmwise (.aw) source\n\n"
        "Usage: asm2aw [options] <input.s> [input2.s ...]\n\n"
        "Options:\n"
        "  --dialect <d>   Input dialect: auto | gas-att | gas-intel | gas-aarch64 |\n"
        "                  nasm | yasm | masm | ml64 | uasm | armasm64 (default: auto)\n"
        "  --abi <abi>     Emitted function ABI: sysv64 | win64 | aapcs64 | apple_arm64 | win_arm64\n"
        "  -D NAME[=VAL]   Define a preprocessor macro/constant (repeatable)\n"
        "  -o <file>       Output .aw file path (default: stdout; merges multiple inputs)\n"
        "  --out-dir <dir> Translate each input 1-to-1 into <dir>/<stem>.aw (batch mode)\n"
        "  --no-comments   Omit generator/skipped-instruction comments\n"
        "  --stats         Print translation statistics to stderr\n"
        "  --strict        Fail on any unsupported instruction instead of skipping\n"
        "  -h, --help      Show this help message\n");
}

bool read_file_fast(const std::string& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    auto sz = ifs.tellg();
    if (sz > 0) {
        out.resize(static_cast<std::size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        ifs.read(out.data(), sz);
        out.resize(static_cast<std::size_t>(ifs.gcount()));
        return !ifs.bad();
    }
    if (sz < 0) {
        ifs.clear();
        std::ostringstream ss;
        ss << ifs.rdbuf();
        out = std::move(ss).str();
        return !ifs.bad();
    }
    out.clear();
    return true;
}

bool write_file_fast(const std::string& path, std::string_view data) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(ofs);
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
    if (name.empty()) return false;
    auto is_id_start = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    auto is_id_cont = [&](char c) {
        return is_id_start(c) || (c >= '0' && c <= '9');
    };
    if (!is_id_start(name.front())) return false;
    for (char c : name) {
        if (!is_id_cont(c)) return false;
    }
    out.emplace_back(std::move(name), std::move(val));
    return true;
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
    bool show_stats = false;
    std::vector<std::string> inputs;

    bool after_dashdash = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (after_dashdash) {
            inputs.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            after_dashdash = true;
        } else if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else if (arg == "--dialect") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "asm2aw: missing argument for --dialect\n");
                return 1;
            }
            if (!aw::asm2aw::parse_dialect_name(argv[++i], opts.dialect)) {
                std::fprintf(stderr, "asm2aw: unknown dialect '%s'\n", argv[i]);
                return 1;
            }
        } else if (arg == "--abi") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "asm2aw: missing argument for --abi\n");
                return 1;
            }
            auto a = aw::gen::parse_abi(argv[++i]);
            if (!a.has_value()) {
                std::fprintf(stderr, "asm2aw: unknown ABI '%s'\n", argv[i]);
                return 1;
            }
            opts.abi = *a;
            opts.abi_explicit = true;
        } else if (arg == "-D") {
            if (i + 1 >= argc || !parse_define_arg(argv[++i], opts.defines)) {
                std::fprintf(stderr, "asm2aw: invalid or missing argument for -D\n");
                return 1;
            }
        } else if (arg.size() > 2 && arg.starts_with("-D")) {
            if (!parse_define_arg(arg.substr(2), opts.defines)) {
                std::fprintf(stderr, "asm2aw: invalid argument for -D: '%s'\n", argv[i]);
                return 1;
            }
        } else if (arg == "-o") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "asm2aw: missing argument for -o\n");
                return 1;
            }
            output_path = argv[++i];
        } else if (arg == "--out-dir") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "asm2aw: missing argument for --out-dir\n");
                return 1;
            }
            out_dir = argv[++i];
        } else if (arg == "--no-comments") {
            opts.preserve_comments = false;
        } else if (arg == "--stats") {
            show_stats = true;
        } else if (arg == "--strict") {
            opts.strict = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "asm2aw: unknown option '%s'\n", argv[i]);
            return 1;
        } else {
            inputs.emplace_back(arg);
        }
    }

    if (inputs.empty()) {
        print_usage();
        return 1;
    }

    if (!output_path.empty() && !out_dir.empty()) {
        std::fprintf(stderr, "asm2aw: cannot specify both -o and --out-dir\n");
        return 1;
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
            opts.source_name = path;
            auto res = aw::asm2aw::translate(buf, opts);
            if (!res.ok) {
                std::fprintf(stderr, "asm2aw: error translating '%s': %s\n",
                             path.c_str(), res.error.c_str());
                return 1;
            }

            std::string stem = std::filesystem::path(path).stem().string();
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

        if (show_stats) print_stats_line(agg);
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

    if (output_path.empty()) {
        if (!res.aw_source.empty() &&
            std::fwrite(res.aw_source.data(), 1, res.aw_source.size(), stdout) != res.aw_source.size()) {
            std::fprintf(stderr, "asm2aw: write error on stdout\n");
            return 1;
        }
    } else if (!write_file_fast(output_path, res.aw_source)) {
        std::fprintf(stderr, "asm2aw: cannot write '%s'\n", output_path.c_str());
        return 1;
    }

    if (show_stats) print_stats_line(res.stats);
    return 0;
}
