#pragma once

#include "abi_tables.hpp"
#include "obj/object.hpp"
#include "sema/hir.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace aw::driver {

struct TargetTriple {
    gen::ArchKind arch = gen::ArchKind::X86_64;
    std::string os = "linux";
    obj::ObjectFormat format = obj::ObjectFormat::ELF64;
    gen::AbiKind default_abi = gen::AbiKind::sysv64;

    [[nodiscard]] sema::TargetEnv to_sema_env() const {
        return sema::TargetEnv{arch, os, default_abi};
    }

    [[nodiscard]] static TargetTriple host_default() {
#if defined(__APPLE__)
    #if defined(__aarch64__) || defined(__arm64__)
        return {gen::ArchKind::AArch64, "macos", obj::ObjectFormat::MachO64, gen::AbiKind::apple_arm64};
    #else
        return {gen::ArchKind::X86_64, "macos", obj::ObjectFormat::MachO64, gen::AbiKind::sysv64};
    #endif
#elif defined(_WIN32)
    #if defined(__aarch64__) || defined(_M_ARM64)
        return {gen::ArchKind::AArch64, "windows", obj::ObjectFormat::COFF64, gen::AbiKind::win_arm64};
    #else
        return {gen::ArchKind::X86_64, "windows", obj::ObjectFormat::COFF64, gen::AbiKind::win64};
    #endif
#else
    #if defined(__aarch64__)
        return {gen::ArchKind::AArch64, "linux", obj::ObjectFormat::ELF64, gen::AbiKind::aapcs64};
    #else
        return {gen::ArchKind::X86_64, "linux", obj::ObjectFormat::ELF64, gen::AbiKind::sysv64};
    #endif
#endif
    }

    [[nodiscard]] static std::optional<TargetTriple> parse(std::string_view s) {
        if (s == "x86_64-linux-elf" || s == "x86_64-linux") {
            return TargetTriple{gen::ArchKind::X86_64, "linux", obj::ObjectFormat::ELF64, gen::AbiKind::sysv64};
        }
        if (s == "aarch64-linux-elf" || s == "aarch64-linux") {
            return TargetTriple{gen::ArchKind::AArch64, "linux", obj::ObjectFormat::ELF64, gen::AbiKind::aapcs64};
        }
        if (s == "x86_64-macos-macho" || s == "x86_64-macos") {
            return TargetTriple{gen::ArchKind::X86_64, "macos", obj::ObjectFormat::MachO64, gen::AbiKind::sysv64};
        }
        if (s == "aarch64-macos-macho" || s == "aarch64-macos" ||
            s == "arm64-macos" || s == "arm64-macos-macho") {
            return TargetTriple{gen::ArchKind::AArch64, "macos", obj::ObjectFormat::MachO64, gen::AbiKind::apple_arm64};
        }
        if (s == "x86_64-windows-coff" || s == "x86_64-windows") {
            return TargetTriple{gen::ArchKind::X86_64, "windows", obj::ObjectFormat::COFF64, gen::AbiKind::win64};
        }
        if (s == "aarch64-windows-coff" || s == "aarch64-windows" ||
            s == "arm64-windows" || s == "arm64-windows-coff") {
            return TargetTriple{gen::ArchKind::AArch64, "windows", obj::ObjectFormat::COFF64, gen::AbiKind::win_arm64};
        }
        return std::nullopt;
    }
};

}  // namespace aw::driver
