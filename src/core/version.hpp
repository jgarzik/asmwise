#pragma once

#include <string_view>

#define AW_VERSION_MAJOR 0
#define AW_VERSION_MINOR 5
#define AW_VERSION_PATCH 0
#define AW_VERSION_STRING "0.5.0"

namespace aw {

inline constexpr int kVersionMajor = AW_VERSION_MAJOR;
inline constexpr int kVersionMinor = AW_VERSION_MINOR;
inline constexpr int kVersionPatch = AW_VERSION_PATCH;
inline constexpr std::string_view kVersionString = AW_VERSION_STRING;

inline constexpr const char* kAsmwiseVersionBanner =
    "asmwise " AW_VERSION_STRING " (x86_64/aarch64 native assembler; GNU/macOS as compatible)";

inline constexpr const char* kAsm2AwVersionBanner =
    "asm2aw " AW_VERSION_STRING " (asmwise multi-syntax assembly translator)";

}  // namespace aw
