#pragma once

#include "asm2aw/ir.hpp"
#include "driver/target.hpp"

#include <string>
#include <utility>
#include <vector>

namespace aw::driver {

struct CliOptions {
    std::vector<std::string> input_paths;
    std::string output_path;
    TargetTriple target = TargetTriple::host_default();
    bool target_explicit = false;
    std::vector<std::string> include_dirs;
    std::vector<std::pair<std::string, std::string>> defines;
    std::vector<std::string> undefines;
    asm2aw::Dialect translate_dialect = asm2aw::Dialect::Auto;
    bool force_translate = false;
    bool check_only = false;
    bool check_syntax = false;
    bool emit_asm = false;
    bool dump_ast = false;
    bool dump_hir = false;
    bool dump_mir = false;
    bool dump_cfg = false;
    bool optimize = false;
    bool emit_debug_unwind = true;
    bool suppress_warnings = false;
    bool fatal_warnings = false;
    bool print_version = false;
    bool invoked_as_as = false;
    bool encode_hex_line = false;  // single-instruction oracle mode: --encode-hex "mov rax, rdi"
    std::string encode_line;
    bool show_help = false;
};

[[nodiscard]] int run_cli(int argc, char** argv);

}  // namespace aw::driver
