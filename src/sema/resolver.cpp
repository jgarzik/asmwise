#include "sema/resolver.hpp"

#include "core/bits.hpp"
#include "core/overloaded.hpp"
#include "diag_table.hpp"
#include "sema/comptime.hpp"
#include "sema/macro_expand.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>

namespace aw::sema {

namespace {
void write_le(std::vector<uint8_t>& buf, uint64_t off, uint64_t val, uint64_t nbytes) {
    for (uint64_t i = 0; i < nbytes && off + i < buf.size(); ++i) {
        buf[off + i] = static_cast<uint8_t>((val >> (i * 8)) & 0xFFu);
    }
}
}  // namespace

Resolver::Resolver(fe::AstContext& ast, StringInterner& interner, DiagEngine& diag,
                   TargetEnv target)
    : ast_(ast), interner_(interner), diag_(diag), target_(std::move(target)) {}

void Resolver::collect_module_decls(const fe::ModuleLoader& loader, uint32_t mod_idx, bool is_root,
                                    std::vector<bool>& visited,
                                    std::vector<fe::DeclId>& active_decls) {
    if (visited[mod_idx]) return;
    visited[mod_idx] = true;
    const auto& mod = loader.modules()[mod_idx];

    for (uint32_t dep : mod.imported_module_indices) {
        collect_module_decls(loader, dep, false, visited, active_decls);
    }

    for (fe::DeclId did : mod.decls) {
        if (is_root) {
            active_decls.push_back(did);
            continue;
        }
        // Only import `pub` declarations from imported modules (and extern fn signatures).
        bool exported = match(
            ast_.decls[did].kind,
            [](const fe::ConstDecl& d) { return d.is_pub; },
            [](const fe::StructDecl& d) { return d.is_pub; },
            [](const fe::EnumDecl& d) { return d.is_pub; },
            [](const fe::BitstructDecl& d) { return d.is_pub; },
            [](const fe::ContextDecl& d) { return d.is_pub; },
            [](const fe::MacroDecl& d) { return d.is_pub; },
            [](const fe::FnDecl& d) { return d.is_pub || d.is_extern; },
            [](const fe::StaticDecl& d) { return d.is_pub; },
            [](const auto&) { return false; });
        if (exported) active_decls.push_back(did);
    }
}

void Resolver::resolve_enum(const fe::EnumDecl& ed, SourceSpan span, HirModule& hir) {
    ComptimeEval ct(ast_, hir, diag_);
    TypeId backing = ed.backing.is_valid() ? ct.resolve_type_expr(ed.backing, hir.types)
                                           : hir.types.ty_u32;
    EnumType et;
    et.name = std::string(ed.name);
    et.backing = backing;
    et.size = hir.types.size_of(backing);
    et.align = hir.types.align_of(backing);

    int64_t next_val = 0;
    for (const auto& v : ed.variants) {
        if (v.value.is_valid()) {
            auto ev = ct.eval_int(v.value);
            if (ev.has_value()) next_val = *ev;
        }
        et.variants.push_back(EnumItem{std::string(v.name), next_val});
        // Also export variant name as a compile-time constant for ergonomic match/imm usage.
        hir.consts[std::string(v.name)] = next_val;
        ++next_val;
    }
    if (hir.types.lookup_named(ed.name).is_valid()) {
        diag_.error(gen::diag_id(gen::DiagCode::E0201), span,
                    std::format("duplicate type declaration '{}'", ed.name));
        return;
    }
    hir.types.add_named(std::string(ed.name), TypeNode{std::move(et)});
}

void Resolver::resolve_bitstruct(const fe::BitstructDecl& bd, SourceSpan span, HirModule& hir) {
    ComptimeEval ct(ast_, hir, diag_);
    TypeId backing = ct.resolve_type_expr(bd.backing, hir.types);
    uint64_t bsize = hir.types.size_of(backing);
    uint64_t total_bits = bsize * 8;
    if (total_bits == 0 || total_bits > 64) {
        diag_.error(gen::diag_id(gen::DiagCode::E0206), span,
                    std::format("bitstruct '{}' backing type must be 1..8 bytes (got {} bytes)",
                                bd.name, bsize));
        return;
    }

    BitstructType bt;
    bt.name = std::string(bd.name);
    bt.backing = backing;
    bt.size = bsize;
    bt.align = hir.types.align_of(backing);

    uint64_t used_mask = 0;
    for (const auto& f : bd.fields) {
        auto w_res = ct.eval_int(f.width);
        auto o_res = ct.eval_int(f.bit_offset);
        if (!w_res.has_value() || !o_res.has_value()) continue;
        if (*w_res <= 0 || *o_res < 0 ||
            *w_res > static_cast<int64_t>(total_bits) ||
            *o_res > static_cast<int64_t>(total_bits) - *w_res) {
            diag_.error(gen::diag_id(gen::DiagCode::E0206), f.span,
                        std::format("bitfield '{}' ({} bits @ {}) exceeds {}-bit backing type",
                                    f.name, *w_res, *o_res, total_bits));
            continue;
        }
        uint32_t w = static_cast<uint32_t>(*w_res);
        uint32_t off = static_cast<uint32_t>(*o_res);
        uint64_t raw_mask = (w == 64) ? ~uint64_t{0} : ((uint64_t{1} << w) - 1);
        uint64_t shifted = raw_mask << off;
        if ((used_mask & shifted) != 0) {
            diag_.error(gen::diag_id(gen::DiagCode::E0206), f.span,
                        std::format("bitfield '{}' overlaps an earlier bitfield in '{}'",
                                    f.name, bd.name));
        }
        used_mask |= shifted;
        bt.fields.push_back(BitFieldLayout{std::string(f.name), w, off, shifted});
    }
    if (hir.types.lookup_named(bd.name).is_valid()) {
        diag_.error(gen::diag_id(gen::DiagCode::E0201), span,
                    std::format("duplicate type declaration '{}'", bd.name));
        return;
    }
    hir.types.add_named(std::string(bd.name), TypeNode{std::move(bt)});
}

void Resolver::resolve_struct(const fe::StructDecl& sd, SourceSpan span, HirModule& hir) {
    ComptimeEval ct(ast_, hir, diag_);
    StructType st;
    st.name = std::string(sd.name);
    st.is_union = sd.is_union;
    st.layout = sd.layout;

    uint64_t cursor = 0;
    uint64_t max_align = 1;
    uint64_t max_end = 0;

    for (const auto& f : sd.fields) {
        TypeId fty = ct.resolve_type_expr(f.type, hir.types);
        if (!fty.is_valid()) continue;
        uint64_t fsize = hir.types.size_of(fty);
        uint64_t falign = (sd.layout == fe::LayoutKind::Packed) ? 1 : hir.types.align_of(fty);
        uint64_t offset = 0;

        if (sd.is_union) {
            offset = 0;
        } else if (f.explicit_offset.is_valid()) {
            auto eo = ct.eval_int(f.explicit_offset);
            if (eo.has_value()) {
                if (*eo < 0) {
                    diag_.error(gen::diag_id(gen::DiagCode::E0202), f.span,
                                std::format("negative explicit offset on field '{}'", f.name));
                } else {
                    offset = static_cast<uint64_t>(*eo);
                }
            }
            // Check overlap against previously placed fields
            for (const auto& prev : st.fields) {
                if (fsize > 0 && prev.size > 0 &&
                    offset < prev.offset + prev.size && prev.offset < offset + fsize) {
                    diag_.error(gen::diag_id(gen::DiagCode::E0202), f.span,
                                std::format("field '{}' (@ {}) overlaps field '{}' (@ {}..{})",
                                            f.name, offset, prev.name, prev.offset,
                                            prev.offset + prev.size));
                }
            }
            cursor = std::max(cursor, offset + fsize);
        } else {
            if (sd.layout == fe::LayoutKind::Explicit) {
                diag_.error(gen::diag_id(gen::DiagCode::E0202), f.span,
                            std::format("struct '{}' has layout(explicit) but field '{}' omits '@ offset'",
                                        sd.name, f.name));
            }
            offset = align_up(cursor, falign);
            cursor = offset + fsize;
        }

        max_align = std::max(max_align, falign);
        max_end = std::max(max_end, offset + fsize);

        if (st.find_field(f.name) != nullptr) {
            diag_.error(gen::diag_id(gen::DiagCode::E0201), f.span,
                        std::format("duplicate field '{}' in struct '{}'", f.name, sd.name));
            continue;
        }
        st.fields.push_back(FieldLayout{
            std::string(f.name), fty, offset, fsize, falign, std::string(f.guarded_by), f.span,
        });
    }

    if (sd.align_expr.is_valid()) {
        auto ae = ct.eval_int(sd.align_expr);
        if (ae.has_value()) {
            if (*ae <= 0 || !std::has_single_bit(static_cast<uint64_t>(*ae))) {
                diag_.error(gen::diag_id(gen::DiagCode::E0202), span,
                            std::format("struct '{}' align({}) must be a positive power of two",
                                        sd.name, *ae));
            } else {
                max_align = std::max(max_align, static_cast<uint64_t>(*ae));
            }
        }
    }
    st.align = max_align;
    st.size = (sd.layout == fe::LayoutKind::Packed) ? max_end : align_up(max_end, max_align);

    if (hir.types.lookup_named(sd.name).is_valid()) {
        diag_.error(gen::diag_id(gen::DiagCode::E0201), span,
                    std::format("duplicate type declaration '{}'", sd.name));
        return;
    }
    hir.types.add_named(std::string(sd.name), TypeNode{std::move(st)});
}

void Resolver::materialize_init(fe::ExprId init_expr, TypeId ty, uint64_t base_offset,
                                HirStatic& out_static, const HirModule& hir) {
    if (!init_expr.is_valid() || !ty.is_valid()) return;
    ComptimeEval ct(ast_, hir, diag_);
    const auto& node = ast_.exprs[init_expr];

    // Address-of symbol `&sym` -> record relocation!
    if (auto* un = std::get_if<fe::UnaryExpr>(&node.kind);
        un && un->op == fe::UnaryOp::AddrOf) {
        if (auto* id = std::get_if<fe::IdentExpr>(&ast_.exprs[un->operand].kind)) {
            uint64_t sz = hir.types.size_of(ty);
            out_static.relocs.push_back(StaticReloc{
                base_offset, static_cast<uint32_t>(sz), std::string(id->name), 0,
            });
            return;
        }
    }

    // String literal for byte array / ptr (unescape \n, \r, \t, \0, \\, \", \', \xHH)
    if (auto* str = std::get_if<fe::StringLitExpr>(&node.kind)) {
        std::size_t dst = base_offset;
        for (std::size_t i = 0; i < str->text.size() && dst < out_static.data.size(); ++i) {
            char c = str->text[i];
            if (c == '\\' && i + 1 < str->text.size()) {
                char n = str->text[++i];
                switch (n) {
                    case 'n': c = '\n'; break;
                    case 'r': c = '\r'; break;
                    case 't': c = '\t'; break;
                    case '0': c = '\0'; break;
                    case '\\': c = '\\'; break;
                    case '"': c = '"'; break;
                    case '\'': c = '\''; break;
                    case 'x': {
                        auto hex_val = [](char ch) -> int {
                            if (ch >= '0' && ch <= '9') return ch - '0';
                            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                            return -1;
                        };
                        if (i + 2 < str->text.size()) {
                            int hi = hex_val(str->text[i + 1]);
                            int lo = hex_val(str->text[i + 2]);
                            if (hi >= 0 && lo >= 0) {
                                c = static_cast<char>((hi << 4) | lo);
                                i += 2;
                            } else {
                                c = n;
                            }
                        } else {
                            c = n;
                        }
                        break;
                    }
                    default: c = n; break;
                }
            }
            out_static.data[dst++] = static_cast<uint8_t>(c);
        }
        return;
    }

    // Aggregate initializer `{ ... }`
    if (auto* agg = std::get_if<fe::AggregateInitExpr>(&node.kind)) {
        if (auto* st = std::get_if<StructType>(&hir.types.get(ty).kind)) {
            std::vector<bool> seen(st->fields.size(), false);
            for (const auto& f : agg->fields) {
                const FieldLayout* fl = st->find_field(f.field_name);
                if (!fl) {
                    diag_.error(gen::diag_id(gen::DiagCode::E0205), f.span,
                                std::format("unknown field '{}' in initializer for '{}'",
                                            f.field_name, st->name));
                    continue;
                }
                std::size_t idx = static_cast<std::size_t>(fl - st->fields.data());
                if (seen[idx]) {
                    diag_.error(gen::diag_id(gen::DiagCode::E0205), f.span,
                                std::format("duplicate initializer for field '{}'", f.field_name));
                    continue;
                }
                seen[idx] = true;
                materialize_init(f.value, fl->type, base_offset + fl->offset, out_static, hir);
            }
            if (!agg->has_default) {
                for (std::size_t i = 0; i < st->fields.size(); ++i) {
                    if (!seen[i]) {
                        diag_.error(
                            gen::diag_id(gen::DiagCode::E0205), node.span,
                            std::format("missing initializer for field '{}' in '{}' (add '..zero' to zero-fill)",
                                        st->fields[i].name, st->name));
                    }
                }
            }
            return;
        }

        if (auto* arr = std::get_if<ArrayType>(&hir.types.get(ty).kind)) {
            uint64_t esz = hir.types.size_of(arr->elem);
            std::vector<bool> seen(arr->length, false);
            uint64_t pos_idx = 0;
            for (const auto& f : agg->fields) {
                uint64_t idx = pos_idx++;
                if (f.index_expr.is_valid()) {
                    auto iv = ct.eval_int(f.index_expr);
                    if (!iv.has_value() || *iv < 0 || static_cast<uint64_t>(*iv) >= arr->length) {
                        diag_.error(gen::diag_id(gen::DiagCode::E0205), f.span,
                                    "array/dispatch table index out of bounds");
                        continue;
                    }
                    idx = static_cast<uint64_t>(*iv);
                } else if (!f.field_name.empty()) {
                    auto it = hir.consts.find(std::string(f.field_name));
                    if (it == hir.consts.end() || it->second < 0 ||
                        static_cast<uint64_t>(it->second) >= arr->length) {
                        diag_.error(gen::diag_id(gen::DiagCode::E0205), f.span,
                                    std::format("unknown or out-of-bounds index constant '{}'",
                                                f.field_name));
                        continue;
                    }
                    idx = static_cast<uint64_t>(it->second);
                } else if (idx >= arr->length) {
                    diag_.error(gen::diag_id(gen::DiagCode::E0205), f.span,
                                "too many elements in array initializer");
                    continue;
                }
                if (seen[idx]) {
                    diag_.error(gen::diag_id(gen::DiagCode::E0205), f.span,
                                std::format("duplicate array initializer at index {}", idx));
                    continue;
                }
                seen[idx] = true;
                materialize_init(f.value, arr->elem, base_offset + idx * esz, out_static, hir);
            }
            if (agg->has_default && !agg->default_zero && agg->default_expr.is_valid()) {
                for (uint64_t i = 0; i < arr->length; ++i) {
                    if (!seen[i]) {
                        materialize_init(agg->default_expr, arr->elem, base_offset + i * esz,
                                         out_static, hir);
                    }
                }
            }
            return;
        }
        diag_.error(gen::diag_id(gen::DiagCode::E0205), node.span,
                    "aggregate initializer used for non-aggregate type");
        return;
    }

    // Scalar integer / null constant
    auto val = ct.eval_int(init_expr);
    if (val.has_value()) {
        write_le(out_static.data, base_offset, static_cast<uint64_t>(*val), hir.types.size_of(ty));
    }
}

void Resolver::resolve_static(const fe::StaticDecl& sd, SourceSpan span, HirModule& hir) {
    ComptimeEval ct(ast_, hir, diag_);
    TypeId ty = ct.resolve_type_expr(sd.type, hir.types);
    if (!ty.is_valid()) return;

    HirStatic hs;
    hs.is_pub = sd.is_pub;
    hs.is_mut = sd.is_mut;
    hs.name = std::string(sd.name);
    hs.type = ty;
    hs.section = sd.section.empty() ? (sd.is_mut ? ".data" : ".rodata") : std::string(sd.section);
    hs.data.assign(hir.types.size_of(ty), 0);
    hs.span = span;

    materialize_init(sd.init, ty, 0, hs, hir);
    hir.statics.push_back(std::move(hs));
}

void Resolver::resolve_context(const fe::ContextDecl& cd, SourceSpan span, HirModule& hir) {
    ComptimeEval ct(ast_, hir, diag_);
    HirContext hc;
    hc.name = std::string(cd.name);
    hc.entry_kind = cd.entry_kind.empty() ? "jump" : std::string(cd.entry_kind);
    hc.stack_alignment = cd.stack_alignment;
    hc.span = span;
    for (const auto& b : cd.bindings) {
        TypeId bty = ct.resolve_type_expr(b.type, hir.types);
        hc.bindings.push_back(HirContextBinding{
            std::string(b.name), bty, std::string(b.reg), b.is_pinned,
        });
    }
    for (auto s : cd.scratch) hc.scratch.emplace_back(s);
    for (auto e : cd.exits) hc.exits.emplace_back(e);
    hir.contexts[hc.name] = std::move(hc);
}

void Resolver::resolve_fn(const fe::FnDecl& fd, SourceSpan span, HirModule& hir) {
    ComptimeEval ct(ast_, hir, diag_);
    HirFn hf;
    hf.is_pub = fd.is_pub;
    hf.is_extern = fd.is_extern;
    hf.name = std::string(fd.name);
    hf.frame = fd.frame;
    hf.fails_pred = fd.fails_pred;
    hf.must_check = fd.must_check;
    hf.optimize = fd.optimize;
    hf.acquires_lock = std::string(fd.acquires_lock);
    hf.releases_lock = std::string(fd.releases_lock);
    hf.requires_lock = std::string(fd.requires_lock);
    hf.has_body = fd.has_body;
    hf.span = span;

    if (fd.abi.empty()) {
        hf.abi = target_.default_abi;
    } else {
        auto parsed = gen::parse_abi(fd.abi);
        if (!parsed.has_value() || gen::abi_desc(*parsed).arch != target_.arch) {
            diag_.error(gen::diag_id(gen::DiagCode::E0400), span,
                        std::format("ABI '{}' is unknown or incompatible with target arch", fd.abi));
            hf.abi = target_.default_abi;
        } else {
            hf.abi = *parsed;
        }
    }

    for (const auto& p : fd.params) {
        TypeId pty = ct.resolve_type_expr(p.type, hir.types);
        hf.params.push_back(HirParam{std::string(p.name), pty, std::string(p.reg), p.span});
    }
    hf.ret_type = fd.ret_type.is_valid() ? ct.resolve_type_expr(fd.ret_type, hir.types)
                                         : hir.types.ty_void;
    hf.ret_reg = std::string(fd.ret_reg);
    for (auto c : fd.clobbers) hf.clobbers.emplace_back(c);
    for (auto u : fd.unchecked) hf.unchecked.emplace_back(u);

    if (fd.has_body) {
        MacroExpander expander(ast_, hir, ct, interner_, diag_);
        expander.expand_stmts(ast_.stmt_lists.get(fd.body), hf.body);
    }
    hir.functions.push_back(std::move(hf));
}

void Resolver::resolve_handler(const fe::HandlerDecl& hd, SourceSpan span, HirModule& hir) {
    if (!hir.contexts.contains(std::string(hd.context_name))) {
        diag_.error(gen::diag_id(gen::DiagCode::E0200), span,
                    std::format("undefined context '{}' for handler '{}'",
                                hd.context_name, hd.name));
    }
    HirHandler hh;
    hh.is_pub = hd.is_pub;
    hh.name = std::string(hd.name);
    hh.context_name = std::string(hd.context_name);
    for (auto u : hd.unchecked) hh.unchecked.emplace_back(u);
    hh.span = span;

    ComptimeEval ct(ast_, hir, diag_);
    MacroExpander expander(ast_, hir, ct, interner_, diag_);
    expander.expand_stmts(ast_.stmt_lists.get(hd.body), hh.body);
    hir.handlers.push_back(std::move(hh));
}

HirModule Resolver::resolve(const fe::ModuleLoader& loader, uint32_t root_module_idx) {
    HirModule hir;
    hir.target = target_;

    std::vector<bool> visited(loader.modules().size(), false);
    std::vector<fe::DeclId> decls;
    collect_module_decls(loader, root_module_idx, true, visited, decls);

    // Flatten top-level `comptime if` declarations first
    std::vector<fe::DeclId> flat;
    auto flatten = [&](auto&& self, std::span<const fe::DeclId> list) -> void {
        ComptimeEval ct(ast_, hir, diag_);
        for (fe::DeclId did : list) {
            if (auto* ci = std::get_if<fe::ComptimeIfDecl>(&ast_.decls[did].kind)) {
                auto cond = ct.eval_bool(ci->cond);
                if (cond.has_value()) {
                    self(self, *cond ? ast_.decl_lists.get(ci->then_decls)
                                     : ast_.decl_lists.get(ci->else_decls));
                }
            } else {
                flat.push_back(did);
            }
        }
    };
    flatten(flatten, decls);

    // Pass 1: consts, enums, bitstructs, structs, macros, contexts
    for (fe::DeclId did : flat) {
        const auto& dn = ast_.decls[did];
        if (auto* cd = std::get_if<fe::ConstDecl>(&dn.kind)) {
            ComptimeEval ct(ast_, hir, diag_);
            auto val = ct.eval_int(cd->value);
            if (val.has_value()) hir.consts[std::string(cd->name)] = *val;
        } else if (auto* ed = std::get_if<fe::EnumDecl>(&dn.kind)) {
            resolve_enum(*ed, dn.span, hir);
        } else if (auto* bd = std::get_if<fe::BitstructDecl>(&dn.kind)) {
            resolve_bitstruct(*bd, dn.span, hir);
        } else if (auto* sd = std::get_if<fe::StructDecl>(&dn.kind)) {
            resolve_struct(*sd, dn.span, hir);
        } else if (auto* md = std::get_if<fe::MacroDecl>(&dn.kind)) {
            hir.macros[std::string(md->name)] = md;
        }
    }

    // Pass 2: static_asserts & contexts
    for (fe::DeclId did : flat) {
        const auto& dn = ast_.decls[did];
        if (auto* sa = std::get_if<fe::StaticAssertDecl>(&dn.kind)) {
            ComptimeEval ct(ast_, hir, diag_);
            auto ok = ct.eval_bool(sa->cond);
            if (ok.has_value() && !*ok) {
                diag_.error(gen::diag_id(gen::DiagCode::E0111), dn.span,
                            sa->message.empty() ? "static_assert failed"
                                                : std::string(sa->message));
            }
        } else if (auto* ctx = std::get_if<fe::ContextDecl>(&dn.kind)) {
            resolve_context(*ctx, dn.span, hir);
        }
    }

    // Pass 3: statics, functions, handlers (with macro & comptime expansion)
    for (fe::DeclId did : flat) {
        const auto& dn = ast_.decls[did];
        if (auto* st = std::get_if<fe::StaticDecl>(&dn.kind)) {
            resolve_static(*st, dn.span, hir);
        } else if (auto* fn = std::get_if<fe::FnDecl>(&dn.kind)) {
            resolve_fn(*fn, dn.span, hir);
        } else if (auto* hd = std::get_if<fe::HandlerDecl>(&dn.kind)) {
            resolve_handler(*hd, dn.span, hir);
        }
    }

    return hir;
}

std::string dump_hir(const HirModule& hir) {
    std::string out;
    out += std::format("HirModule(arch={}, os={}, consts={}, statics={}, fns={}, handlers={})\n",
                       hir.target.arch == gen::ArchKind::X86_64 ? "x86_64" : "aarch64",
                       hir.target.os, hir.consts.size(), hir.statics.size(),
                       hir.functions.size(), hir.handlers.size());
    for (const auto& s : hir.statics) {
        out += std::format("  Static {} : {} ({} bytes, {} relocs, sec={})\n",
                           s.name, hir.types.to_string(s.type), s.data.size(),
                           s.relocs.size(), s.section);
    }
    for (const auto& f : hir.functions) {
        out += std::format("  {}Fn {} (params={}, abi={}, stmts={})\n",
                           f.is_extern ? "Extern" : "", f.name, f.params.size(),
                           gen::abi_desc(f.abi).name, f.body.size());
    }
    for (const auto& h : hir.handlers) {
        out += std::format("  Handler {} in {} (stmts={})\n",
                           h.name, h.context_name, h.body.size());
    }
    return out;
}

}  // namespace aw::sema
