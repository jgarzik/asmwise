#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/encode.hpp"
#include "mir/layout.hpp"
#include "obj/llvm_writer.hpp"
#include "tests/test_harness.hpp"

#include <cstring>
#include <string_view>

using namespace aw;

namespace {

bool contains_bytes(std::span<const uint8_t> hay, std::string_view needle) {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        if (std::memcmp(hay.data() + i, needle.data(), needle.size()) == 0) return true;
    }
    return false;
}

mir::MirModule<arch::X86_64> make_sample_x86_mir(FileId fid) {
    using Reg = gen::x86_64::Reg;
    using Op = mir::MirOperand<arch::X86_64>;
    mir::MirModule<arch::X86_64> mod;
    mir::MirFunc<arch::X86_64> fn;
    fn.name = "add_nums";
    fn.is_pub = true;
    fn.frame = fe::FrameMode::Auto;
    fn.frame_size = 16;

    auto b0 = fn.add_block("entry");
    auto& blk = fn.blocks[b0.raw];

    // push rbp; mov rbp, rsp; mov rax, rdi; add rax, rsi; pop rbp; ret
    mir::MirInst<arch::X86_64> p0;
    p0.mnemonic = "push";
    p0.ops = {Op{mir::PhysRegOp<arch::X86_64>{Reg::RBP}}};
    p0.span = SourceSpan{fid, 0, 8};
    p0.cfi = mir::CfiOp{mir::CfiKind::DefCfaOffset, 0, 0, 16};
    blk.insts.push_back(std::move(p0));

    mir::MirInst<arch::X86_64> p1;
    p1.mnemonic = "mov";
    p1.ops = {Op{mir::PhysRegOp<arch::X86_64>{Reg::RBP}}, Op{mir::PhysRegOp<arch::X86_64>{Reg::RSP}}};
    p1.span = SourceSpan{fid, 0, 12};
    p1.cfi = mir::CfiOp{mir::CfiKind::DefCfaRegister, 6, 5, 0};
    blk.insts.push_back(std::move(p1));

    mir::MirInst<arch::X86_64> i0;
    i0.mnemonic = "mov";
    i0.ops = {Op{mir::PhysRegOp<arch::X86_64>{Reg::RAX}}, Op{mir::PhysRegOp<arch::X86_64>{Reg::RDI}}};
    i0.span = SourceSpan{fid, 0, 12};
    i0.cfi = mir::CfiOp{mir::CfiKind::EndProlog, 0, 0, 0};
    blk.insts.push_back(std::move(i0));

    mir::MirInst<arch::X86_64> i1;
    i1.mnemonic = "add";
    i1.ops = {Op{mir::PhysRegOp<arch::X86_64>{Reg::RAX}}, Op{mir::PhysRegOp<arch::X86_64>{Reg::RSI}}};
    i1.span = SourceSpan{fid, 13, 12};
    blk.insts.push_back(std::move(i1));

    mir::MirInst<arch::X86_64> ep;
    ep.mnemonic = "pop";
    ep.ops = {Op{mir::PhysRegOp<arch::X86_64>{Reg::RBP}}};
    ep.span = SourceSpan{fid, 26, 3};
    blk.insts.push_back(std::move(ep));

    mir::MirInst<arch::X86_64> i2;
    i2.mnemonic = "ret";
    i2.span = SourceSpan{fid, 26, 3};
    blk.insts.push_back(std::move(i2));

    mod.functions.push_back(std::move(fn));
    return mod;
}

mir::MirModule<arch::AArch64> make_sample_arm64_mir(FileId fid) {
    using Reg = gen::aarch64::Reg;
    using Op = mir::MirOperand<arch::AArch64>;
    mir::MirModule<arch::AArch64> mod;
    mir::MirFunc<arch::AArch64> fn;
    fn.name = "add_nums";
    fn.is_pub = true;

    auto b0 = fn.add_block("entry");
    auto& blk = fn.blocks[b0.raw];

    mir::MirInst<arch::AArch64> p0;
    p0.mnemonic = "sub";
    p0.ops = {Op{mir::PhysRegOp<arch::AArch64>{Reg::SP}},
              Op{mir::PhysRegOp<arch::AArch64>{Reg::SP}},
              Op{mir::ImmOp{16, {}}}};
    p0.span = SourceSpan{fid, 0, 14};
    p0.cfi = mir::CfiOp{mir::CfiKind::AllocStack, 0, 0, 16, true};
    blk.insts.push_back(std::move(p0));

    mir::MirInst<arch::AArch64> i0;
    i0.mnemonic = "add";
    i0.ops = {Op{mir::PhysRegOp<arch::AArch64>{Reg::X0}},
              Op{mir::PhysRegOp<arch::AArch64>{Reg::X0}},
              Op{mir::PhysRegOp<arch::AArch64>{Reg::X1}}};
    i0.span = SourceSpan{fid, 0, 14};
    blk.insts.push_back(std::move(i0));

    mir::MirInst<arch::AArch64> ep;
    ep.mnemonic = "add";
    ep.ops = {Op{mir::PhysRegOp<arch::AArch64>{Reg::SP}},
              Op{mir::PhysRegOp<arch::AArch64>{Reg::SP}},
              Op{mir::ImmOp{16, {}}}};
    ep.span = SourceSpan{fid, 15, 3};
    blk.insts.push_back(std::move(ep));

    mir::MirInst<arch::AArch64> i1;
    i1.mnemonic = "ret";
    i1.span = SourceSpan{fid, 15, 3};
    blk.insts.push_back(std::move(i1));

    mod.functions.push_back(std::move(fn));
    return mod;
}

}  // namespace

AW_TEST(object, emit_x86_64_elf64_macho64_coff64_with_debug_and_unwind) {
    SourceManager sm;
    FileId fid = sm.add_file("add.aw", "mov rax, rdi\nadd rax, rsi\nret\n");
    auto mir_mod = make_sample_x86_mir(fid);
    DiagEngine diag;

    // 1. ELF64
    {
        auto obj = mir::layout_and_encode(mir_mod, sm, obj::ObjectFormat::ELF64, true, diag);
        AW_REQUIRE(obj.has_value());
        auto bytes = obj::emit_object_bytes(*obj, diag);
        AW_REQUIRE(bytes.has_value());
        AW_REQUIRE(bytes->size() > 64);
        AW_CHECK_EQ((*bytes)[0], 0x7F);
        AW_CHECK_EQ((*bytes)[1], 'E');
        AW_CHECK_EQ((*bytes)[2], 'L');
        AW_CHECK_EQ((*bytes)[3], 'F');
        AW_CHECK(contains_bytes(*bytes, ".eh_frame"));
        AW_CHECK(contains_bytes(*bytes, ".debug_info"));
        AW_CHECK(contains_bytes(*bytes, ".debug_line"));
        AW_CHECK(contains_bytes(*bytes, "add_nums"));
    }

    // 2. Mach-O64
    {
        auto obj = mir::layout_and_encode(mir_mod, sm, obj::ObjectFormat::MachO64, true, diag);
        AW_REQUIRE(obj.has_value());
        auto bytes = obj::emit_object_bytes(*obj, diag);
        AW_REQUIRE(bytes.has_value());
        AW_REQUIRE(bytes->size() > 64);
        // MH_MAGIC_64 = 0xFEEDFACF (LE: CF FA ED FE)
        AW_CHECK_EQ((*bytes)[0], 0xCF);
        AW_CHECK_EQ((*bytes)[1], 0xFA);
        AW_CHECK_EQ((*bytes)[2], 0xED);
        AW_CHECK_EQ((*bytes)[3], 0xFE);
        AW_CHECK(contains_bytes(*bytes, "__compact_unwind"));
        AW_CHECK(contains_bytes(*bytes, "__debug_info"));
        AW_CHECK(contains_bytes(*bytes, "_add_nums"));
    }

    // 3. PE/COFF64 (Windows x64 with SEH .pdata/.xdata + DWARF)
    {
        auto obj = mir::layout_and_encode(mir_mod, sm, obj::ObjectFormat::COFF64, true, diag);
        AW_REQUIRE(obj.has_value());
        auto bytes = obj::emit_object_bytes(*obj, diag);
        AW_REQUIRE(bytes.has_value());
        AW_REQUIRE(bytes->size() > 64);
        // IMAGE_FILE_MACHINE_AMD64 = 0x8664 (LE: 64 86)
        AW_CHECK_EQ((*bytes)[0], 0x64);
        AW_CHECK_EQ((*bytes)[1], 0x86);
        AW_CHECK(contains_bytes(*bytes, ".pdata"));
        AW_CHECK(contains_bytes(*bytes, ".xdata"));
        AW_CHECK(contains_bytes(*bytes, ".debug_info"));
        AW_CHECK(contains_bytes(*bytes, "add_nums"));
    }
}

AW_TEST(object, emit_aarch64_elf64_macho64_coff64_with_debug_and_unwind) {
    SourceManager sm;
    FileId fid = sm.add_file("add_arm.aw", "add x0, x0, x1\nret\n");
    auto mir_mod = make_sample_arm64_mir(fid);
    DiagEngine diag;

    // 1. AArch64 ELF64
    {
        auto obj = mir::layout_and_encode(mir_mod, sm, obj::ObjectFormat::ELF64, true, diag);
        AW_REQUIRE(obj.has_value());
        auto bytes = obj::emit_object_bytes(*obj, diag);
        AW_REQUIRE(bytes.has_value());
        AW_CHECK_EQ((*bytes)[0], 0x7F);
        AW_CHECK_EQ((*bytes)[1], 'E');
        AW_CHECK(contains_bytes(*bytes, ".eh_frame"));
        AW_CHECK(contains_bytes(*bytes, ".debug_info"));
        AW_CHECK(contains_bytes(*bytes, "$x"));
    }

    // 2. AArch64 Mach-O64 (Apple Silicon)
    {
        auto obj = mir::layout_and_encode(mir_mod, sm, obj::ObjectFormat::MachO64, true, diag);
        AW_REQUIRE(obj.has_value());
        auto bytes = obj::emit_object_bytes(*obj, diag);
        AW_REQUIRE(bytes.has_value());
        AW_CHECK_EQ((*bytes)[0], 0xCF);
        AW_CHECK_EQ((*bytes)[1], 0xFA);
        AW_CHECK(contains_bytes(*bytes, "__compact_unwind"));
        AW_CHECK(contains_bytes(*bytes, "_add_nums"));
    }

    // 3. AArch64 PE/COFF64 (Windows ARM64)
    {
        auto obj = mir::layout_and_encode(mir_mod, sm, obj::ObjectFormat::COFF64, true, diag);
        AW_REQUIRE(obj.has_value());
        auto bytes = obj::emit_object_bytes(*obj, diag);
        AW_REQUIRE(bytes.has_value());
        // IMAGE_FILE_MACHINE_ARM64 = 0xAA64 (LE: 64 AA)
        AW_CHECK_EQ((*bytes)[0], 0x64);
        AW_CHECK_EQ((*bytes)[1], 0xAA);
        AW_CHECK(contains_bytes(*bytes, ".pdata"));
        AW_CHECK(contains_bytes(*bytes, ".xdata"));
    }
}
