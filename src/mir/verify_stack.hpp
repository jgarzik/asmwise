#pragma once

#include "abi_tables.hpp"
#include "diag_table.hpp"
#include "mir/cfg.hpp"
#include "mir/dataflow.hpp"
#include "mir/mir.hpp"

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <type_traits>

namespace aw::mir {

// Stack discipline & callee-saved preservation verifier (spec §9.1, r[aw.stack.*]).
//
// Forward abstract interpretation over the CFG. Per program point the state records:
//   - `depth`:  net SP delta from function entry, unless the SP was adjusted by an amount
//               unknown at assembly time (`dynamic`) or paths disagree (`conflict`);
//   - `fp_off`: the frame pointer's offset from entry SP, when it was derived from SP;
//   - `regs`:   for every GPR / vector register, which *value* it holds: the entry value of
//               callee-saved register #k, or unknown;
//   - `cells`:  for 8-byte stack slots at statically known offsets from entry SP, which value
//               they hold (same domain as `regs`).
// Saving and restoring is therefore checked by value, not by register name: `push rbx;
// push r12; pop rbx; pop r12` leaves rbx holding r12's entry value and is rejected, while
// `mov rax, rbx; ...; mov rbx, rax` is accepted. At every exit (ret, or a jump to a label
// outside the function) each callee-saved register must hold its own entry value.
//
// Deliberate limits (documented in the spec and user guide):
//   - stores through registers other than SP / a tracked FP are assumed not to alias save
//     slots (no pointer analysis);
//   - while the SP offset is unknown (`dynamic`), SP-relative accesses are assumed to target
//     the dynamically allocated area, and `sub`/`and` of SP are assumed to only allocate;
//   - indirect jumps (`jmp rax`, `br x16`) are not treated as function exits.
template <arch::TargetArch Arch>
class StackVerifyPass {
public:
    [[nodiscard]] std::string_view name() const noexcept { return "verify-stack"; }

    void run(MirModule<Arch>& mod, DiagEngine& diag) {
        for (const auto& fn : mod.functions) {
            if (fn.is_extern || fn.blocks.empty()) continue;
            if ((fn.unchecked_mask & CHK_STACK) != 0) continue;
            verify_func(fn, diag);
        }
    }

private:
    using Reg = typename Arch::Reg;
    static constexpr bool kX86 = std::is_same_v<Arch, arch::X86_64>;

    // Abstract value: 0 = unknown, otherwise 1 + index into the ABI's callee_saved list.
    using AVal = uint8_t;
    static constexpr AVal kUnknown = 0;

    static constexpr std::size_t kMaxRoots = 64;
    static constexpr std::size_t kMaxCells = 48;
    static constexpr int32_t kCell = 8;

    static constexpr std::size_t reg_count() noexcept {
        if constexpr (kX86) return gen::x86_64::kRegTable.size();
        else return gen::aarch64::kRegTable.size();
    }

    // Dense numbering of the full-width "root" registers whose values are tracked.
    struct RootTable {
        std::array<int8_t, reg_count()> root_of{};
        std::array<arch::UnitMask, kMaxRoots> masks{};
        uint8_t count = 0;
    };

    static const RootTable& roots() {
        static const RootTable t = [] {
            RootTable rt;
            rt.root_of.fill(-1);
            std::array<int8_t, reg_count()> idx_of_parent{};
            idx_of_parent.fill(-1);
            for (std::size_t i = 0; i < reg_count(); ++i) {
                const auto r = static_cast<Reg>(i);
                const auto& info = Arch::reg_info(r);
                if (info.parent != r || r == Arch::kStackPtr) continue;
                const bool bank_ok = [&] {
                    if constexpr (kX86) {
                        return info.bank == gen::x86_64::RegBank::Gpr ||
                               info.bank == gen::x86_64::RegBank::Vec;
                    } else {
                        return info.bank == gen::aarch64::RegBank::Gpr ||
                               info.bank == gen::aarch64::RegBank::Vec;
                    }
                }();
                if (!bank_ok || rt.count >= kMaxRoots) continue;
                idx_of_parent[i] = static_cast<int8_t>(rt.count);
                rt.masks[rt.count] = Arch::reg_unit_mask(r);
                ++rt.count;
            }
            for (std::size_t i = 0; i < reg_count(); ++i) {
                const auto parent = Arch::reg_info(static_cast<Reg>(i)).parent;
                const auto p = static_cast<std::size_t>(parent);
                if (p < reg_count()) rt.root_of[i] = idx_of_parent[p];
            }
            return rt;
        }();
        return t;
    }

    static int root_index(Reg r) noexcept {
        const auto i = static_cast<std::size_t>(r);
        return i < reg_count() ? roots().root_of[i] : -1;
    }

    // Registers that move a complete callee-saved value: 64-bit GPRs, and on AArch64 the
    // 64-bit `dN` view (AAPCS64 only requires the low 64 bits of v8-v15 to be preserved).
    static bool is_carrier(Reg r) noexcept {
        if (r == Arch::kStackPtr) return false;
        const auto& info = Arch::reg_info(r);
        if constexpr (kX86) {
            return info.bank == gen::x86_64::RegBank::Gpr && info.bits == 64;
        } else {
            return (info.bank == gen::aarch64::RegBank::Gpr && info.bits == 64) ||
                   info.bank == gen::aarch64::RegBank::Fp64;
        }
    }

    struct Cell {
        int32_t off = 0;
        AVal val = kUnknown;
        bool operator==(const Cell&) const noexcept = default;
    };

    struct StackState {
        bool valid = false;
        bool conflict = false;
        bool dynamic = false;
        bool fp_known = false;
        int32_t depth = 0;   // net SP delta from function entry (negative = allocated)
        int32_t fp_off = 0;  // FP == entry SP + fp_off (when fp_known)
        std::array<AVal, kMaxRoots> regs{};
        std::array<Cell, kMaxCells> cells{};  // sorted by offset; unused tail zeroed
        uint8_t ncells = 0;

        [[nodiscard]] bool tracked() const noexcept { return !dynamic && !conflict; }
        bool operator==(const StackState&) const noexcept = default;
    };

    // ---- stack cell helpers -------------------------------------------------------------

    static void erase_cell(StackState& st, std::size_t i) noexcept {
        for (std::size_t j = i; j + 1 < st.ncells; ++j) st.cells[j] = st.cells[j + 1];
        st.cells[--st.ncells] = Cell{};
    }

    static void clear_cells(StackState& st) noexcept {
        st.cells.fill(Cell{});
        st.ncells = 0;
    }

    // Forget every cell overlapping [lo, hi).
    static void kill_range(StackState& st, int64_t lo, int64_t hi) noexcept {
        for (std::size_t i = st.ncells; i-- > 0;) {
            const int64_t c_lo = st.cells[i].off;
            if (c_lo < hi && lo < c_lo + kCell) erase_cell(st, i);
        }
    }

    // Forget every cell that lies (even partly) below `limit`: it is no longer protected.
    static void drop_below(StackState& st, int64_t limit) noexcept {
        while (st.ncells > 0 && st.cells[0].off < limit) erase_cell(st, 0);
    }

    static void set_cell(StackState& st, int64_t off, AVal v) noexcept {
        kill_range(st, off, off + kCell);
        if (v == kUnknown || off < INT32_MIN || off > INT32_MAX) return;
        if (st.ncells == kMaxCells) erase_cell(st, 0);  // dropping information is always safe
        std::size_t pos = 0;
        while (pos < st.ncells && st.cells[pos].off < off) ++pos;
        for (std::size_t j = st.ncells; j > pos; --j) st.cells[j] = st.cells[j - 1];
        st.cells[pos] = Cell{static_cast<int32_t>(off), v};
        ++st.ncells;
    }

    [[nodiscard]] static AVal get_cell(const StackState& st, int64_t off) noexcept {
        for (std::size_t i = 0; i < st.ncells; ++i) {
            if (st.cells[i].off == off) return st.cells[i].val;
        }
        return kUnknown;
    }

    // ---- operand helpers ----------------------------------------------------------------

    [[nodiscard]] static const PhysRegOp<Arch>* phys(const MirOperand<Arch>& op) noexcept {
        return std::get_if<PhysRegOp<Arch>>(&op);
    }
    [[nodiscard]] static const MemOp<Arch>* mem(const MirOperand<Arch>& op) noexcept {
        return std::get_if<MemOp<Arch>>(&op);
    }
    [[nodiscard]] static bool is_reg(const MirOperand<Arch>& op, Reg r) noexcept {
        const auto* p = phys(op);
        return p != nullptr && p->reg == r;
    }

    [[nodiscard]] static AVal value_of(const StackState& st, const MirOperand<Arch>& op) noexcept {
        const auto* p = phys(op);
        if (p == nullptr || !is_carrier(p->reg)) return kUnknown;
        const int ri = root_index(p->reg);
        return ri < 0 ? kUnknown : st.regs[static_cast<std::size_t>(ri)];
    }

    // Offset from entry SP of the address a memory operand accesses, if it is a stack slot
    // at a statically known location (SP-relative with known depth, or FP-relative with a
    // tracked frame pointer). Uses the pre-instruction state, honouring post-indexing.
    [[nodiscard]] static std::optional<int64_t> stack_addr(const StackState& st,
                                                           const MemOp<Arch>& m) noexcept {
        if (!m.base.has_value() || m.index.has_value() || m.rip_rel || !m.symbol.empty() ||
            m.base_vreg.has_value()) {
            return std::nullopt;
        }
        int64_t base = 0;
        if (*m.base == Arch::kStackPtr) {
            if (!st.tracked()) return std::nullopt;
            base = st.depth;
        } else if (*m.base == Arch::kFramePtr && st.fp_known) {
            base = st.fp_off;
        } else {
            return std::nullopt;
        }
        return base + (m.post_index ? 0 : m.disp);
    }

    // Bytes accessed by an explicit memory operand (conservative upper bound if unknown).
    [[nodiscard]] static int64_t access_bytes(const MirInst<Arch>& inst, const MemOp<Arch>& m) noexcept {
        if (m.width_bytes != 0) return m.width_bytes;
        int64_t reg_bytes = 0;
        std::size_t nregs = 0;
        for (const auto& op : inst.ops) {
            if (const auto* p = phys(op)) {
                reg_bytes = std::max<int64_t>(reg_bytes, Arch::reg_info(p->reg).bits / 8);
                ++nregs;
            }
        }
        if (reg_bytes == 0) return 16;
        if constexpr (!kX86) {
            if (inst.mnemonic == "stp" || inst.mnemonic == "ldp") return reg_bytes * 2;
        }
        (void)nregs;
        return reg_bytes;
    }

    // ---- per-function context -----------------------------------------------------------

    struct FuncCtx {
        const gen::AbiDesc* abi = nullptr;
        uint8_t cs_count = 0;
        std::array<Reg, 32> cs_reg{};
        std::array<int8_t, 32> cs_root{};
        arch::UnitMask sp_mask{};
        arch::UnitMask fp_mask{};
    };

    // Bitmask (over root indices) of registers preserved across a call under `abi`.
    static uint64_t preserved_roots(gen::AbiKind abi) noexcept {
        const auto& d = gen::abi_desc(abi);
        uint64_t m = 0;
        for (uint8_t i = 0; i < d.callee_saved_count; ++i) {
            const int ri = root_index(static_cast<Reg>(d.callee_saved[i]));
            if (ri >= 0) m |= uint64_t{1} << ri;
        }
        return m;
    }

    [[nodiscard]] static bool is_tail_jump(const MirInst<Arch>& inst, const arch::InstEffects& eff) noexcept {
        if (eff.flow != gen::FlowKind::BranchUncond && eff.flow != gen::FlowKind::BranchCond) {
            return false;
        }
        for (const auto& op : inst.ops) {
            if (const auto* l = std::get_if<LabelOp>(&op)) return !l->target.is_valid();
            if (const auto* im = std::get_if<ImmOp>(&op); im && !im->symbol.empty()) return true;
        }
        return false;
    }

    void check_exit(const MirFunc<Arch>& fn, const FuncCtx& cx, const StackState& st,
                    const MirInst<Arch>& inst, bool tail, DiagEngine& diag) const {
        const std::string_view what = tail ? "tail jump" : "return";
        if (st.tracked() && st.depth != 0) {
            diag.error(gen::diag_id(gen::DiagCode::E0404), inst.span,
                       std::format("non-zero stack depth ({} bytes) on {} from '{}'",
                                   st.depth, what, fn.name));
        }
        if (fn.is_handler) return;  // custom contexts are checked by ContextVerifyPass

        std::string detail;
        bool swapped = false;
        for (uint8_t i = 0; i < cx.cs_count; ++i) {
            if (cx.cs_root[i] < 0) continue;
            const AVal v = st.regs[static_cast<std::size_t>(cx.cs_root[i])];
            if (v == static_cast<AVal>(i + 1)) continue;
            if (!detail.empty()) detail += "; ";
            const auto name = Arch::reg_info(cx.cs_reg[i]).name;
            if (v == kUnknown) {
                detail += std::format("'{}' is modified and not restored", name);
            } else {
                detail += std::format("'{}' holds the entry value of '{}'", name,
                                      Arch::reg_info(cx.cs_reg[v - 1u]).name);
                swapped = true;
            }
        }
        if (detail.empty()) return;
        std::string help = swapped
            ? "restore each callee-saved register from the slot it was saved to "
              "(pop / ldp in the reverse order of push / stp)"
            : "save the register on entry (push / stp / `save`) and restore it before every "
              "exit, or use a caller-saved register; saves are tracked through registers and "
              "through stack slots at known offsets from SP or the frame pointer";
        diag.error(gen::diag_id(gen::DiagCode::E0403), inst.span,
                   std::format("callee-saved register not preserved at {} from '{}': {}",
                               what, fn.name, detail),
                   std::string{}, std::move(help));
    }

    // ---- transfer function --------------------------------------------------------------

    struct Assign {
        int8_t root = -1;
        AVal val = kUnknown;
    };
    struct Store {
        int64_t off = 0;
        AVal val = kUnknown;
    };

    void transfer(const MirFunc<Arch>& fn, const FuncCtx& cx, std::size_t bi, std::size_t ii,
                  const MirInst<Arch>& inst, StackState& st, DiagEngine* diag) const {
        if (inst.is_raw_asm || (inst.unchecked_mask & CHK_STACK) != 0) return;
        const auto& eff = fn.effect(bi, ii);
        const auto& abi = *cx.abi;
        const std::string_view mn = inst.mnemonic;
        const auto& ops = inst.ops;
        const bool tracked = st.tracked();

        // 1. Exit and call-site checks see the state *before* the instruction executes.
        if (diag != nullptr) {
            if (eff.flow == gen::FlowKind::Ret) {
                check_exit(fn, cx, st, inst, false, *diag);
            } else if (is_tail_jump(inst, eff)) {
                check_exit(fn, cx, st, inst, true, *diag);
            }
            if (eff.flow == gen::FlowKind::Call && tracked) {
                const int32_t total_off = static_cast<int32_t>(abi.entry_stack_misalign) - st.depth;
                const int32_t align = static_cast<int32_t>(abi.stack_align);
                if (align > 0 && (total_off % align) != 0) {
                    diag->error(gen::diag_id(gen::DiagCode::E0402), inst.span,
                                std::format("stack pointer misaligned at call site in '{}' "
                                            "(offset {} is not {}-byte aligned)",
                                            fn.name, total_off, align));
                }
            }
        }

        // 2. Decode value-moving semantics against the pre-instruction state.
        std::array<Assign, 2> assigns{};
        std::size_t nassign = 0;
        std::array<Store, 2> stores{};
        std::size_t nstore = 0;
        auto assign = [&](const MirOperand<Arch>& dst, AVal v) {
            const auto* p = phys(dst);
            if (p == nullptr || !is_carrier(p->reg)) return;  // non-carriers become unknown
            const int ri = root_index(p->reg);
            if (ri >= 0 && nassign < assigns.size()) {
                assigns[nassign++] = Assign{static_cast<int8_t>(ri), v};
            }
        };
        auto store = [&](int64_t off, AVal v) {
            if (nstore < stores.size()) stores[nstore++] = Store{off, v};
        };
        auto load = [&](const std::optional<int64_t>& a, int64_t extra) -> AVal {
            return a.has_value() ? get_cell(st, *a + extra) : kUnknown;
        };

        // SP / FP updates decided by special forms (applied in step 4).
        bool sp_set = false;          // depth assigned explicitly (overrides eff.stack_delta)
        std::optional<int64_t> sp_new;  // new depth if sp_set and recoverable
        bool sp_dyn_keep = false;     // SP moved by unknown amount, assumed to only allocate
        bool fp_set = false;          // FP assigned explicitly
        std::optional<int64_t> fp_new;

        auto recover_sp = [&](std::optional<int64_t> d) {
            sp_set = true;
            sp_new = d;
        };

        if constexpr (kX86) {
            using XR = gen::x86_64::Reg;
            if (mn == "push" && ops.size() == 1) {
                if (tracked) store(st.depth - kCell, value_of(st, ops[0]));
            } else if (mn == "pop" && ops.size() == 1) {
                assign(ops[0], tracked ? get_cell(st, st.depth) : kUnknown);
            } else if (mn == "leave") {
                // mov rsp, rbp ; pop rbp
                if (st.fp_known) {
                    assigns[nassign++] = Assign{static_cast<int8_t>(root_index(XR::RBP)),
                                                get_cell(st, st.fp_off)};
                    recover_sp(int64_t{st.fp_off} + kCell);
                } else {
                    recover_sp(std::nullopt);
                }
                fp_set = true;  // rbp reloaded: no longer a known frame pointer
            } else if ((mn == "mov" || mn == "xchg") && ops.size() == 2 && phys(ops[0]) &&
                       phys(ops[1])) {
                const Reg d = phys(ops[0])->reg;
                const Reg s = phys(ops[1])->reg;
                if (mn == "mov" && d == XR::RSP) {
                    recover_sp(s == XR::RBP && st.fp_known ? std::optional<int64_t>{st.fp_off}
                                                           : std::nullopt);
                } else if (mn == "mov") {
                    assign(ops[0], value_of(st, ops[1]));
                    if (d == XR::RBP && s == XR::RSP) {
                        fp_set = true;
                        if (tracked) fp_new = st.depth;
                    }
                } else if (d != XR::RSP && s != XR::RSP) {  // xchg
                    assign(ops[0], value_of(st, ops[1]));
                    assign(ops[1], value_of(st, ops[0]));
                }
            } else if (mn == "mov" && ops.size() == 2 && phys(ops[0]) && mem(ops[1])) {
                const auto* m = mem(ops[1]);
                if (m->width_bytes == 0 || m->width_bytes == 8) assign(ops[0], load(stack_addr(st, *m), 0));
            } else if (mn == "mov" && ops.size() == 2 && mem(ops[0]) && phys(ops[1])) {
                const auto* m = mem(ops[0]);
                if (auto a = stack_addr(st, *m); a && is_carrier(phys(ops[1])->reg) &&
                                                 (m->width_bytes == 0 || m->width_bytes == 8)) {
                    store(*a, value_of(st, ops[1]));
                }
            } else if (mn == "lea" && ops.size() == 2 && phys(ops[0]) && mem(ops[1])) {
                const Reg d = phys(ops[0])->reg;
                const auto* m = mem(ops[1]);
                const bool simple = m->base.has_value() && !m->index.has_value() && m->symbol.empty();
                if (d == XR::RSP) {
                    std::optional<int64_t> nd;
                    if (simple && *m->base == XR::RBP && st.fp_known) nd = int64_t{st.fp_off} + m->disp;
                    else if (simple && *m->base == XR::RSP && tracked) nd = int64_t{st.depth} + m->disp;
                    recover_sp(nd);
                } else if (d == XR::RBP) {
                    fp_set = true;
                    if (simple && *m->base == XR::RSP && tracked) fp_new = int64_t{st.depth} + m->disp;
                }
            } else if ((mn == "sub" || mn == "and") && ops.size() == 2 && is_reg(ops[0], XR::RSP) &&
                       (mn == "and" || eff.stack_dynamic)) {
                sp_dyn_keep = true;  // dynamic allocation / re-alignment
            }
        } else {
            using AR = gen::aarch64::Reg;
            if ((mn == "mov" || mn == "fmov") && ops.size() == 2 && phys(ops[0]) && phys(ops[1])) {
                const Reg d = phys(ops[0])->reg;
                const Reg s = phys(ops[1])->reg;
                if (d == AR::SP) {
                    recover_sp(s == AR::X29 && st.fp_known ? std::optional<int64_t>{st.fp_off}
                                                           : std::nullopt);
                } else {
                    assign(ops[0], value_of(st, ops[1]));
                    if (d == AR::X29 && s == AR::SP) {
                        fp_set = true;
                        if (tracked) fp_new = st.depth;
                    }
                }
            } else if ((mn == "add" || mn == "sub") && ops.size() == 3 && phys(ops[0]) && phys(ops[1])) {
                const Reg d = phys(ops[0])->reg;
                const Reg s = phys(ops[1])->reg;
                const auto* im = std::get_if<ImmOp>(&ops[2]);
                const bool imm_ok = im != nullptr && im->symbol.empty();
                const int64_t k = imm_ok ? (mn == "add" ? im->value : -im->value) : 0;
                if (d == AR::SP && s == AR::X29) {
                    recover_sp(imm_ok && st.fp_known ? std::optional<int64_t>{st.fp_off + k}
                                                     : std::nullopt);
                } else if (d == AR::X29 && s == AR::SP) {
                    fp_set = true;
                    if (imm_ok && tracked) fp_new = int64_t{st.depth} + k;
                } else if (d == AR::SP && s == AR::SP && !imm_ok && mn == "sub") {
                    sp_dyn_keep = true;
                }
            } else if ((mn == "str" || mn == "stur") && ops.size() == 2 && phys(ops[0]) && mem(ops[1])) {
                if (auto a = stack_addr(st, *mem(ops[1])); a && is_carrier(phys(ops[0])->reg)) {
                    store(*a, value_of(st, ops[0]));
                }
            } else if (mn == "stp" && ops.size() == 3 && phys(ops[0]) && phys(ops[1]) && mem(ops[2])) {
                // Only 64-bit pairs exist in the ISA table; xzr / non-carriers store "unknown".
                if (auto a = stack_addr(st, *mem(ops[2]))) {
                    store(*a, value_of(st, ops[0]));
                    store(*a + kCell, value_of(st, ops[1]));
                }
            } else if ((mn == "ldr" || mn == "ldur") && ops.size() == 2 && phys(ops[0]) && mem(ops[1])) {
                assign(ops[0], load(stack_addr(st, *mem(ops[1])), 0));
            } else if (mn == "ldp" && ops.size() == 3 && phys(ops[0]) && phys(ops[1]) && mem(ops[2])) {
                const auto a = stack_addr(st, *mem(ops[2]));
                assign(ops[0], load(a, 0));  // assign() ignores xzr / non-carriers
                assign(ops[1], load(a, kCell));
            }
        }

        // 3. Apply memory effects: explicit stores first invalidate what they overwrite.
        if (eff.mem_write) {
            for (const auto& op : ops) {
                if (const auto* m = mem(op)) {
                    if (auto a = stack_addr(st, *m)) kill_range(st, *a, *a + access_bytes(inst, *m));
                }
            }
        }
        if (eff.flow == gen::FlowKind::Call) {
            // The callee owns everything below SP and the caller-allocated shadow space.
            const auto callee_abi = inst.call_meta != nullptr ? inst.call_meta->callee_abi : fn.abi;
            if (tracked) {
                drop_below(st, st.depth);
                kill_range(st, st.depth,
                           int64_t{st.depth} + gen::abi_desc(callee_abi).shadow_space);
            }
        }
        // 4. Registers: anything written or clobbered becomes unknown, then apply moves.
        const arch::UnitMask killed = eff.writes | eff.clobbers;
        const auto& rt = roots();
        if (killed.any()) {
            for (uint8_t r = 0; r < rt.count; ++r) {
                if ((rt.masks[r] & killed).any()) st.regs[r] = kUnknown;
            }
        }
        if (eff.flow == gen::FlowKind::Call) {
            const auto callee_abi = inst.call_meta != nullptr ? inst.call_meta->callee_abi : fn.abi;
            const uint64_t keep = preserved_roots(callee_abi);
            for (uint8_t r = 0; r < rt.count; ++r) {
                if ((keep & (uint64_t{1} << r)) == 0) st.regs[r] = kUnknown;
            }
        }
        for (std::size_t i = 0; i < nassign; ++i) {
            if (assigns[i].root >= 0) st.regs[static_cast<std::size_t>(assigns[i].root)] = assigns[i].val;
        }

        // 5. Stack pointer.
        const bool writes_sp = (killed & cx.sp_mask).any();
        if (sp_set) {
            if (sp_new.has_value() && *sp_new >= INT32_MIN && *sp_new <= INT32_MAX) {
                st.depth = static_cast<int32_t>(*sp_new);
                st.dynamic = false;
                st.conflict = false;
            } else {
                st.dynamic = true;
                clear_cells(st);
            }
        } else if (sp_dyn_keep) {
            st.dynamic = true;
        } else if (eff.stack_dynamic) {
            st.dynamic = true;
            clear_cells(st);  // e.g. `add rsp, rax`: saved slots may have been released
        } else if (eff.stack_delta != 0) {
            st.depth += eff.stack_delta;
        } else if (writes_sp && eff.flow != gen::FlowKind::Call && eff.flow != gen::FlowKind::Ret) {
            st.dynamic = true;  // unrecognized SP write
            clear_cells(st);
        }

        // 6. Record stored values. The floor uses the post-writeback SP, so pre-indexed
        //    `stp x19, x20, [sp, #-16]!` and `push` land inside the live stack.
        for (std::size_t i = 0; i < nstore; ++i) {
            if (!st.tracked() || stores[i].off >= int64_t{st.depth} - abi.red_zone) {
                set_cell(st, stores[i].off, stores[i].val);
            } else {
                kill_range(st, stores[i].off, stores[i].off + kCell);
            }
        }

        // 7. Frame pointer.
        bool fp_writeback = false;
        for (const auto& op : ops) {
            if (const auto* m = mem(op); m && (m->pre_index || m->post_index) && m->base == Arch::kFramePtr) {
                fp_writeback = true;
            }
        }
        if (fp_set) {
            st.fp_known = fp_new.has_value() && *fp_new >= INT32_MIN && *fp_new <= INT32_MAX;
            st.fp_off = st.fp_known ? static_cast<int32_t>(*fp_new) : 0;
        } else if ((killed & cx.fp_mask).any() || fp_writeback) {
            st.fp_known = false;
            st.fp_off = 0;
        }

        // 8. Memory below the live stack (minus the red zone) is no longer protected.
        if (st.tracked()) drop_below(st, int64_t{st.depth} - abi.red_zone);
    }

    void verify_func(const MirFunc<Arch>& fn, DiagEngine& diag) {
        ensure_effects_cache(fn);

        FuncCtx cx;
        cx.abi = &gen::abi_desc(fn.abi);
        cx.sp_mask = Arch::reg_unit_mask(Arch::kStackPtr);
        cx.fp_mask = Arch::reg_unit_mask(Arch::kFramePtr);

        StackState entry;
        entry.valid = true;
        for (uint8_t i = 0; i < cx.abi->callee_saved_count && cx.cs_count < cx.cs_reg.size(); ++i) {
            const auto r = static_cast<Reg>(cx.abi->callee_saved[i]);
            if (r == Arch::kStackPtr) continue;
            const int ri = root_index(r);
            cx.cs_reg[cx.cs_count] = r;
            cx.cs_root[cx.cs_count] = static_cast<int8_t>(ri);
            ++cx.cs_count;
            if (ri >= 0) entry.regs[static_cast<std::size_t>(ri)] = cx.cs_count;  // 1 + index
        }

        auto transfer_block = [&](BlockId bid, const StackState& in_st) -> StackState {
            StackState st = in_st;
            const auto& insts = fn.blocks[bid.raw].insts;
            for (std::size_t ii = 0; ii < insts.size(); ++ii) {
                transfer(fn, cx, bid.raw, ii, insts[ii], st, nullptr);
            }
            return st;
        };

        auto join = [](const StackState& a, const StackState& b) noexcept -> StackState {
            if (!a.valid) return b;
            if (!b.valid) return a;
            StackState r = a;
            r.dynamic = a.dynamic || b.dynamic;
            r.conflict = a.conflict || b.conflict || (!r.dynamic && a.depth != b.depth);
            r.fp_known = a.fp_known && b.fp_known && a.fp_off == b.fp_off;
            if (!r.fp_known) r.fp_off = 0;
            for (std::size_t i = 0; i < kMaxRoots; ++i) {
                if (a.regs[i] != b.regs[i]) r.regs[i] = kUnknown;
            }
            // Cells: keep only slots holding the same value on both paths.
            clear_cells(r);
            std::size_t i = 0;
            std::size_t j = 0;
            while (i < a.ncells && j < b.ncells) {
                if (a.cells[i].off < b.cells[j].off) {
                    ++i;
                } else if (b.cells[j].off < a.cells[i].off) {
                    ++j;
                } else {
                    if (a.cells[i].val == b.cells[j].val) r.cells[r.ncells++] = a.cells[i];
                    ++i;
                    ++j;
                }
            }
            return r;
        };

        StackState bottom;
        auto df = solve_forward<Arch>(fn, entry, bottom, transfer_block, join);
        const auto& reach = get_reachable(fn);

        bool reported_merge = false;
        for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!reach[bi]) continue;
            const auto& blk = fn.blocks[bi];
            if (df.in[bi].conflict && !reported_merge) {
                SourceSpan sp = blk.insts.empty() ? fn.span : blk.insts[0].span;
                diag.error(gen::diag_id(gen::DiagCode::E0401), sp,
                           std::format("inconsistent stack depth at merge block '{}' in '{}'",
                                       blk.label, fn.name));
                reported_merge = true;
            }
            StackState st = df.in[bi];
            for (std::size_t ii = 0; ii < blk.insts.size(); ++ii) {
                transfer(fn, cx, bi, ii, blk.insts[ii], st, &diag);
            }
        }
    }
};

}  // namespace aw::mir
