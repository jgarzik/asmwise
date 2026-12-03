#include "asm2aw/translator.hpp"

#include "abi_tables.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void print_usage() {
    std::printf(
        "asm2aw — translate x86-64 / AArch64 assembly into asmwise (.aw) source\n\n"
        "Usage: asm2aw [options] <input.s> [input2.s ...]\n\n"
        "Options:\n"
        "  --dialect <d>   Input dialect: auto | gas-att | gas-intel | gas-aarch64 (default: auto)\n"
        "  --abi <abi>     Emitted function ABI: sysv64 | win64 | aapcs64 | apple_arm64 | win_arm64\n"
        "  -o <file>       Output .aw file path (default: stdout)\n"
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

}  // namespace

int main(int argc, char** argv) {
    aw::asm2aw::TranslateOptions opts;
    std::string output_path;
    bool show_stats = false;
    std::vector<std::string> inputs;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "-h" || arg == "--help") {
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
        } else if (arg == "-o") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "asm2aw: missing argument for -o\n");
                return 1;
            }
            output_path = argv[++i];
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

    opts.source_name = (inputs.size() == 1) ? inputs[0] : (inputs[0] + " (+" + std::to_string(inputs.size() - 1) + " files)");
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
    } else {
        std::ofstream ofs(output_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            std::fprintf(stderr, "asm2aw: cannot write '%s'\n", output_path.c_str());
            return 1;
        }
        ofs.write(res.aw_source.data(), static_cast<std::streamsize>(res.aw_source.size()));
        if (!ofs) {
            std::fprintf(stderr, "asm2aw: I/O error writing '%s'\n", output_path.c_str());
            return 1;
        }
    }

    if (show_stats) {
        uint64_t total_insts = res.stats.insts_translated + res.stats.insts_skipped;
        double pct = total_insts > 0
                         ? (100.0 * static_cast<double>(res.stats.insts_translated) /
                            static_cast<double>(total_insts))
                         : 100.0;
        std::fprintf(stderr,
                     "[asm2aw] lines=%llu fns=%llu labels=%llu insts=%llu (%.1f%% translated, %llu normalized, %llu skipped) dirs=%llu\n",
                     static_cast<unsigned long long>(res.stats.lines_read),
                     static_cast<unsigned long long>(res.stats.functions_emitted),
                     static_cast<unsigned long long>(res.stats.labels_emitted),
                     static_cast<unsigned long long>(res.stats.insts_translated),
                     pct,
                     static_cast<unsigned long long>(res.stats.insts_normalized),
                     static_cast<unsigned long long>(res.stats.insts_skipped),
                     static_cast<unsigned long long>(res.stats.directives_skipped));
    }
    return 0;
}
