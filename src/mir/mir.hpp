#pragma once

#include "abi_tables.hpp"
#include "arch/concept.hpp"
#include "core/handles.hpp"
#include "core/source.hpp"
#include "sema/hir.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace aw::mir {

struct BlockTag {};
struct InstTag {};
struct VRegTag {};

using BlockId = Id<BlockTag>;
using InstId = Id<InstTag>;
using VRegId = Id<VRegTag>;

// Granular unchecked check bitmask (matches `unchecked(stack, liveness, flags, locks, ownership)`)
enum CheckBit : uint8_t {
    CHK_NONE      = 0,
    CHK_STACK     = 1u << 0,
    CHK_LIVENESS  = 1u << 1,
    CHK_FLAGS     = 1u << 2,
    CHK_LOCKS     = 1u << 3,
    CHK_OWNERSHIP = 1u << 4,
    CHK_RESULTS   = 1u << 5,
    CHK_REFINE    = 1u << 6,
    CHK_ALL       = 0x7Fu,
};

[[nodiscard]] inline uint8_t parse_unchecked_list(const std::vector<std::string>& names) noexcept {
    if (names.empty()) return CHK_ALL;
    uint8_t m = 0;
    for (const auto& s : names) {
        if (s == "stack") m |= CHK_STACK;
        else if (s == "liveness") m |= CHK_LIVENESS;
        else if (s == "flags") m |= CHK_FLAGS;
        else if (s == "locks") m |= CHK_LOCKS;
        else if (s == "ownership") m |= CHK_OWNERSHIP;
        else if (s == "results") m |= CHK_RESULTS;
        else if (s == "refinement") m |= CHK_REFINE;
        else if (s == "all") m |= CHK_ALL;
    }
    return m;
}

template <arch::TargetArch Arch>
struct PhysRegOp {
    typename Arch::Reg reg;
};

struct VRegOp {
    VRegId id;
    uint16_t bits = 64;
};

struct ImmOp {
    int64_t value = 0;
    std::string symbol;
};

template <arch::TargetArch Arch>
struct MemOp {
    std::optional<typename Arch::Reg> base;
    std::optional<VRegId> base_vreg;
    std::optional<typename Arch::Reg> index;
    uint8_t scale = 1;
    int64_t disp = 0;
    std::string symbol;
    bool rip_rel = false;
    uint8_t width_bytes = 0;  // 0 = inferred, 1/2/4/8 = explicit or typed field width
    bool pre_index = false;
    bool post_index = false;
    // Semantic metadata for Phases 2/6 verifiers:
    std::string local_name;     // stack local variable if referencing a local
    std::string field_guard;    // required lock name if accessing guarded(mutex) field
    bool field_is_atomic = false;
    uint8_t typed_field_bytes = 0;
};

struct LabelOp {
    std::string name;
    BlockId target = BlockId::invalid();
};

struct ShiftOp {
    uint8_t kind = 0;    // 0=lsl, 1=lsr, 2=asr
    uint8_t amount = 0;
};

struct CondOp {
    uint8_t code = 0;  // ARM64 condition code 0..13
};

template <arch::TargetArch Arch>
using MirOperand = std::variant<
    PhysRegOp<Arch>, VRegOp, ImmOp, MemOp<Arch>, LabelOp, ShiftOp, CondOp
>;

// Unwind / CFI operation recorded alongside machine instructions
enum class CfiKind : uint8_t {
    None = 0,
    DefCfaOffset,   // imm = new CFA offset from SP
    DefCfaRegister, // reg = new CFA register (e.g. RBP / X29)
    OffsetReg,      // reg saved at CFA + imm
    RestoreReg,     // reg restored
    EndProlog,      // marks end of prologue for Win64 SEH
    AllocStack,     // imm = bytes allocated on SP
    PushReg,        // reg pushed (x86_64)
};

struct CfiOp {
    CfiKind kind = CfiKind::None;
    uint16_t dwarf_reg = 0;
    uint16_t seh_reg = 0;
    int32_t offset = 0;
    bool end_prolog = false;
};

// Semantic metadata attached to call / ownership / lock / refinement instructions
struct CallMeta {
    bool is_typed_call = false;
    std::string callee;
    gen::AbiKind callee_abi = gen::AbiKind::sysv64;
    bool must_check = false;
    bool ignore_result = false;
    bool returns_owned = false;
    bool consumes_arg0 = false;
    std::string fails_kind;  // "eq0", "lt0", "eq_neg1", "carry"
    std::string acquires_lock;
    std::string releases_lock;
    std::string requires_lock;
    arch::UnitMask clobber_mask{};
    arch::FlagMask clobber_flags = 0;
};

template <arch::TargetArch Arch>
struct MirInst {
    std::string mnemonic;
    std::vector<MirOperand<Arch>> ops;
    SourceSpan span{};

    // Static verification annotations
    std::string flag_out;       // `-> handle`
    std::string flag_in;        // `je handle, .lbl`
    std::string def_binding;    // named `reg` binding written/established
    std::string use_binding;    // named `reg` binding read
    uint8_t unchecked_mask = CHK_NONE;
    bool is_raw_asm = false;
    bool in_optimize = false;
    bool is_pseudo_atomic = false;
    bool marks_owned_def = false;
    bool marks_owned_consume = false;
    bool requires_refined_tag = false;
    int64_t required_tag_val = -1;
    std::string refined_var;

    // Extra clobbers (e.g. from expanded semantic macro)
    arch::UnitMask extra_clobbers{};
    arch::FlagMask extra_flag_clobbers = 0;

    // Optional call contract & unwind metadata
    std::optional<CallMeta> call_meta;
    CfiOp cfi{};
};

template <arch::TargetArch Arch>
struct MirBlock {
    BlockId id = BlockId::invalid();
    std::string label;
    bool is_cold = false;
    std::vector<MirInst<Arch>> insts;
    std::vector<BlockId> succs;
    std::vector<BlockId> preds;
};

struct VRegDesc {
    VRegId id = VRegId::invalid();
    std::string name;
    fe::AutoRegClass reg_class = fe::AutoRegClass::Any;
    arch::UnitMask excluded_units{};
    uint16_t assigned_phys = 0xFFFF;
    SourceSpan span{};
};

struct LocalSlot {
    std::string name;
    sema::TypeId type = sema::TypeId::invalid();
    int32_t rbp_offset = 0;  // negative offset from frame pointer (or positive from SP)
    uint32_t size = 0;
    uint32_t align = 1;
    SourceSpan span{};
};

template <arch::TargetArch Arch>
struct MirFunc {
    std::string name;
    bool is_pub = false;
    bool is_extern = false;
    bool is_handler = false;
    std::string context_name;
    gen::AbiKind abi = gen::AbiKind::sysv64;
    fe::FrameMode frame = fe::FrameMode::None;
    bool optimize = false;
    uint8_t unchecked_mask = CHK_NONE;
    uint32_t frame_size = 0;
    bool returns_owned = false;
    std::string acquires_lock;
    std::string releases_lock;
    std::string requires_lock;
    arch::UnitMask entry_live_units{};
    arch::UnitMask pinned_units{};
    std::vector<std::string> allowed_exits;
    std::vector<VRegDesc> vregs;
    std::vector<LocalSlot> locals;
    std::vector<MirBlock<Arch>> blocks;
    SourceSpan span{};

    BlockId add_block(std::string lbl, bool cold = false) {
        BlockId id{static_cast<uint32_t>(blocks.size())};
        MirBlock<Arch> b;
        b.id = id;
        b.label = std::move(lbl);
        b.is_cold = cold;
        blocks.push_back(std::move(b));
        return id;
    }

    [[nodiscard]] BlockId find_block(std::string_view lbl) const noexcept {
        for (const auto& b : blocks) {
            if (b.label == lbl) return b.id;
        }
        return BlockId::invalid();
    }
};

struct MirDataItem {
    std::string name;
    std::string section;
    bool is_pub = false;
    bool is_mut = false;
    uint32_t align = 8;
    std::vector<uint8_t> bytes;
    std::vector<sema::StaticReloc> relocs;
    SourceSpan span{};
};

template <arch::TargetArch Arch>
struct MirModule {
    sema::TargetEnv target;
    std::vector<MirDataItem> data_items;
    std::vector<MirFunc<Arch>> functions;
};

}  // namespace aw::mir
