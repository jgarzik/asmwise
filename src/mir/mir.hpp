#pragma once

#include "abi_tables.hpp"
#include "arch/concept.hpp"
#include "core/handles.hpp"
#include "core/intern.hpp"
#include "core/source.hpp"
#include "sema/hir.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace aw::mir {

struct BlockTag {};
struct InstTag {};
struct VRegTag {};

using BlockId = Id<BlockTag>;
using InstId = Id<InstTag>;
using VRegId = Id<VRegTag>;

inline constexpr uint16_t kNoId = 0xFFFFu;

// Zero-allocation inline operand list (max 4 operands covers 100% of x86-64 & AArch64 ISA).
template <typename T, std::size_t Cap = 4>
class SmallOps {
    static_assert(Cap <= 255, "SmallOps capacity must fit in uint8_t");
public:
    static constexpr std::size_t kCapacity = Cap;

    constexpr SmallOps() noexcept = default;
    constexpr SmallOps(std::initializer_list<T> init) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        assert(init.size() <= Cap);
        for (const auto& v : init) data_[len_++] = v;
    }
    constexpr SmallOps& operator=(std::initializer_list<T> init) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        assert(init.size() <= Cap);
        len_ = 0;
        for (const auto& v : init) data_[len_++] = v;
        return *this;
    }

    constexpr void push_back(const T& v) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        assert(std::size_t{len_} < Cap);
        data_[len_++] = v;
    }
    constexpr void push_back(T&& v) noexcept(std::is_nothrow_move_assignable_v<T>) {
        assert(std::size_t{len_} < Cap);
        data_[len_++] = std::move(v);
    }
    constexpr void clear() noexcept { len_ = 0; }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return len_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return len_ == 0; }
    [[nodiscard]] constexpr T* data() noexcept { return data_.data(); }
    [[nodiscard]] constexpr const T* data() const noexcept { return data_.data(); }
    [[nodiscard]] constexpr T* begin() noexcept { return data_.data(); }
    [[nodiscard]] constexpr T* end() noexcept { return data_.data() + len_; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return data_.data(); }
    [[nodiscard]] constexpr const T* end() const noexcept { return data_.data() + len_; }
    [[nodiscard]] constexpr T& operator[](std::size_t i) noexcept {
        assert(i < len_);
        return data_[i];
    }
    [[nodiscard]] constexpr const T& operator[](std::size_t i) const noexcept {
        assert(i < len_);
        return data_[i];
    }

private:
    std::array<T, Cap> data_{};
    uint8_t len_ = 0;
};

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
    std::string_view symbol{};
};

template <arch::TargetArch Arch>
struct MemOp {
    int64_t disp = 0;
    std::string_view symbol{};
    std::optional<typename Arch::Reg> base;
    std::optional<typename Arch::Reg> index;
    std::optional<VRegId> base_vreg;
    uint16_t local_idx = kNoId;        // index into MirFunc::locals (if stack local)
    uint16_t field_guard_id = kNoId;   // index into MirFunc::lock_names (if guarded(mutex) field)
    uint8_t scale = 1;
    uint8_t width_bytes = 0;           // 0 = inferred, 1/2/4/8 = explicit or typed field width
    uint8_t typed_field_bytes = 0;
    bool rip_rel = false;
    bool pre_index = false;
    bool post_index = false;
    bool field_is_atomic = false;
};

struct LabelOp {
    std::string_view name{};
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

// Semantic metadata attached to call instructions (stored out-of-line in MirFunc::call_metas).
struct CallMeta {
    bool is_typed_call = false;
    std::string callee;
    gen::AbiKind callee_abi = gen::AbiKind::sysv64;
    bool must_check = false;
    bool ignore_result = false;
    bool returns_owned = false;
    bool consumes_arg0 = false;
    std::string_view fails_kind{};  // "eq0", "lt0", "eq_neg1", "carry"
    uint16_t acquires_lock_id = kNoId;
    uint16_t releases_lock_id = kNoId;
    uint16_t requires_lock_id = kNoId;
    arch::UnitMask clobber_mask{};
    arch::FlagMask clobber_flags = 0;
};

// Compact, trivially copyable & trivially destructible MIR instruction (zero heap allocs!).
template <arch::TargetArch Arch>
struct MirInst {
    std::string_view mnemonic{};
    SmallOps<MirOperand<Arch>, 4> ops;
    SourceSpan span{};

    // Out-of-line call contract metadata (pointer-stable inside MirFunc::call_metas)
    const CallMeta* call_meta = nullptr;

    // Compact verification annotations
    std::string_view use_binding{};  // named `reg` binding read (for E0501 diagnostics)
    arch::UnitMask extra_clobbers{}; // extra clobbers (e.g. from expanded semantic macro)
    CfiOp cfi{};
    uint16_t flag_out_id = kNoId;    // dense index into MirFunc::flag_names
    uint16_t flag_in_id = kNoId;     // dense index into MirFunc::flag_names
    int16_t required_tag_val = -1;
    uint8_t unchecked_mask = CHK_NONE;
    arch::FlagMask extra_flag_clobbers = 0;
    bool is_raw_asm = false;
    bool in_optimize = false;
    bool is_pseudo_atomic = false;
    bool marks_owned_def = false;
    bool marks_owned_consume = false;
    bool requires_refined_tag = false;
};

template <arch::TargetArch Arch>
struct MirBlock {
    BlockId id = BlockId::invalid();
    std::string_view label{};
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
    uint16_t acquires_lock_id = kNoId;
    uint16_t releases_lock_id = kNoId;
    uint16_t requires_lock_id = kNoId;
    arch::UnitMask entry_live_units{};
    arch::UnitMask pinned_units{};
    std::vector<std::string> allowed_exits;
    std::vector<VRegDesc> vregs;
    std::vector<LocalSlot> locals;
    std::vector<MirBlock<Arch>> blocks;
    SourceSpan span{};

    // Out-of-line call metadata (pointer-stable across MirFunc moves!)
    std::unique_ptr<std::deque<CallMeta>> call_metas;

    // Per-function dense name tables for flags & locks (O(1) integer indexing in verifiers!)
    std::vector<std::string_view> flag_names;
    std::vector<std::string_view> lock_names;

    // Function-level feature flags enabling O(1) pass skips when a feature is unused.
    bool has_flag_handles = false;
    bool has_locks_or_atomics = false;
    bool has_ownership = false;
    bool has_must_check = false;
    bool has_refinement = false;
    bool has_optimize_blocks = false;

    // Cached CFG / reachability / RPO / per-instruction InstEffects (mutable so const verifier
    // passes can populate/read them lazily without recomputing 20+ times!).
    mutable std::vector<uint8_t> reachable;
    mutable std::vector<uint32_t> rpo;
    mutable std::vector<uint32_t> block_inst_base;
    mutable std::vector<arch::InstEffects> cached_effects;
    mutable bool cfg_valid = false;
    mutable bool effects_valid = false;

    const CallMeta* add_call_meta(CallMeta cm) {
        if (!call_metas) call_metas = std::make_unique<std::deque<CallMeta>>();
        call_metas->push_back(std::move(cm));
        return &call_metas->back();
    }

    uint16_t intern_flag(std::string_view name) {
        for (uint16_t i = 0; i < static_cast<uint16_t>(flag_names.size()); ++i) {
            if (flag_names[i] == name) return i;
        }
        uint16_t id = static_cast<uint16_t>(flag_names.size());
        flag_names.push_back(name);
        has_flag_handles = true;
        return id;
    }

    [[nodiscard]] uint16_t find_flag(std::string_view name) const noexcept {
        for (uint16_t i = 0; i < static_cast<uint16_t>(flag_names.size()); ++i) {
            if (flag_names[i] == name) return i;
        }
        return kNoId;
    }

    uint16_t intern_lock(std::string_view name) {
        if (name.empty()) return kNoId;
        for (uint16_t i = 0; i < static_cast<uint16_t>(lock_names.size()); ++i) {
            if (lock_names[i] == name) return i;
        }
        uint16_t id = static_cast<uint16_t>(lock_names.size());
        lock_names.push_back(name);
        has_locks_or_atomics = true;
        return id;
    }

    BlockId add_block(std::string_view lbl, bool cold = false) {
        BlockId id{static_cast<uint32_t>(blocks.size())};
        MirBlock<Arch> b;
        b.id = id;
        b.label = lbl;
        b.is_cold = cold;
        blocks.push_back(std::move(b));
        cfg_valid = false;
        effects_valid = false;
        return id;
    }

    [[nodiscard]] BlockId find_block(std::string_view lbl) const noexcept {
        for (const auto& b : blocks) {
            if (b.label == lbl) return b.id;
        }
        return BlockId::invalid();
    }

    [[nodiscard]] const arch::InstEffects& effect(std::size_t bi, std::size_t ii) const noexcept {
        return cached_effects[block_inst_base[bi] + ii];
    }

    void invalidate_analysis() noexcept {
        cfg_valid = false;
        effects_valid = false;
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
    // Pointer-stable string interner backing synthesized MIR labels/names across module moves.
    std::unique_ptr<StringInterner> strings = std::make_unique<StringInterner>();
    std::vector<MirDataItem> data_items;
    std::vector<MirFunc<Arch>> functions;

    std::string_view intern_str(std::string_view sv) {
        if (!strings) strings = std::make_unique<StringInterner>();
        return strings->view(strings->intern(sv));
    }
};

}  // namespace aw::mir
