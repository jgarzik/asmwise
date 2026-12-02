#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

namespace {

template <typename Arch>
mir::MirInst<Arch> make_inst(std::string mn, std::vector<mir::MirOperand<Arch>> ops) {
    mir::MirInst<Arch> i;
    i.mnemonic = std::move(mn);
    i.ops = std::move(ops);
    return i;
}

std::string to_hex(std::span<const uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s;
    for (uint8_t b : bytes) {
        s.push_back(kHex[b >> 4]);
        s.push_back(kHex[b & 0xF]);
    }
    return s;
}

}  // namespace

AW_TEST(encode, x86_64_core_encodings) {
    using Reg = gen::x86_64::Reg;
    using Op = mir::MirOperand<arch::X86_64>;
    DiagEngine diag;

    // mov rax, rdi -> 48 89 f8
    {
        auto inst = make_inst<arch::X86_64>("mov", {Op{mir::PhysRegOp<arch::X86_64>{Reg::RAX}},
                                                    Op{mir::PhysRegOp<arch::X86_64>{Reg::RDI}}});
        auto enc = arch::x86_64::encode_inst(inst, diag);
        AW_REQUIRE(enc.has_value());
        AW_CHECK_EQ(to_hex(enc->bytes), std::string{"4889f8"});
    }
    // xor eax, eax -> 31 c0
    {
        auto inst = make_inst<arch::X86_64>("xor", {Op{mir::PhysRegOp<arch::X86_64>{Reg::EAX}},
                                                    Op{mir::PhysRegOp<arch::X86_64>{Reg::EAX}}});
        auto enc = arch::x86_64::encode_inst(inst, diag);
        AW_REQUIRE(enc.has_value());
        AW_CHECK_EQ(to_hex(enc->bytes), std::string{"31c0"});
    }
    // sub rsp, 32 -> 48 83 ec 20
    {
        auto inst = make_inst<arch::X86_64>("sub", {Op{mir::PhysRegOp<arch::X86_64>{Reg::RSP}},
                                                    Op{mir::ImmOp{32, {}}}});
        auto enc = arch::x86_64::encode_inst(inst, diag);
        AW_REQUIRE(enc.has_value());
        AW_CHECK_EQ(to_hex(enc->bytes), std::string{"4883ec20"});
    }
    // mov [rbp - 8], rdi -> 48 89 7d f8
    {
        mir::MemOp<arch::X86_64> m;
        m.base = Reg::RBP;
        m.disp = -8;
        m.width_bytes = 8;
        auto inst = make_inst<arch::X86_64>("mov", {Op{m}, Op{mir::PhysRegOp<arch::X86_64>{Reg::RDI}}});
        auto enc = arch::x86_64::encode_inst(inst, diag);
        AW_REQUIRE(enc.has_value());
        AW_CHECK_EQ(to_hex(enc->bytes), std::string{"48897df8"});
    }
    // lea rax, [rdi + rsi*8 + 16] -> 48 8d 44 f7 10
    {
        mir::MemOp<arch::X86_64> m;
        m.base = Reg::RDI;
        m.index = Reg::RSI;
        m.scale = 8;
        m.disp = 16;
        auto inst = make_inst<arch::X86_64>("lea", {Op{mir::PhysRegOp<arch::X86_64>{Reg::RAX}}, Op{m}});
        auto enc = arch::x86_64::encode_inst(inst, diag);
        AW_REQUIRE(enc.has_value());
        AW_CHECK_EQ(to_hex(enc->bytes), std::string{"488d44f710"});
    }
    // push r12 -> 41 54; ret -> c3; syscall -> 0f 05
    {
        auto p = arch::x86_64::encode_inst(
            make_inst<arch::X86_64>("push", {Op{mir::PhysRegOp<arch::X86_64>{Reg::R12}}}), diag);
        auto r = arch::x86_64::encode_inst(make_inst<arch::X86_64>("ret", {}), diag);
        auto s = arch::x86_64::encode_inst(make_inst<arch::X86_64>("syscall", {}), diag);
        AW_REQUIRE(p && r && s);
        AW_CHECK_EQ(to_hex(p->bytes), std::string{"4154"});
        AW_CHECK_EQ(to_hex(r->bytes), std::string{"c3"});
        AW_CHECK_EQ(to_hex(s->bytes), std::string{"0f05"});
    }
    // addsd xmm0, xmm1 -> f2 0f 58 c1
    {
        auto fp = arch::x86_64::encode_inst(
            make_inst<arch::X86_64>("addsd", {Op{mir::PhysRegOp<arch::X86_64>{Reg::XMM0}},
                                              Op{mir::PhysRegOp<arch::X86_64>{Reg::XMM1}}}),
            diag);
        AW_REQUIRE(fp.has_value());
        AW_CHECK_EQ(to_hex(fp->bytes), std::string{"f20f58c1"});
    }
    // lock_add [rdi], rax -> f0 48 01 07
    {
        mir::MemOp<arch::X86_64> m;
        m.base = Reg::RDI;
        auto lk = arch::x86_64::encode_inst(
            make_inst<arch::X86_64>("lock_add", {Op{m}, Op{mir::PhysRegOp<arch::X86_64>{Reg::RAX}}}),
            diag);
        AW_REQUIRE(lk.has_value());
        AW_CHECK_EQ(to_hex(lk->bytes), std::string{"f0480107"});
    }
}

AW_TEST(encode, aarch64_core_encodings) {
    using Reg = gen::aarch64::Reg;
    using Op = mir::MirOperand<arch::AArch64>;
    DiagEngine diag;

    // add x0, x1, x2 -> 20 00 02 8b
    {
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("add", {Op{mir::PhysRegOp<arch::AArch64>{Reg::X0}},
                                             Op{mir::PhysRegOp<arch::AArch64>{Reg::X1}},
                                             Op{mir::PhysRegOp<arch::AArch64>{Reg::X2}}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"2000028b"});
    }
    // sub sp, sp, #32 -> ff 83 00 d1
    {
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("sub", {Op{mir::PhysRegOp<arch::AArch64>{Reg::SP}},
                                             Op{mir::PhysRegOp<arch::AArch64>{Reg::SP}},
                                             Op{mir::ImmOp{32, {}}}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"ff8300d1"});
    }
    // stp x29, x30, [sp, #-16]! -> fd 7b bf a9
    {
        mir::MemOp<arch::AArch64> m;
        m.base = Reg::SP;
        m.disp = -16;
        m.pre_index = true;
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("stp", {Op{mir::PhysRegOp<arch::AArch64>{Reg::X29}},
                                             Op{mir::PhysRegOp<arch::AArch64>{Reg::X30}},
                                             Op{m}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"fd7bbfa9"});
    }
    // ldp x29, x30, [sp], #16 -> fd 7b c1 a8
    {
        mir::MemOp<arch::AArch64> m;
        m.base = Reg::SP;
        m.disp = 16;
        m.post_index = true;
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("ldp", {Op{mir::PhysRegOp<arch::AArch64>{Reg::X29}},
                                             Op{mir::PhysRegOp<arch::AArch64>{Reg::X30}},
                                             Op{m}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"fd7bc1a8"});
    }
    // ret -> c0 03 5f d6; nop -> 1f 20 03 d5
    {
        auto r = arch::aarch64::encode_inst(make_inst<arch::AArch64>("ret", {}), diag);
        auto n = arch::aarch64::encode_inst(make_inst<arch::AArch64>("nop", {}), diag);
        AW_REQUIRE(r && n);
        AW_CHECK_EQ(to_hex(r->bytes), std::string{"c0035fd6"});
        AW_CHECK_EQ(to_hex(n->bytes), std::string{"1f2003d5"});
    }
    // ldr x0, [x1, #16] -> 20 08 40 f9
    {
        mir::MemOp<arch::AArch64> m;
        m.base = Reg::X1;
        m.disp = 16;
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("ldr", {Op{mir::PhysRegOp<arch::AArch64>{Reg::X0}}, Op{m}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"200840f9"});
    }
    // fadd d0, d1, d2 -> 20 28 62 1e
    {
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("fadd", {Op{mir::PhysRegOp<arch::AArch64>{Reg::D0}},
                                              Op{mir::PhysRegOp<arch::AArch64>{Reg::D1}},
                                              Op{mir::PhysRegOp<arch::AArch64>{Reg::D2}}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"2028621e"});
    }
    // ldar x0, [x1] -> 20 fc df c8
    {
        mir::MemOp<arch::AArch64> m;
        m.base = Reg::X1;
        auto e = arch::aarch64::encode_inst(
            make_inst<arch::AArch64>("ldar", {Op{mir::PhysRegOp<arch::AArch64>{Reg::X0}}, Op{m}}),
            diag);
        AW_REQUIRE(e.has_value());
        AW_CHECK_EQ(to_hex(e->bytes), std::string{"20fcdfc8"});
    }
}
