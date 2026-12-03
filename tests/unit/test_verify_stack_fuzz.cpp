// Differential test: stack verifier vs. a concrete emulator.
//
// Random programs over a small instruction subset (pushes/pops, register-pair stores and
// loads, register moves and swaps, stack-slot loads/stores, constant writes, SP adjustments,
// and balanced if/else diamonds) are run through:
//   1. the real front end + StackVerifyPass, and
//   2. a concrete emulator in which every register starts with a unique value, executed
//      along every path through the diamonds.
// The program is correct iff, on every path, each callee-saved register holds its own entry
// value at `ret`. For this subset the verifier's model is exact, so its verdict must match
// the emulator's on every program: no false accepts and no false rejects.

#include "frontend/loader.hpp"
#include "mir/cfg.hpp"
#include "mir/lower.hpp"
#include "mir/pass_manager.hpp"
#include "mir/verify_stack.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

#include <array>
#include <cstdint>
#include <format>
#include <map>
#include <string>
#include <vector>

using namespace aw;

namespace {

struct Rng {
    uint64_t s;
    uint64_t next() noexcept {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    uint32_t below(uint32_t n) noexcept { return static_cast<uint32_t>(next() % n); }
};

enum class Op : uint8_t {
    Push,      // x86: push r                 | a64: stp r, r2, [sp, #-16]!
    Pop,       // x86: pop r                  | a64: ldp r, r2, [sp], #16
    MovRR,     // mov r, r2
    Xchg,      // x86: xchg r, r2             | a64: (three movs through a scratch)
    MovImm,    // mov r, imm  (destroys r)
    Store,     // x86: mov [rsp + k], r       | a64: str r, [sp, #k]
    Load,      // x86: mov r, [rsp + k]       | a64: ldr r, [sp, #k]
    Alloc,     // x86: sub rsp, 8             | a64: sub sp, sp, #16
    Free,      // x86: add rsp, 8             | a64: add sp, sp, #16
    Diamond,   // if (arg == 0) { then } else { else }, both arms net-zero SP delta
};

struct Inst {
    Op op;
    uint8_t r = 0;
    uint8_t r2 = 0;
    int32_t k = 0;
    std::vector<Inst> then_arm;
    std::vector<Inst> else_arm;
};

Inst free_inst() {
    Inst in{};
    in.op = Op::Free;
    return in;
}

// Per-architecture vocabulary. Registers 0..2 are callee-saved, 3..5 caller-saved.
struct ArchSpec {
    std::array<const char*, 6> regs;
    int32_t slot;      // bytes per push/pop/alloc unit
    int32_t red_zone;  // bytes below SP that stay valid
    const char* abi;
    const char* arg;   // parameter register used for diamond conditions
    bool x86;
};

constexpr ArchSpec kX86{{"rbx", "r12", "r13", "rax", "rcx", "rdx"}, 8, 128, "sysv64", "rdi", true};
constexpr ArchSpec kA64{{"x19", "x20", "x21", "x9", "x10", "x11"}, 16, 0, "aapcs64", "x0", false};

// ---- generation -----------------------------------------------------------------------

// `depth` = bytes currently allocated (>= 0). Arms of a diamond restore the depth they began with.
void gen_block(Rng& rng, const ArchSpec& a, std::vector<Inst>& out, int32_t& depth, int len, int nest,
               int32_t floor_depth) {
    for (int i = 0; i < len; ++i) {
        Inst in{};
        uint32_t pick = rng.below(100);
        uint8_t r = static_cast<uint8_t>(rng.below(6));
        uint8_t r2 = static_cast<uint8_t>(rng.below(6));
        if (pick < 18) {
            in.op = Op::Push;
        } else if (pick < 38) {
            in.op = depth - a.slot >= floor_depth ? Op::Pop : Op::Push;
        } else if (pick < 50) {
            in.op = Op::MovRR;
        } else if (pick < 56) {
            in.op = Op::Xchg;
        } else if (pick < 62) {
            in.op = Op::MovImm;
        } else if (pick < 72) {
            in.op = depth > 0 ? Op::Store : Op::Push;
        } else if (pick < 82) {
            in.op = depth > 0 ? Op::Load : Op::Push;
        } else if (pick < 87) {
            in.op = Op::Alloc;
        } else if (pick < 92) {
            in.op = depth - a.slot >= floor_depth ? Op::Free : Op::Alloc;
        } else if (nest > 0) {
            in.op = Op::Diamond;
        } else {
            in.op = Op::MovRR;
        }
        if (!a.x86 && in.op == Op::Pop && r == r2) r2 = static_cast<uint8_t>((r + 1) % 6);
        if (!a.x86 && in.op == Op::Xchg && (r == 5 || r2 == 5)) in.op = Op::MovRR;  // x11 is scratch
        in.r = r;
        in.r2 = r2;
        switch (in.op) {
            case Op::Push:
            case Op::Alloc: depth += a.slot; break;
            case Op::Pop:
            case Op::Free: depth -= a.slot; break;
            case Op::Store:
            case Op::Load: in.k = static_cast<int32_t>(rng.below(static_cast<uint32_t>(depth / 8))) * 8; break;
            case Op::Diamond: {
                int32_t d1 = depth;
                gen_block(rng, a, in.then_arm, d1, 1 + static_cast<int>(rng.below(5)), nest - 1, depth);
                while (d1 > depth) { in.then_arm.push_back(free_inst()); d1 -= a.slot; }
                int32_t d2 = depth;
                gen_block(rng, a, in.else_arm, d2, 1 + static_cast<int>(rng.below(5)), nest - 1, depth);
                while (d2 > depth) { in.else_arm.push_back(free_inst()); d2 -= a.slot; }
                break;
            }
            default: break;
        }
        out.push_back(std::move(in));
    }
}

// ---- rendering ------------------------------------------------------------------------

void render(const ArchSpec& a, const std::vector<Inst>& prog, std::string& s, int& label) {
    auto R = [&](uint8_t i) { return a.regs[i]; };
    for (const auto& in : prog) {
        switch (in.op) {
            case Op::Push:
                s += a.x86 ? std::format("    push {}\n", R(in.r))
                           : std::format("    stp {}, {}, [sp, #-16]!\n", R(in.r), R(in.r2));
                break;
            case Op::Pop:
                s += a.x86 ? std::format("    pop {}\n", R(in.r))
                           : std::format("    ldp {}, {}, [sp], #16\n", R(in.r), R(in.r2));
                break;
            case Op::MovRR: s += std::format("    mov {}, {}\n", R(in.r), R(in.r2)); break;
            case Op::Xchg:
                if (a.x86) {
                    s += std::format("    xchg {}, {}\n", R(in.r), R(in.r2));
                } else {
                    s += std::format("    mov x11, {}\n    mov {}, {}\n    mov {}, x11\n", R(in.r), R(in.r),
                                     R(in.r2), R(in.r2));
                }
                break;
            case Op::MovImm: s += std::format("    mov {}, {}\n", R(in.r), a.x86 ? "7" : "#7"); break;
            case Op::Store:
                s += a.x86 ? std::format("    mov [rsp + {}], {}\n", in.k, R(in.r))
                           : std::format("    str {}, [sp, #{}]\n", R(in.r), in.k);
                break;
            case Op::Load:
                s += a.x86 ? std::format("    mov {}, [rsp + {}]\n", R(in.r), in.k)
                           : std::format("    ldr {}, [sp, #{}]\n", R(in.r), in.k);
                break;
            case Op::Alloc: s += a.x86 ? "    sub rsp, 8\n" : "    sub sp, sp, #16\n"; break;
            case Op::Free: s += a.x86 ? "    add rsp, 8\n" : "    add sp, sp, #16\n"; break;
            case Op::Diamond: {
                int id = label++;
                if (a.x86) s += std::format("    test {0}, {0}\n    jz .else{1}\n", a.arg, id);
                else s += std::format("    cbz {}, .else{}\n", a.arg, id);
                render(a, in.then_arm, s, label);
                s += std::format("    {} .join{}\n.else{}:\n", a.x86 ? "jmp" : "b", id, id);
                render(a, in.else_arm, s, label);
                s += std::format(".join{}:\n", id);
                break;
            }
        }
    }
}

// ---- concrete emulation -----------------------------------------------------------------

struct Machine {
    std::array<uint64_t, 6> reg{};
    std::map<int64_t, uint64_t> mem;  // byte offset from entry SP (negative) -> 8-byte value
    int64_t sp = 0;                   // offset from entry SP
    uint64_t fresh = 1000;
};

void clobber_below(const ArchSpec& a, Machine& m) {
    // Memory below SP minus the red zone may be overwritten asynchronously (signals, etc.).
    for (auto it = m.mem.begin(); it != m.mem.end();) {
        if (it->first < m.sp - a.red_zone) it = m.mem.erase(it);
        else ++it;
    }
}

uint64_t rd(Machine& m, int64_t off) {
    auto it = m.mem.find(off);
    return it != m.mem.end() ? it->second : m.fresh++;  // unknown memory: a value nobody else has
}

// Runs every path; returns true iff all paths end with callee-saved registers intact.
bool run_all_paths(const ArchSpec& a, const std::vector<Inst>& prog, std::size_t pc, Machine m) {
    for (; pc < prog.size(); ++pc) {
        const auto& in = prog[pc];
        switch (in.op) {
            case Op::Push:
                if (a.x86) {
                    m.sp -= 8;
                    m.mem[m.sp] = m.reg[in.r];
                } else {
                    m.sp -= 16;
                    m.mem[m.sp] = m.reg[in.r];
                    m.mem[m.sp + 8] = m.reg[in.r2];
                }
                break;
            case Op::Pop:
                if (a.x86) {
                    m.reg[in.r] = rd(m, m.sp);
                    m.sp += 8;
                } else {
                    uint64_t v0 = rd(m, m.sp);
                    uint64_t v1 = rd(m, m.sp + 8);
                    m.reg[in.r] = v0;
                    m.reg[in.r2] = v1;
                    m.sp += 16;
                }
                break;
            case Op::MovRR: m.reg[in.r] = m.reg[in.r2]; break;
            case Op::Xchg: std::swap(m.reg[in.r], m.reg[in.r2]); if (!a.x86) m.reg[5] = m.reg[in.r2]; break;
            case Op::MovImm: m.reg[in.r] = m.fresh++; break;
            case Op::Store: m.mem[m.sp + in.k] = m.reg[in.r]; break;
            case Op::Load: m.reg[in.r] = rd(m, m.sp + in.k); break;
            case Op::Alloc: m.sp -= a.slot; break;
            case Op::Free: m.sp += a.slot; break;
            case Op::Diamond: {
                std::vector<Inst> rest(prog.begin() + static_cast<std::ptrdiff_t>(pc) + 1, prog.end());
                auto with = [&](const std::vector<Inst>& arm) {
                    std::vector<Inst> p = arm;
                    p.insert(p.end(), rest.begin(), rest.end());
                    return run_all_paths(a, p, 0, m);
                };
                return with(in.then_arm) && with(in.else_arm);
            }
        }
        clobber_below(a, m);
    }
    for (int i = 0; i < 3; ++i) {
        if (m.reg[static_cast<std::size_t>(i)] != static_cast<uint64_t>(i + 1)) return false;
    }
    return true;
}

// ---- verifier ---------------------------------------------------------------------------

template <arch::TargetArch Arch>
DiagEngine verify(std::string_view src) {
    sema::TargetEnv env;
    if constexpr (std::is_same_v<Arch, arch::AArch64>) {
        env.arch = gen::ArchKind::AArch64;
        env.default_abi = gen::AbiKind::aapcs64;
    }
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);
    auto mod = loader.load_memory("fuzz.aw", std::string(src));
    if (!mod.has_value() || diag.has_errors()) return diag;
    sema::Resolver res(ast, interner, diag, env);
    auto hir = res.resolve(loader, *mod);
    if (diag.has_errors()) return diag;
    auto mir_mod = mir::lower_hir_to_mir<Arch>(ast, hir, diag);
    if (!mir_mod.has_value() || diag.has_errors()) return diag;
    mir::CfgBuildPass<Arch> cfg;
    mir::StackVerifyPass<Arch> sv;
    mir::run_pipeline<Arch>(*mir_mod, diag, cfg, sv);
    return diag;
}

template <arch::TargetArch Arch>
void differential(const ArchSpec& a, uint64_t seed, int iterations) {
    Rng rng{seed};
    int accepted = 0;
    int mismatches = 0;
    for (int it = 0; it < iterations; ++it) {
        std::vector<Inst> prog;
        int32_t depth = 0;
        gen_block(rng, a, prog, depth, 2 + static_cast<int>(rng.below(14)), 2, 0);
        while (depth > 0) { prog.push_back(free_inst()); depth -= a.slot; }

        std::string src = std::format("pub fn f(arg: u64 @ {}) abi({}) {{\n", a.arg, a.abi);
        int label = 0;
        render(a, prog, src, label);
        src += "    ret\n}\n";

        Machine m;
        for (std::size_t i = 0; i < m.reg.size(); ++i) m.reg[i] = i + 1;
        const bool correct = run_all_paths(a, prog, 0, m);

        auto d = verify<Arch>(src);
        bool parse_or_other_error = false;
        bool e0403 = false;
        for (const auto& diag : d.all()) {
            if (diag.code == "E0403") e0403 = true;
            else parse_or_other_error = true;
        }
        if (parse_or_other_error || e0403 == correct) {
            if (++mismatches <= 3) {
                std::string msgs;
                for (const auto& diag : d.all()) msgs += std::format("{}: {}\n", diag.code, diag.message);
                aw::test::record_failure(
                    std::format("[{}] seed={} iter={}", Arch::kName, seed, it),
                    std::format("emulator says {}, verifier says {}\n{}{}",
                                correct ? "correct" : "incorrect", e0403 ? "E0403" : "accept", src, msgs));
            }
        }
        accepted += correct ? 1 : 0;
    }
    // Sanity: the generator must produce a healthy mix of correct and incorrect programs.
    AW_CHECK(accepted > iterations / 20);
    AW_CHECK(accepted < iterations - iterations / 20);
    AW_CHECK_EQ(mismatches, 0);
}

// Programs per architecture. Sanitizer builds run a tenth as many: instrumented g++ code
// on arm64 runs about 100x slower than clang's (about 5 minutes per architecture for the
// full count on CI's ubuntu-24.04-arm runners), which exceeded the job's time limit. The
// seeds are fixed, so sanitizer builds check the first 300 of the programs release builds check.
#if defined(__SANITIZE_ADDRESS__)
constexpr int kIterations = 300;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr int kIterations = 300;
#else
constexpr int kIterations = 3000;
#endif
#else
constexpr int kIterations = 3000;
#endif

}  // namespace

AW_TEST(verify_stack_fuzz, differential_vs_emulator_x86_64) {
    differential<arch::X86_64>(kX86, 0x9E3779B97F4A7C15ull, kIterations);
}

AW_TEST(verify_stack_fuzz, differential_vs_emulator_aarch64) {
    differential<arch::AArch64>(kA64, 0xD1B54A32D192ED03ull, kIterations);
}
