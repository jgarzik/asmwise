#pragma once

#include "driver/target.hpp"

#include <string>
#include <vector>

namespace aw::driver {

struct CliOptions {
    std::string input_path;
    std::string output_path;
    TargetTriple target = TargetTriple::host_default();
    std::vector<std::string> include_dirs;
    bool check_only = false;
    bool check_syntax = false;
    bool emit_asm = false;
    bool dump_ast = false;
    bool dump_hir = false;
    bool dump_mir = false;
    bool dump_cfg = false;
    bool optimize = false;
    bool emit_debug_unwind = true;
    bool encode_hex_line = false;  // single-instruction oracle mode: --encode-hex "mov rax, rdi"
    std::string encode_line;
    bool show_help = false;
};

[[nodiscard]] int run_cli(int argc, char** argv);

}  // namespace aw::driver
