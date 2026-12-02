#include "arch/aarch64/arch.hpp"
#include "arch/aarch64/encode.hpp"
#include "arch/x86_64/arch.hpp"
#include "arch/x86_64/encode.hpp"
#include "core/source.hpp"
#include "frontend/loader.hpp"
#include "mir/cfg.hpp"
#include "mir/layout.hpp"
#include "mir/lower.hpp"
#include "mir/opt_passes.hpp"
#include "mir/regalloc.hpp"
#include "mir/verify_liveness.hpp"
#include "mir/verify_locks.hpp"
#include "mir/verify_ownership.hpp"
#include "mir/verify_refine.hpp"
#include "mir/verify_stack.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

#include <string>

using namespace aw;

namespace {

template <arch::TargetArch Arch>
struct CompileRes {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    sema::HirModule hir;
    mir::MirModule<Arch> mod;
    bool ok = false;
};

template <arch::TargetArch Arch>
CompileRes<Arch> compile_src(const std::string& src) {
    CompileRes<Arch> r;
    fe::ModuleLoader loader(r.sm, r.ast, r.diag);
    auto idx = loader.load_memory("reg.aw", src);
    if (!idx.has_value() || r.diag.has_errors()) return r;

    sema::TargetEnv env;
    env.arch = Arch::kKind;
    env.os = "linux";
    env.default_abi = std::is_same_v<Arch, arch::X86_64> ? gen::AbiKind::sysv64
                                                         : gen::AbiKind::aapcs64;
    sema::Resolver res(r.ast, r.interner, r.diag, env);
    r.hir = res.resolve(loader, *idx);
    if (r.diag.has_errors()) return r;

    auto m = mir::lower_hir_to_mir<Arch>(r.ast, r.hir, r.diag);
    if (!m.has_value() || r.diag.has_errors()) return r;
    r.mod = std::move(*m);
    r.ok = true;
    return r;
}

bool has_code(const DiagEngine& d, std::string_view code) {
    for (const auto& m : d.all()) {
        if (m.code == code) return true;
    }
    return false;
}

}  // namespace

AW_TEST(regressions, source_manager_pointer_stability) {
    SourceManager sm;
    FileId f0 = sm.add_file("a.aw", "short");
    std::string_view v0 = sm.file(f0).content();
    for (int i = 0; i < 128; ++i) {
        (void)sm.add_file("f" + std::to_string(i) + ".aw", "tiny" + std::to_string(i));
    }
    // With std::deque backing, v0 remains valid and unchanged across 128 additions (checked by ASan).
    AW_CHECK_EQ(v0, "short");
}

AW_TEST(regressions, x86_mov_sym_and_encoding_validation) {
    DiagEngine diag;

    // 1. `mov rax, ext_sym` must emit 10-byte movabs with Abs64 relocation (never match imm32s!).
    mir::MirInst<arch::X86_64> mv;
    mv.mnemonic = "mov";
    mv.ops = {mir::PhysRegOp<arch::X86_64>{gen::x86_64::Reg::RAX}, mir::ImmOp{0, "ext_sym"}};
    auto enc = arch::x86_64::encode_inst(mv, diag);
    AW_CHECK(enc.has_value());
    AW_CHECK_EQ(enc->bytes.size(), 10u);
    AW_CHECK_EQ(enc->relocs.size(), 1u);
    AW_CHECK(enc->relocs[0].kind == arch::x86_64::RelocKind::Abs64);
    AW_CHECK_EQ(enc->relocs[0].symbol, "ext_sym");

    // 2. Reject high-byte register `ah` with REX-requiring register `sil` (`E0700`).
    DiagEngine d2;
    mir::MirInst<arch::X86_64> bad_hi;
    bad_hi.mnemonic = "mov";
    bad_hi.ops = {mir::PhysRegOp<arch::X86_64>{gen::x86_64::Reg::AH},
                  mir::PhysRegOp<arch::X86_64>{gen::x86_64::Reg::SIL}};
    auto r2 = arch::x86_64::encode_inst(bad_hi, d2);
    AW_CHECK(!r2.has_value());
    AW_CHECK(has_code(d2, "E0700"));

    // 3. Reject `rsp` as SIB index register (`E0700`).
    DiagEngine d3;
    mir::MemOp<arch::X86_64> bad_sib;
    bad_sib.base = gen::x86_64::Reg::RDI;
    bad_sib.index = gen::x86_64::Reg::RSP;
    bad_sib.scale = 2;
    mir::MirInst<arch::X86_64> bad_mem;
    bad_mem.mnemonic = "mov";
    bad_mem.ops = {mir::PhysRegOp<arch::X86_64>{gen::x86_64::Reg::RAX}, bad_sib};
    auto r3 = arch::x86_64::encode_inst(bad_mem, d3);
    AW_CHECK(!r3.has_value());
    AW_CHECK(has_code(d3, "E0700"));

    // 4. Reject unsupported pre-indexed `ldr` on AArch64 (`E0700`).
    DiagEngine d4;
    mir::MemOp<arch::AArch64> bad_pre;
    bad_pre.base = gen::aarch64::Reg::X1;
    bad_pre.disp = 16;
    bad_pre.pre_index = true;
    mir::MirInst<arch::AArch64> bad_ldr;
    bad_ldr.mnemonic = "ldr";
    bad_ldr.ops = {mir::PhysRegOp<arch::AArch64>{gen::aarch64::Reg::X0}, bad_pre};
    auto r4 = arch::aarch64::encode_inst(bad_ldr, d4);
    AW_CHECK(!r4.has_value());
    AW_CHECK(has_code(d4, "E0700"));
}

AW_TEST(regressions, x86_recursive_call_displacement) {
    auto r = compile_src<arch::X86_64>(R"(
        pub fn rec(n: i64 @ rdi) -> i64 @ rax abi(sysv64) {
            test rdi, rdi
            jz .base
            dec rdi
            call rec
            ret
        .base:
            xor eax, eax
            ret
        }
    )");
    AW_CHECK(r.ok);
    auto obj = mir::layout_and_encode<arch::X86_64>(
        r.mod, r.sm, obj::ObjectFormat::ELF64, false, r.diag);
    AW_CHECK(obj.has_value());
    // Find the 0xE8 `call` opcode inside rec and verify its 32-bit displacement points to offset 0!
    const auto& bytes = obj->text_bytes;
    bool found_call = false;
    for (std::size_t i = 0; i + 5 <= bytes.size(); ++i) {
        if (bytes[i] == 0xE8) {
            int32_t disp = static_cast<int32_t>(
                static_cast<uint32_t>(bytes[i + 1]) |
                (static_cast<uint32_t>(bytes[i + 2]) << 8) |
                (static_cast<uint32_t>(bytes[i + 3]) << 16) |
                (static_cast<uint32_t>(bytes[i + 4]) << 24));
            // Target = (i + 5) + disp MUST equal 0 (start of `rec`)!
            AW_CHECK_EQ(static_cast<int64_t>(i + 5) + disp, 0);
            found_call = true;
            break;
        }
    }
    AW_CHECK(found_call);
}

AW_TEST(regressions, parallel_call_moves_chain_mem_and_3cycle) {
    // 1. Chain: `call f2(rax, rdi)` must copy rdi->rsi BEFORE rax->rdi!
    auto r1 = compile_src<arch::X86_64>(R"(
        extern fn f2(a: i64 @ rdi, b: i64 @ rsi) -> i64 @ rax abi(sysv64)
        pub fn test_chain(x: i64 @ rdi) -> i64 @ rax abi(sysv64) frame(auto) {
            mov rax, 42
            call f2(rax, rdi)
            ret
        }
    )");
    AW_CHECK(r1.ok);
    const auto& insts1 = r1.mod.functions[1].blocks[0].insts;
    int idx_rsi = -1, idx_rdi = -1;
    for (int i = 0; i < static_cast<int>(insts1.size()); ++i) {
        if (insts1[i].mnemonic == "mov" && insts1[i].ops.size() == 2) {
            if (auto* d = std::get_if<mir::PhysRegOp<arch::X86_64>>(&insts1[i].ops[0])) {
                if (d->reg == gen::x86_64::Reg::RSI) idx_rsi = i;
                if (d->reg == gen::x86_64::Reg::RDI) idx_rdi = i;
            }
        }
    }
    AW_CHECK(idx_rsi >= 0 && idx_rdi >= 0);
    AW_CHECK(idx_rsi < idx_rdi);

    // 2. Mem-op reading arg0: `call f2(rax, [rdi + 8])` must load [rdi+8]->rsi BEFORE rax->rdi!
    auto r2 = compile_src<arch::X86_64>(R"(
        extern fn f2(a: i64 @ rdi, b: i64 @ rsi) -> i64 @ rax abi(sysv64)
        pub fn test_mem(p: ptr<i64> @ rdi) -> i64 @ rax abi(sysv64) frame(auto) {
            mov rax, 99
            call f2(rax, [rdi + 8])
            ret
        }
    )");
    AW_CHECK(r2.ok);
    const auto& insts2 = r2.mod.functions[1].blocks[0].insts;
    int m_rsi = -1, m_rdi = -1;
    for (int i = 0; i < static_cast<int>(insts2.size()); ++i) {
        if (insts2[i].mnemonic == "mov" && insts2[i].ops.size() == 2) {
            if (auto* d = std::get_if<mir::PhysRegOp<arch::X86_64>>(&insts2[i].ops[0])) {
                if (d->reg == gen::x86_64::Reg::RSI) m_rsi = i;
                if (d->reg == gen::x86_64::Reg::RDI) m_rdi = i;
            }
        }
    }
    AW_CHECK(m_rsi >= 0 && m_rdi >= 0);
    AW_CHECK(m_rsi < m_rdi);

    // 3. 3-cycle: `call f3(rsi, rdx, rdi)` breaks cycle using R11 without overwriting live inputs!
    auto r3 = compile_src<arch::X86_64>(R"(
        extern fn f3(a: i64 @ rdi, b: i64 @ rsi, c: i64 @ rdx) -> i64 @ rax abi(sysv64)
        pub fn test_3cycle(a: i64 @ rdi, b: i64 @ rsi, c: i64 @ rdx) -> i64 @ rax abi(sysv64) frame(auto) {
            call f3(rsi, rdx, rdi)
            ret
        }
    )");
    AW_CHECK(r3.ok);
    bool used_r11 = false;
    for (const auto& inst : r3.mod.functions[1].blocks[0].insts) {
        if (inst.mnemonic == "mov" && inst.ops.size() == 2) {
            if (auto* d = std::get_if<mir::PhysRegOp<arch::X86_64>>(&inst.ops[0]);
                d && d->reg == gen::x86_64::Reg::R11) {
                used_r11 = true;
            }
        }
    }
    AW_CHECK(used_r11);
}

AW_TEST(regressions, regalloc_respects_live_across_phys_reg) {
    // `rdi` is live across `v` (written before entry and read AFTER `v` is dead),
    // so regalloc MUST NOT assign `rdi` to `v`!
    auto r = compile_src<arch::X86_64>(R"(
        pub fn live_across(a: i64 @ rdi) -> i64 @ rax abi(sysv64) {
            reg v: i64 = auto(caller_saved)
            mov v, 7
            add v, 3
            mov rax, v
            add rax, rdi
            ret
        }
    )");
    AW_CHECK(r.ok);
    mir::NoSpillRegAllocPass<arch::X86_64> ra;
    ra.run(r.mod, r.diag);
    AW_CHECK(!r.diag.has_errors());
    AW_CHECK(r.mod.functions[0].vregs[0].assigned_phys != static_cast<uint16_t>(gen::x86_64::Reg::RDI));
}

AW_TEST(regressions, opt_preserves_live_flags_and_hot_cold_fallthrough) {
    // 1. Live flags between `cmp` and `je` must prevent `mov rax, 0 -> xor eax, eax`!
    auto r1 = compile_src<arch::X86_64>(R"(
        pub fn keep_flags(x: i64 @ rdi) -> i64 @ rax abi(sysv64) optimize {
            cmp rdi, 0
            mov rax, 0
            je .done
            mov rax, 1
        .done:
            ret
        }
    )");
    AW_CHECK(r1.ok);
    mir::OptInOptimizerPass<arch::X86_64> opt(true);
    opt.run(r1.mod, r1.diag);
    bool saw_xor_after_cmp = false;
    for (const auto& blk : r1.mod.functions[0].blocks) {
        for (std::size_t i = 0; i + 1 < blk.insts.size(); ++i) {
            if (blk.insts[i].mnemonic == "cmp" && blk.insts[i + 1].mnemonic == "xor") {
                saw_xor_after_cmp = true;
            }
        }
    }
    AW_CHECK(!saw_xor_after_cmp);

    // 2. `if rdi == 0 unlikely` marks the `then` branch cold and sinks it to tail while keeping fallthrough valid!
    auto r2 = compile_src<arch::X86_64>(R"(
        pub fn cold_then(x: i64 @ rdi) -> i64 @ rax abi(sysv64) optimize {
            mov rax, 1
            if rdi == 0 unlikely {
                mov rax, 99
            }
            ret
        }
    )");
    AW_CHECK(r2.ok);
    opt.run(r2.mod, r2.diag);
    AW_CHECK(r2.mod.functions[0].blocks.back().is_cold);
    AW_CHECK(!r2.mod.functions[0].blocks.back().insts.empty());
    AW_CHECK_EQ(r2.mod.functions[0].blocks.back().insts.back().mnemonic, "jmp");
}

AW_TEST(regressions, verifiers_stack_syscall_ownership_locks_refine) {
    // 1. StackVerifyPass: push rbx, modify rbx, add rsp 8, ret -> E0403!
    {
        auto r = compile_src<arch::X86_64>(R"(
            pub fn bad_restore() -> i64 @ rax abi(sysv64) {
                push rbx
                mov rbx, 123
                add rsp, 8
                xor eax, eax
                ret
            }
        )");
        AW_CHECK(r.ok);
        mir::CfgBuildPass<arch::X86_64> cfg;
        mir::StackVerifyPass<arch::X86_64> sv;
        cfg.run(r.mod, r.diag);
        sv.run(r.mod, r.diag);
        AW_CHECK(has_code(r.diag, "E0403"));
    }

    // 2. LivenessVerifyPass: syscall clobbers rcx -> reading rcx after syscall triggers E0501!
    {
        auto r = compile_src<arch::X86_64>(R"(
            pub fn sys_clob(n: i64 @ rdi) -> i64 @ rax abi(sysv64) {
                mov rcx, rdi
                mov rax, 39
                syscall
                add rax, rcx
                ret
            }
        )");
        AW_CHECK(r.ok);
        mir::CfgBuildPass<arch::X86_64> cfg;
        mir::LivenessVerifyPass<arch::X86_64> lv;
        cfg.run(r.mod, r.diag);
        lv.run(r.mod, r.diag);
        AW_CHECK(has_code(r.diag, "E0501"));
    }

    // 3. OwnershipVerifyPass: back-to-back owned<T> calls without consuming first -> E0600!
    {
        auto r = compile_src<arch::X86_64>(R"(
            struct Buf { n: u64 }
            extern fn alloc(n: u64 @ rdi) -> owned<Buf> @ rax abi(sysv64)
            extern fn dealloc(p: consume<Buf> @ rdi) abi(sysv64)
            pub fn leak_overwrite() -> i64 @ rax abi(sysv64) frame(auto) {
                call alloc(16)
                call alloc(32)
                call dealloc(rax)
                xor eax, eax
                ret
            }
        )");
        AW_CHECK(r.ok);
        mir::CfgBuildPass<arch::X86_64> cfg;
        mir::OwnershipVerifyPass<arch::X86_64> ov;
        cfg.run(r.mod, r.diag);
        ov.run(r.mod, r.diag);
        AW_CHECK(has_code(r.diag, "E0600"));
    }

    // 4. LockVerifyPass: single-branch lock leak -> E0605!
    {
        auto r = compile_src<arch::X86_64>(R"(
            extern fn lock_mu() abi(sysv64) acquires(mu)
            pub fn branch_leak(x: i64 @ rdi) -> i64 @ rax abi(sysv64) frame(auto) {
                if rdi == 0 {
                    call lock_mu()
                }
                xor eax, eax
                ret
            }
        )");
        AW_CHECK(r.ok);
        mir::CfgBuildPass<arch::X86_64> cfg;
        mir::LockVerifyPass<arch::X86_64> lkv;
        cfg.run(r.mod, r.diag);
        lkv.run(r.mod, r.diag);
        AW_CHECK(has_code(r.diag, "E0605"));
    }

    // 5. RefinementVerifyPass: bare `test rax, rax` WITHOUT a conditional branch -> still E0602!
    {
        auto r = compile_src<arch::X86_64>(R"(
            extern fn try_get() -> ptr<u64> @ rax abi(sysv64) fails(rax == 0)
            pub fn bare_test() -> u64 @ rax abi(sysv64) frame(auto) {
                call try_get()
                test rax, rax
                mov rax, [rax]
                ret
            }
        )");
        AW_CHECK(r.ok);
        mir::CfgBuildPass<arch::X86_64> cfg;
        mir::RefinementVerifyPass<arch::X86_64> rv;
        cfg.run(r.mod, r.diag);
        rv.run(r.mod, r.diag);
        AW_CHECK(has_code(r.diag, "E0602"));
    }
}

AW_TEST(regressions, sema_escapes_align_bitstruct_comptime_for_and_arm_save) {
    // 1. String literal escape unescaping (`"hi\n\0"`)
    {
        auto r = compile_src<arch::X86_64>(R"(
            static MSG: [u8 : 4] = "hi\n\0"
        )");
        AW_CHECK(r.ok);
        AW_CHECK_EQ(r.mod.data_items.size(), 1u);
        AW_CHECK_EQ(r.mod.data_items[0].bytes.size(), 4u);
        AW_CHECK_EQ(r.mod.data_items[0].bytes[0], static_cast<uint8_t>('h'));
        AW_CHECK_EQ(r.mod.data_items[0].bytes[1], static_cast<uint8_t>('i'));
        AW_CHECK_EQ(r.mod.data_items[0].bytes[2], static_cast<uint8_t>('\n'));
        AW_CHECK_EQ(r.mod.data_items[0].bytes[3], static_cast<uint8_t>('\0'));
    }

    // 2. Non-power-of-two align(3) rejected with E0202
    {
        auto r = compile_src<arch::X86_64>(R"(
            struct Bad align(3) { x: u64 }
        )");
        AW_CHECK(has_code(r.diag, "E0202"));
    }

    // 3. Negative bitstruct offset rejected with E0206 (no shift UB)
    {
        auto r = compile_src<arch::X86_64>(R"(
            bitstruct BadBits : u64 {
                a: bits<4> @ -1
            }
        )");
        AW_CHECK(has_code(r.diag, "E0206"));
    }

    // 4. `comptime for f in fields(Pair)` materializes distinct `f.offset` values (0 and 8)
    {
        auto r = compile_src<arch::X86_64>(R"(
            struct Pair { a: u64, b: u64 }
            pub fn sum_fields(p: ptr<Pair> @ rdi) -> u64 @ rax abi(sysv64) {
                xor eax, eax
                comptime for f in fields(Pair) {
                    add rax, f.offset
                }
                ret
            }
        )");
        AW_CHECK(r.ok);
        std::vector<int64_t> imms;
        for (const auto& inst : r.mod.functions[0].blocks[0].insts) {
            if (inst.mnemonic == "add" && inst.ops.size() == 2) {
                if (auto* im = std::get_if<mir::ImmOp>(&inst.ops[1])) imms.push_back(im->value);
            }
        }
        AW_CHECK_EQ(imms.size(), 2u);
        AW_CHECK_EQ(imms[0], 0);
        AW_CHECK_EQ(imms[1], 8);
    }

    // 5. AArch64 `save`/`restore` pseudo-ops lower cleanly to `stp`/`ldp`
    {
        auto r = compile_src<arch::AArch64>(R"(
            pub fn arm_save(a: i64 @ x0) -> i64 @ x0 abi(aapcs64) {
                save x19, x20
                mov x19, x0
                mov x0, x19
                restore x19, x20
                ret
            }
        )");
        AW_CHECK(r.ok);
        bool saw_stp = false, saw_ldp = false;
        for (const auto& inst : r.mod.functions[0].blocks[0].insts) {
            if (inst.mnemonic == "stp") saw_stp = true;
            if (inst.mnemonic == "ldp") saw_ldp = true;
        }
        AW_CHECK(saw_stp && saw_ldp);
        auto obj = mir::layout_and_encode<arch::AArch64>(
            r.mod, r.sm, obj::ObjectFormat::ELF64, false, r.diag);
        AW_CHECK(obj.has_value());
    }

    // 6. Malformed stray top-level '}' terminates cleanly with E0010 (never hangs!)
    {
        auto r = compile_src<arch::X86_64>("}\n}");
        AW_CHECK(!r.ok);
        AW_CHECK(has_code(r.diag, "E0010"));
    }
}

AW_TEST(regressions, spec_rule_conformance_coverage) {
    // aw.lex.literals + aw.lex.keywords_ops: binary literal + generated keyword lookup
    AW_CHECK(fe::lookup_keyword("bitstruct") == fe::TokenKind::KwBitstruct);
    AW_CHECK(fe::lookup_keyword("not_a_kw") == fe::TokenKind::Ident);
    {
        auto r = compile_src<arch::X86_64>("const MASK: u64 = 0b1010_0101\nstatic_assert MASK == 165\n");
        AW_CHECK(r.ok);
    }

    // aw.comptime.div_zero -> E0112
    {
        auto r = compile_src<arch::X86_64>("const BAD: u64 = 10 / 0\n");
        AW_CHECK(has_code(r.diag, "E0112"));
    }

    // aw.stack.exit_depth -> E0404
    {
        auto r = compile_src<arch::X86_64>(R"(
            pub fn bad_exit_depth() -> i64 @ rax abi(sysv64) {
                sub rsp, 16
                xor eax, eax
                ret
            }
        )");
        AW_CHECK(r.ok);
        mir::CfgBuildPass<arch::X86_64> cfg;
        mir::StackVerifyPass<arch::X86_64> sv;
        cfg.run(r.mod, r.diag);
        sv.run(r.mod, r.diag);
        AW_CHECK(has_code(r.diag, "E0404"));
    }

    // aw.enc.range_bounds -> E0701 (x86-64 disp > int32_t and AArch64 negative uimm12 offset)
    {
        DiagEngine d1;
        mir::MemOp<arch::X86_64> big_disp;
        big_disp.base = gen::x86_64::Reg::RDI;
        big_disp.disp = 0x100000000LL;
        mir::MirInst<arch::X86_64> mi1;
        mi1.mnemonic = "mov";
        mi1.ops = {mir::PhysRegOp<arch::X86_64>{gen::x86_64::Reg::RAX}, big_disp};
        AW_CHECK(!arch::x86_64::encode_inst(mi1, d1).has_value());
        AW_CHECK(has_code(d1, "E0701"));

        DiagEngine d2;
        mir::MemOp<arch::AArch64> bad_off;
        bad_off.base = gen::aarch64::Reg::X1;
        bad_off.disp = -8;
        mir::MirInst<arch::AArch64> mi2;
        mi2.mnemonic = "ldr";
        mi2.ops = {mir::PhysRegOp<arch::AArch64>{gen::aarch64::Reg::X0}, bad_off};
        AW_CHECK(!arch::aarch64::encode_inst(mi2, d2).has_value());
        AW_CHECK(has_code(d2, "E0701"));
    }
}
