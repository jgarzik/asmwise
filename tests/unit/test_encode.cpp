#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "mir/layout.hpp"
#include "tests/test_harness.hpp"

using namespace aw;

namespace {

template <typename Arch>
mir::MirInst<Arch> make_inst(std::string_view mn, std::initializer_list<mir::MirOperand<Arch>> ops) {
    mir::MirInst<Arch> i;
    i.mnemonic = mn;
    i.ops = ops;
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

AW_TEST(encode, x86_64_optimal_branch_relaxation) {
    // 1. 60 consecutive short forward `je .L{i+1}; nop` chains must all stay 2-byte rel8 (`74 01`),
    //    and an outer `jne .end` spanning >127 bytes must relax to 6-byte rel32 with exact displacement.
    using Op = mir::MirOperand<arch::X86_64>;
    using BId = mir::BlockId;
    SourceManager sm;
    DiagEngine diag;
    mir::MirModule<arch::X86_64> mod;
    mod.target = {gen::ArchKind::X86_64, "linux", gen::AbiKind::sysv64};

    mir::MirFunc<arch::X86_64> fn;
    fn.name = "relax_chain";
    // Block 0: outer jne .end (block 61)
    {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{0};
        b.label = ".entry";
        b.insts.push_back(make_inst<arch::X86_64>("jne", {Op{mir::LabelOp{".end", BId{61}}}}));
        fn.blocks.push_back(std::move(b));
    }
    // Blocks 1..60: each has `je .L{i+1}` (2 bytes) + `nop` (1 byte) = 3 bytes -> total 180 bytes.
    for (uint32_t i = 1; i <= 60; ++i) {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{i};
        b.label = mod.intern_str(".L" + std::to_string(i));
        uint32_t next_id = i + 1;
        std::string_view next_lbl = mod.intern_str(next_id == 61 ? ".end" : (".L" + std::to_string(next_id)));
        b.insts.push_back(make_inst<arch::X86_64>("je", {Op{mir::LabelOp{next_lbl, BId{next_id}}}}));
        b.insts.push_back(make_inst<arch::X86_64>("nop", {}));
        fn.blocks.push_back(std::move(b));
    }
    // Block 61: ret (1 byte)
    {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{61};
        b.label = ".end";
        b.insts.push_back(make_inst<arch::X86_64>("ret", {}));
        fn.blocks.push_back(std::move(b));
    }
    mod.functions.push_back(std::move(fn));

    auto obj = mir::layout_and_encode(mod, sm, obj::ObjectFormat::ELF64, false, diag);
    AW_REQUIRE(obj.has_value());
    // Exact optimal size: 6 (jne rel32) + 60 * (2 + 1) + 1 (ret) = 187 bytes.
    AW_CHECK_EQ(obj->text_bytes.size(), std::size_t{187});
    // Outer `jne .end`: 0F 85 <180 as little-endian i32>
    AW_CHECK_EQ(obj->text_bytes[0], uint8_t{0x0F});
    AW_CHECK_EQ(obj->text_bytes[1], uint8_t{0x85});
    AW_CHECK_EQ(obj->text_bytes[2], uint8_t{180});
    AW_CHECK_EQ(obj->text_bytes[3], uint8_t{0});
    AW_CHECK_EQ(obj->text_bytes[4], uint8_t{0});
    AW_CHECK_EQ(obj->text_bytes[5], uint8_t{0});
    // Every inner `je` stays short: 74 01 90
    for (std::size_t i = 0; i < 60; ++i) {
        std::size_t off = 6 + i * 3;
        AW_CHECK_EQ(obj->text_bytes[off], uint8_t{0x74});
        AW_CHECK_EQ(obj->text_bytes[off + 1], uint8_t{0x01});
        AW_CHECK_EQ(obj->text_bytes[off + 2], uint8_t{0x90});
    }
    AW_CHECK_EQ(obj->text_bytes[186], uint8_t{0xC3});

    // 2. Cascading relaxation: outer `jmp .done` spans 126 bytes initially (fits rel8!),
    //    containing an inner `je .far` that relaxes +4 bytes, pushing outer `jmp` to 130 bytes -> must also relax!
    mir::MirModule<arch::X86_64> mod2;
    mod2.target = {gen::ArchKind::X86_64, "linux", gen::AbiKind::sysv64};
    mir::MirFunc<arch::X86_64> fn2;
    fn2.name = "relax_cascade";
    {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{0};
        b.label = ".entry";
        b.insts.push_back(make_inst<arch::X86_64>("jmp", {Op{mir::LabelOp{".done", BId{2}}}}));
        fn2.blocks.push_back(std::move(b));
    }
    {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{1};
        b.label = ".mid";
        b.insts.push_back(make_inst<arch::X86_64>("je", {Op{mir::LabelOp{".far", BId{3}}}}));
        for (int i = 0; i < 124; ++i) b.insts.push_back(make_inst<arch::X86_64>("nop", {}));
        fn2.blocks.push_back(std::move(b));
    }
    {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{2};
        b.label = ".done";
        for (int i = 0; i < 20; ++i) b.insts.push_back(make_inst<arch::X86_64>("nop", {}));
        b.insts.push_back(make_inst<arch::X86_64>("ret", {}));
        fn2.blocks.push_back(std::move(b));
    }
    {
        mir::MirBlock<arch::X86_64> b;
        b.id = BId{3};
        b.label = ".far";
        b.insts.push_back(make_inst<arch::X86_64>("ret", {}));
        fn2.blocks.push_back(std::move(b));
    }
    mod2.functions.push_back(std::move(fn2));

    auto obj2 = mir::layout_and_encode(mod2, sm, obj::ObjectFormat::ELF64, false, diag);
    AW_REQUIRE(obj2.has_value());
    // Outer jmp (5) + inner je (6) + 124 nops + 20 nops + ret (1) + ret (1) = 157 bytes
    AW_CHECK_EQ(obj2->text_bytes.size(), std::size_t{157});
    AW_CHECK_EQ(obj2->text_bytes[0], uint8_t{0xE9});  // jmp rel32
    AW_CHECK_EQ(obj2->text_bytes[1], uint8_t{130});   // 6 + 124 = 130
    AW_CHECK_EQ(obj2->text_bytes[2], uint8_t{0});
    AW_CHECK_EQ(obj2->text_bytes[3], uint8_t{0});
    AW_CHECK_EQ(obj2->text_bytes[4], uint8_t{0});
    AW_CHECK_EQ(obj2->text_bytes[5], uint8_t{0x0F});  // je rel32
    AW_CHECK_EQ(obj2->text_bytes[6], uint8_t{0x84});
    AW_CHECK_EQ(obj2->text_bytes[7], uint8_t{145});   // 124 + 20 + 1 = 145
    AW_CHECK_EQ(obj2->text_bytes[8], uint8_t{0});
    AW_CHECK_EQ(obj2->text_bytes[9], uint8_t{0});
    AW_CHECK_EQ(obj2->text_bytes[10], uint8_t{0});

    // 3. Exact boundary tests: +127 stays rel8 (2B), +128 widens to rel32 (6B),
    //    -128 backward stays rel8 (2B), -129 backward widens to rel32 (6B).
    auto check_fwd = [&](int nops, bool expect_short) {
        mir::MirModule<arch::X86_64> m;
        m.target = {gen::ArchKind::X86_64, "linux", gen::AbiKind::sysv64};
        mir::MirFunc<arch::X86_64> f;
        f.name = "fwd";
        mir::MirBlock<arch::X86_64> b0;
        b0.id = BId{0}; b0.label = ".b0";
        b0.insts.push_back(make_inst<arch::X86_64>("je", {Op{mir::LabelOp{".b1", BId{1}}}}));
        for (int i = 0; i < nops; ++i) b0.insts.push_back(make_inst<arch::X86_64>("nop", {}));
        mir::MirBlock<arch::X86_64> b1;
        b1.id = BId{1}; b1.label = ".b1";
        b1.insts.push_back(make_inst<arch::X86_64>("ret", {}));
        f.blocks.push_back(std::move(b0));
        f.blocks.push_back(std::move(b1));
        m.functions.push_back(std::move(f));
        auto o = mir::layout_and_encode(m, sm, obj::ObjectFormat::ELF64, false, diag);
        AW_REQUIRE(o.has_value());
        AW_CHECK_EQ(o->text_bytes[0], expect_short ? uint8_t{0x74} : uint8_t{0x0F});
        AW_CHECK_EQ(o->text_bytes.size(), static_cast<std::size_t>((expect_short ? 2 : 6) + nops + 1));
    };
    check_fwd(127, true);
    check_fwd(128, false);

    auto check_bwd = [&](int nops, bool expect_short) {
        // Backward jump from end of nops back to offset 0: disp = -(nops + 2) for rel8.
        // nops == 126 => disp == -128 (fits rel8); nops == 127 => disp == -129 (must widen to rel32).
        mir::MirModule<arch::X86_64> m;
        m.target = {gen::ArchKind::X86_64, "linux", gen::AbiKind::sysv64};
        mir::MirFunc<arch::X86_64> f;
        f.name = "bwd";
        mir::MirBlock<arch::X86_64> b0;
        b0.id = BId{0}; b0.label = ".top";
        for (int i = 0; i < nops; ++i) b0.insts.push_back(make_inst<arch::X86_64>("nop", {}));
        b0.insts.push_back(make_inst<arch::X86_64>("jne", {Op{mir::LabelOp{".top", BId{0}}}}));
        b0.insts.push_back(make_inst<arch::X86_64>("ret", {}));
        f.blocks.push_back(std::move(b0));
        m.functions.push_back(std::move(f));
        auto o = mir::layout_and_encode(m, sm, obj::ObjectFormat::ELF64, false, diag);
        AW_REQUIRE(o.has_value());
        AW_CHECK_EQ(o->text_bytes[static_cast<std::size_t>(nops)],
                    expect_short ? uint8_t{0x75} : uint8_t{0x0F});
        AW_CHECK_EQ(o->text_bytes.size(), static_cast<std::size_t>(nops + (expect_short ? 2 : 6) + 1));
    };
    check_bwd(126, true);
    check_bwd(127, false);
}

// InstEffects consumed by the stack verifier: explicit memory writes, SP writeback on
// pre/post-indexed AArch64 loads/stores, and SP adjustments by a register amount.
AW_TEST(encode, effects_mem_write_and_stack_pointer_updates) {
    using X = arch::X86_64;
    using A = arch::AArch64;
    namespace xr = gen::x86_64;
    namespace ar = gen::aarch64;

    mir::MemOp<X> xm;
    xm.base = xr::Reg::RSP;
    auto st = arch::x86_64::compute_effects(
        make_inst<X>("mov", {xm, mir::PhysRegOp<X>{xr::Reg::RBX}}));
    AW_CHECK(st.mem_write);
    auto ld = arch::x86_64::compute_effects(
        make_inst<X>("mov", {mir::PhysRegOp<X>{xr::Reg::RBX}, xm}));
    AW_CHECK(!ld.mem_write);
    auto lea = arch::x86_64::compute_effects(
        make_inst<X>("lea", {mir::PhysRegOp<X>{xr::Reg::RAX}, xm}));
    AW_CHECK(!lea.mem_write);

    mir::MemOp<A> pre;
    pre.base = ar::Reg::SP;
    pre.disp = -16;
    pre.pre_index = true;
    auto stp = arch::aarch64::compute_effects(make_inst<A>(
        "stp", {mir::PhysRegOp<A>{ar::Reg::X19}, mir::PhysRegOp<A>{ar::Reg::X20}, pre}));
    AW_CHECK(stp.mem_write);
    AW_CHECK_EQ(stp.stack_delta, -16);
    auto str = arch::aarch64::compute_effects(
        make_inst<A>("str", {mir::PhysRegOp<A>{ar::Reg::X19}, pre}));
    AW_CHECK(str.mem_write);
    AW_CHECK_EQ(str.stack_delta, -16);

    mir::MemOp<A> post;
    post.base = ar::Reg::SP;
    post.disp = 16;
    post.post_index = true;
    auto ldr = arch::aarch64::compute_effects(
        make_inst<A>("ldr", {mir::PhysRegOp<A>{ar::Reg::X19}, post}));
    AW_CHECK(!ldr.mem_write);
    AW_CHECK_EQ(ldr.stack_delta, 16);

    auto sub_imm = arch::aarch64::compute_effects(make_inst<A>(
        "sub", {mir::PhysRegOp<A>{ar::Reg::SP}, mir::PhysRegOp<A>{ar::Reg::SP}, mir::ImmOp{32, {}}}));
    AW_CHECK_EQ(sub_imm.stack_delta, -32);
    AW_CHECK(!sub_imm.stack_dynamic);
    auto sub_reg = arch::aarch64::compute_effects(make_inst<A>(
        "sub", {mir::PhysRegOp<A>{ar::Reg::SP}, mir::PhysRegOp<A>{ar::Reg::SP},
                mir::PhysRegOp<A>{ar::Reg::X1}}));
    AW_CHECK(sub_reg.stack_dynamic);
}
