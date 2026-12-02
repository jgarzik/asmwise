#include "abi_tables.hpp"
#include "arch/aarch64/arch.hpp"
#include "arch/x86_64/arch.hpp"
#include "diag_table.hpp"
#include "tests/test_harness.hpp"

using namespace aw;
using namespace aw::arch;

AW_TEST(tables, x86_64_registers_and_subreg_masks) {
    constexpr auto rax = X86_64::parse_reg("rax");
    constexpr auto eax = X86_64::parse_reg("eax");
    constexpr auto al = X86_64::parse_reg("al");
    constexpr auto ah = X86_64::parse_reg("ah");
    constexpr auto rbx = X86_64::parse_reg("rbx");
    static_assert(rax.has_value() && eax.has_value() && al.has_value() && ah.has_value());
    static_assert(X86_64::reg_unit_mask(*rax).intersects(X86_64::reg_unit_mask(*eax)));
    static_assert(X86_64::reg_unit_mask(*rax).intersects(X86_64::reg_unit_mask(*ah)));
    static_assert(!X86_64::reg_unit_mask(*al).intersects(X86_64::reg_unit_mask(*ah)));
    static_assert(!X86_64::reg_unit_mask(*rax).intersects(X86_64::reg_unit_mask(*rbx)));
    static_assert(X86_64::reg_write_mask(*eax) == X86_64::reg_unit_mask(*rax));
    static_assert(X86_64::subreg(*rax, 32) == *eax);
    static_assert(X86_64::subreg(*rax, 8) == *al);

    AW_CHECK(rax.has_value());
    AW_CHECK_EQ(X86_64::reg_info(*rax).dwarf_reg, 0);
    AW_CHECK_EQ(X86_64::reg_info(*X86_64::parse_reg("rsp")).dwarf_reg, 7);
}

AW_TEST(tables, aarch64_registers_and_aliases) {
    constexpr auto x0 = AArch64::parse_reg("x0");
    constexpr auto w0 = AArch64::parse_reg("w0");
    constexpr auto fp = AArch64::parse_reg("fp");
    constexpr auto lr = AArch64::parse_reg("lr");
    constexpr auto xzr = AArch64::parse_reg("xzr");
    static_assert(x0.has_value() && w0.has_value());
    static_assert(fp == AArch64::parse_reg("x29"));
    static_assert(lr == AArch64::parse_reg("x30"));
    static_assert(AArch64::reg_write_mask(*w0) == AArch64::reg_unit_mask(*x0));
    static_assert(AArch64::reg_unit_mask(*xzr).none());
    static_assert(AArch64::subreg(*x0, 32) == *w0);

    AW_CHECK(x0.has_value());
    AW_CHECK_EQ(AArch64::reg_info(*lr).hw_id, 30);
}

AW_TEST(tables, abi_descriptors) {
    constexpr auto sysv = gen::parse_abi("sysv64");
    constexpr auto win64 = gen::parse_abi("win64");
    constexpr auto aapcs = gen::parse_abi("aapcs64");
    constexpr auto apple = gen::parse_abi("apple_arm64");
    constexpr auto winarm = gen::parse_abi("win_arm64");
    static_assert(sysv.has_value() && win64.has_value() && aapcs.has_value() &&
                  apple.has_value() && winarm.has_value());

    constexpr const auto& s = gen::abi_desc(*sysv);
    constexpr const auto& w = gen::abi_desc(*win64);
    constexpr const auto& ap = gen::abi_desc(*apple);
    static_assert(s.int_arg_count == 6 && s.red_zone == 128 && s.shadow_space == 0);
    static_assert(w.int_arg_count == 4 && w.red_zone == 0 && w.shadow_space == 32);
    static_assert(ap.int_arg_count == 8 && ap.red_zone == 128 && ap.reserved_count == 4);

    AW_CHECK_EQ(s.stack_align, 16);
    AW_CHECK_EQ(w.stack_align, 16);
    AW_CHECK_EQ(ap.stack_align, 16);
}

AW_TEST(tables, isa_lookup_and_semantics) {
    constexpr auto movs = X86_64::lookup_mnemonic("mov");
    constexpr auto incs = X86_64::lookup_mnemonic("inc");
    constexpr auto syscalls = X86_64::lookup_mnemonic("syscall");
    static_assert(!movs.empty());
    static_assert(!incs.empty());
    static_assert((incs[0].flags_write & gen::x86_64::FLAG_CF) == 0);
    static_assert((incs[0].flags_write & gen::x86_64::FLAG_ZF) != 0);
    static_assert(syscalls.size() == 1 && syscalls[0].imp_clobber_count == 2);
    static_assert(X86_64::is_pseudo_op("zero"));
    static_assert(X86_64::is_pseudo_op("atomic.add"));

    constexpr auto arm_adds = AArch64::lookup_mnemonic("adds");
    constexpr auto arm_bl = AArch64::lookup_mnemonic("bl");
    static_assert(!arm_adds.empty());
    static_assert((arm_adds[0].flags_write & gen::aarch64::FLAG_Z) != 0);
    static_assert(arm_bl.size() == 1 && arm_bl[0].flow == gen::FlowKind::Call);
    static_assert(AArch64::is_pseudo_op("br.zero"));

    AW_CHECK(movs.size() >= 10);
    AW_CHECK(gen::kDiagTable.size() >= 40);
    AW_CHECK_EQ(gen::diag_id(gen::DiagCode::E0401), std::string_view{"E0401"});
}
