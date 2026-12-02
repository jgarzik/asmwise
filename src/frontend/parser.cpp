#include "frontend/parser.hpp"

#include "core/overloaded.hpp"
#include "diag_table.hpp"

#include <format>

namespace aw::fe {

namespace {

bool is_ident_like(TokenKind k) noexcept {
    // Allow register/instruction-adjacent keywords as field/identifier names where unambiguous.
    return k == TokenKind::Ident || k == TokenKind::KwIn || k == TokenKind::KwExit ||
           k == TokenKind::KwInput || k == TokenKind::KwLayout || k == TokenKind::KwAlign ||
           k == TokenKind::KwFrame || k == TokenKind::KwAbi || k == TokenKind::KwScratch ||
           k == TokenKind::KwSection;
}

bool is_assign_op(TokenKind k) noexcept {
    return k == TokenKind::Eq || k == TokenKind::PlusEq || k == TokenKind::MinusEq ||
           k == TokenKind::AmpEq || k == TokenKind::PipeEq || k == TokenKind::CaretEq;
}

AssignOp to_assign_op(TokenKind k) noexcept {
    switch (k) {
        case TokenKind::PlusEq: return AssignOp::Add;
        case TokenKind::MinusEq: return AssignOp::Sub;
        case TokenKind::AmpEq: return AssignOp::BitAnd;
        case TokenKind::PipeEq: return AssignOp::BitOr;
        case TokenKind::CaretEq: return AssignOp::BitXor;
        default: return AssignOp::Set;
    }
}

std::string_view strip_quotes(std::string_view sv) noexcept {
    if (sv.size() >= 2 && sv.front() == '"' && sv.back() == '"') {
        return sv.substr(1, sv.size() - 2);
    }
    return sv;
}

bool adjacent(const Token& a, const Token& b) noexcept {
    return a.span.file == b.span.file && a.span.end() == b.span.offset;
}

}  // namespace

Parser::Parser(std::span<const Token> tokens, AstContext& ast, DiagEngine& diag)
    : tokens_(tokens), ast_(ast), diag_(diag) {}

bool Parser::expect(TokenKind k, std::string_view what) {
    if (check(k)) {
        advance();
        return true;
    }
    diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                std::format("expected {}, found '{}'", what, cur().text));
    return false;
}

void Parser::sync_to_newline_or_rbrace() noexcept {
    while (!at_eof() && !check(TokenKind::Newline) && !check(TokenKind::RBrace)) {
        advance();
    }
    if (check(TokenKind::Newline)) advance();
}

void Parser::parse_file(std::vector<DeclId>& out_decls) {
    skip_newlines();
    while (!at_eof()) {
        std::size_t before = pos_;
        DeclId d = parse_decl();
        if (d.is_valid()) {
            out_decls.push_back(d);
        } else {
            sync_to_newline_or_rbrace();
            if (pos_ == before && !at_eof()) advance();
        }
        skip_newlines();
    }
}

DeclId Parser::parse_decl() {
    skip_newlines();
    bool is_pub = match_tok(TokenKind::KwPub);
    bool is_extern = match_tok(TokenKind::KwExtern);

    switch (cur().kind) {
        case TokenKind::KwImport: return parse_import();
        case TokenKind::KwConst: return parse_const(is_pub);
        case TokenKind::KwStaticAssert: return parse_static_assert_decl();
        case TokenKind::KwStruct: return parse_struct_or_union(is_pub, false);
        case TokenKind::KwUnion: return parse_struct_or_union(is_pub, true);
        case TokenKind::KwEnum: return parse_enum(is_pub);
        case TokenKind::KwBitstruct: return parse_bitstruct(is_pub);
        case TokenKind::KwStatic: return parse_static(is_pub);
        case TokenKind::KwFn: return parse_fn(is_pub, is_extern);
        case TokenKind::KwContext: return parse_context(is_pub);
        case TokenKind::KwHandler: return parse_handler(is_pub);
        case TokenKind::KwMacro: return parse_macro(is_pub);
        case TokenKind::KwComptime: return parse_comptime_if_decl();
        default:
            diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                        std::format("unexpected top-level token '{}'", cur().text));
            return DeclId::invalid();
    }
}

DeclId Parser::parse_import() {
    SourceSpan start = advance().span;
    if (!check(TokenKind::StringLit)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                    "expected string path after 'import'");
        return DeclId::invalid();
    }
    Token path_tok = advance();
    return ast_.decls.emplace(DeclNode{
        SourceSpan::merge(start, path_tok.span),
        ImportDecl{strip_quotes(path_tok.text)},
    });
}

DeclId Parser::parse_const(bool is_pub) {
    SourceSpan start = advance().span;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected constant name");
        return DeclId::invalid();
    }
    std::string_view name = advance().text;
    TypeExprId ty = TypeExprId::invalid();
    if (match_tok(TokenKind::Colon)) ty = parse_type();
    expect(TokenKind::Eq, "'='");
    ExprId val = parse_expr();
    SourceSpan end = val.is_valid() ? ast_.exprs[val].span : cur().span;
    return ast_.decls.emplace(DeclNode{
        SourceSpan::merge(start, end),
        ConstDecl{is_pub, name, ty, val},
    });
}

DeclId Parser::parse_static_assert_decl() {
    SourceSpan start = advance().span;
    ExprId cond = parse_expr();
    std::string_view msg;
    if (match_tok(TokenKind::Comma) && check(TokenKind::StringLit)) {
        msg = strip_quotes(advance().text);
    }
    SourceSpan end = cond.is_valid() ? ast_.exprs[cond].span : start;
    return ast_.decls.emplace(DeclNode{
        SourceSpan::merge(start, end),
        StaticAssertDecl{cond, msg},
    });
}

DeclId Parser::parse_struct_or_union(bool is_pub, bool is_union) {
    SourceSpan start = advance().span;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected struct/union name");
        return DeclId::invalid();
    }
    StructDecl sd;
    sd.is_pub = is_pub;
    sd.is_union = is_union;
    sd.name = advance().text;

    // Optional attributes: layout(explicit|packed|c), align(N)
    while (check(TokenKind::KwLayout) || check(TokenKind::KwAlign)) {
        if (match_tok(TokenKind::KwLayout)) {
            expect(TokenKind::LParen, "'('");
            if (check(TokenKind::Ident)) {
                auto mode = advance().text;
                if (mode == "explicit") sd.layout = LayoutKind::Explicit;
                else if (mode == "packed") sd.layout = LayoutKind::Packed;
                else if (mode == "c") sd.layout = LayoutKind::DefaultC;
                else {
                    diag_.error(gen::diag_id(gen::DiagCode::E0015), cur().span,
                                std::format("unknown layout mode '{}'", mode));
                }
            }
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwAlign)) {
            expect(TokenKind::LParen, "'('");
            sd.align_expr = parse_expr();
            expect(TokenKind::RParen, "')'");
        }
    }

    expect(TokenKind::LBrace, "'{'");
    skip_newlines();

    auto parse_field = [&](std::string_view guard) {
        if (!is_ident_like(cur().kind)) {
            diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected field name");
            sync_to_newline_or_rbrace();
            return;
        }
        Token fname = advance();
        expect(TokenKind::Colon, "':'");
        TypeExprId fty = parse_type();
        ExprId off = ExprId::invalid();
        if (match_tok(TokenKind::At)) {
            off = parse_expr();
        }
        SourceSpan end = off.is_valid() ? ast_.exprs[off].span
                                        : (fty.is_valid() ? ast_.types[fty].span : fname.span);
        sd.fields.push_back(StructFieldDecl{
            fname.text, fty, off, guard, SourceSpan::merge(fname.span, end),
        });
        match_tok(TokenKind::Comma);
    };

    while (!at_eof() && !check(TokenKind::RBrace)) {
        if (match_tok(TokenKind::KwGuarded)) {
            expect(TokenKind::LParen, "'('");
            std::string_view lock_name = is_ident_like(cur().kind) ? advance().text : "";
            expect(TokenKind::RParen, "')'");
            expect(TokenKind::LBrace, "'{'");
            skip_newlines();
            while (!at_eof() && !check(TokenKind::RBrace)) {
                parse_field(lock_name);
                skip_newlines();
            }
            expect(TokenKind::RBrace, "'}'");
        } else {
            parse_field({});
        }
        skip_newlines();
    }
    SourceSpan end = cur().span;
    expect(TokenKind::RBrace, "'}'");
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(sd)});
}

DeclId Parser::parse_enum(bool is_pub) {
    SourceSpan start = advance().span;
    EnumDecl ed;
    ed.is_pub = is_pub;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected enum name");
        return DeclId::invalid();
    }
    ed.name = advance().text;
    if (match_tok(TokenKind::Colon)) ed.backing = parse_type();
    expect(TokenKind::LBrace, "'{'");
    skip_newlines();
    while (!at_eof() && !check(TokenKind::RBrace)) {
        if (!check(TokenKind::Ident)) {
            diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected enum variant");
            sync_to_newline_or_rbrace();
            continue;
        }
        Token v = advance();
        ExprId val = ExprId::invalid();
        if (match_tok(TokenKind::Eq)) val = parse_expr();
        ed.variants.push_back(EnumVariant{v.text, val, v.span});
        match_tok(TokenKind::Comma);
        skip_newlines();
    }
    SourceSpan end = cur().span;
    expect(TokenKind::RBrace, "'}'");
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(ed)});
}

DeclId Parser::parse_bitstruct(bool is_pub) {
    SourceSpan start = advance().span;
    BitstructDecl bd;
    bd.is_pub = is_pub;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected bitstruct name");
        return DeclId::invalid();
    }
    bd.name = advance().text;
    expect(TokenKind::Colon, "':'");
    bd.backing = parse_type();
    expect(TokenKind::LBrace, "'{'");
    skip_newlines();
    while (!at_eof() && !check(TokenKind::RBrace)) {
        Token fname = advance();
        expect(TokenKind::Colon, "':'");
        // Expect `bits<N>`
        if (check(TokenKind::Ident) && cur().text == "bits") {
            advance();
        }
        expect(TokenKind::Lt, "'<'");
        ExprId w = parse_expr(8);
        expect(TokenKind::Gt, "'>'");
        expect(TokenKind::At, "'@'");
        ExprId off = parse_expr();
        bd.fields.push_back(BitFieldDecl{fname.text, w, off, fname.span});
        match_tok(TokenKind::Comma);
        skip_newlines();
    }
    SourceSpan end = cur().span;
    expect(TokenKind::RBrace, "'}'");
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(bd)});
}

DeclId Parser::parse_static(bool is_pub) {
    SourceSpan start = advance().span;
    StaticDecl sd;
    sd.is_pub = is_pub;
    sd.is_mut = match_tok(TokenKind::KwMut);
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected static name");
        return DeclId::invalid();
    }
    sd.name = advance().text;
    expect(TokenKind::Colon, "':'");
    sd.type = parse_type();
    if (match_tok(TokenKind::KwSection)) {
        expect(TokenKind::LParen, "'('");
        if (check(TokenKind::StringLit)) sd.section = strip_quotes(advance().text);
        expect(TokenKind::RParen, "')'");
    }
    expect(TokenKind::Eq, "'='");
    sd.init = parse_expr();
    SourceSpan end = sd.init.is_valid() ? ast_.exprs[sd.init].span : start;
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), sd});
}

DeclId Parser::parse_fn(bool is_pub, bool is_extern) {
    SourceSpan start = advance().span;
    FnDecl fd;
    fd.is_pub = is_pub;
    fd.is_extern = is_extern;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected function name");
        return DeclId::invalid();
    }
    fd.name = advance().text;

    expect(TokenKind::LParen, "'('");
    skip_newlines();
    while (!at_eof() && !check(TokenKind::RParen)) {
        Token pname = advance();
        expect(TokenKind::Colon, "':'");
        TypeExprId pty = parse_type();
        std::string_view preg;
        if (match_tok(TokenKind::At)) {
            if (is_ident_like(cur().kind)) preg = advance().text;
        }
        fd.params.push_back(FnParam{pname.text, pty, preg, pname.span});
        if (!match_tok(TokenKind::Comma)) break;
        skip_newlines();
    }
    expect(TokenKind::RParen, "')'");

    // Return type & attributes may span multiple lines before '{' (or end at newline for extern)
    auto skip_ws_if_attr = [&]() {
        if (!is_extern) skip_newlines();
        else {
            // For extern fn, look ahead past newline to see if an attribute or '->' follows.
            uint32_t look = 0;
            while (peek(look).kind == TokenKind::Newline) ++look;
            TokenKind nextk = peek(look).kind;
            if (nextk == TokenKind::Arrow || nextk == TokenKind::KwAbi ||
                nextk == TokenKind::KwFrame || nextk == TokenKind::KwFails ||
                nextk == TokenKind::KwMustCheck || nextk == TokenKind::KwClobbers ||
                nextk == TokenKind::KwAcquires || nextk == TokenKind::KwReleases ||
                nextk == TokenKind::KwRequiresLock || nextk == TokenKind::KwUnchecked) {
                skip_newlines();
            }
        }
    };

    skip_ws_if_attr();
    if (match_tok(TokenKind::Arrow)) {
        fd.ret_type = parse_type();
        if (match_tok(TokenKind::At)) {
            if (is_ident_like(cur().kind)) fd.ret_reg = advance().text;
        }
    }

    while (true) {
        skip_ws_if_attr();
        if (match_tok(TokenKind::KwAbi)) {
            expect(TokenKind::LParen, "'('");
            if (is_ident_like(cur().kind)) fd.abi = advance().text;
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwFrame)) {
            expect(TokenKind::LParen, "'('");
            if (match_tok(TokenKind::KwAuto)) fd.frame = FrameMode::Auto;
            else if (check(TokenKind::Ident)) {
                auto m = advance().text;
                if (m == "none") fd.frame = FrameMode::None;
                else if (m == "manual") fd.frame = FrameMode::Manual;
            }
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwFails)) {
            expect(TokenKind::LParen, "'('");
            fd.fails_pred = parse_expr();
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwMustCheck)) {
            fd.must_check = true;
        } else if (match_tok(TokenKind::KwOptimize)) {
            fd.optimize = true;
        } else if (match_tok(TokenKind::KwClobbers)) {
            expect(TokenKind::LParen, "'('");
            while (!at_eof() && !check(TokenKind::RParen)) {
                if (is_ident_like(cur().kind)) fd.clobbers.push_back(advance().text);
                if (!match_tok(TokenKind::Comma)) break;
            }
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwUnchecked)) {
            expect(TokenKind::LParen, "'('");
            while (!at_eof() && !check(TokenKind::RParen)) {
                if (is_ident_like(cur().kind)) fd.unchecked.push_back(advance().text);
                if (!match_tok(TokenKind::Comma)) break;
            }
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwAcquires)) {
            expect(TokenKind::LParen, "'('");
            if (is_ident_like(cur().kind)) fd.acquires_lock = advance().text;
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwReleases)) {
            expect(TokenKind::LParen, "'('");
            if (is_ident_like(cur().kind)) fd.releases_lock = advance().text;
            expect(TokenKind::RParen, "')'");
        } else if (match_tok(TokenKind::KwRequiresLock)) {
            expect(TokenKind::LParen, "'('");
            if (is_ident_like(cur().kind)) fd.requires_lock = advance().text;
            expect(TokenKind::RParen, "')'");
        } else {
            break;
        }
    }

    SourceSpan end = cur().span;
    if (!is_extern && check(TokenKind::LBrace)) {
        fd.has_body = true;
        fd.body = parse_block();
        end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    }
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(fd)});
}

DeclId Parser::parse_context(bool is_pub) {
    SourceSpan start = advance().span;
    ContextDecl cd;
    cd.is_pub = is_pub;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected context name");
        return DeclId::invalid();
    }
    cd.name = advance().text;
    expect(TokenKind::LBrace, "'{'");
    skip_newlines();
    while (!at_eof() && !check(TokenKind::RBrace)) {
        if (match_tok(TokenKind::KwPinned) || match_tok(TokenKind::KwInput)) {
            bool pinned = tokens_[pos_ - 1].kind == TokenKind::KwPinned;
            Token bname = advance();
            expect(TokenKind::Colon, "':'");
            TypeExprId bty = parse_type();
            expect(TokenKind::At, "'@'");
            std::string_view breg = is_ident_like(cur().kind) ? advance().text : "";
            cd.bindings.push_back(ContextBinding{bname.text, bty, breg, pinned, bname.span});
        } else if (match_tok(TokenKind::KwScratch)) {
            expect(TokenKind::Colon, "':'");
            while (!at_eof() && !check(TokenKind::Newline) && !check(TokenKind::RBrace)) {
                if (is_ident_like(cur().kind)) cd.scratch.push_back(advance().text);
                if (!match_tok(TokenKind::Comma)) break;
                skip_newlines();
            }
        } else if (match_tok(TokenKind::KwExit)) {
            expect(TokenKind::Colon, "':'");
            while (!at_eof() && !check(TokenKind::Newline) && !check(TokenKind::RBrace)) {
                if (is_ident_like(cur().kind)) cd.exits.push_back(advance().text);
                if (!match_tok(TokenKind::Comma)) break;
            }
        } else if (check(TokenKind::Ident) && cur().text == "entry") {
            advance();
            expect(TokenKind::Colon, "':'");
            if (is_ident_like(cur().kind)) cd.entry_kind = advance().text;
        } else if (check(TokenKind::Ident) && cur().text == "stack_alignment") {
            advance();
            expect(TokenKind::Colon, "':'");
            if (check(TokenKind::IntLit)) cd.stack_alignment = static_cast<uint32_t>(advance().int_val);
        } else {
            diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                        std::format("unexpected item '{}' in context", cur().text));
            sync_to_newline_or_rbrace();
        }
        skip_newlines();
    }
    SourceSpan end = cur().span;
    expect(TokenKind::RBrace, "'}'");
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(cd)});
}

DeclId Parser::parse_handler(bool is_pub) {
    SourceSpan start = advance().span;
    HandlerDecl hd;
    hd.is_pub = is_pub;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected handler name");
        return DeclId::invalid();
    }
    hd.name = advance().text;
    expect(TokenKind::KwIn, "'in'");
    if (check(TokenKind::Ident)) hd.context_name = advance().text;
    if (match_tok(TokenKind::KwUnchecked)) {
        expect(TokenKind::LParen, "'('");
        while (!at_eof() && !check(TokenKind::RParen)) {
            if (is_ident_like(cur().kind)) hd.unchecked.push_back(advance().text);
            if (!match_tok(TokenKind::Comma)) break;
        }
        expect(TokenKind::RParen, "')'");
    }
    hd.body = parse_block();
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(hd)});
}

DeclId Parser::parse_macro(bool is_pub) {
    SourceSpan start = advance().span;
    MacroDecl md;
    md.is_pub = is_pub;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected macro name");
        return DeclId::invalid();
    }
    md.name = advance().text;
    if (match_tok(TokenKind::Lt)) {
        while (!at_eof() && !check(TokenKind::Gt)) {
            if (check(TokenKind::Ident)) md.type_params.push_back(advance().text);
            if (match_tok(TokenKind::Colon)) {
                if (check(TokenKind::Ident)) advance();  // optional bound e.g. integer
            }
            if (!match_tok(TokenKind::Comma)) break;
        }
        expect(TokenKind::Gt, "'>'");
    }
    expect(TokenKind::LParen, "'('");
    skip_newlines();
    while (!at_eof() && !check(TokenKind::RParen)) {
        Token pname = advance();
        expect(TokenKind::Colon, "':'");
        MacroParam mp;
        mp.name = pname.text;
        mp.span = pname.span;
        if (match_tok(TokenKind::KwReg)) {
            mp.kind = MacroParamKind::Reg;
        } else if (check(TokenKind::Ident)) {
            auto kstr = cur().text;
            if (kstr == "register" || kstr == "reg") { advance(); mp.kind = MacroParamKind::Reg; }
            else if (kstr == "operand") { advance(); mp.kind = MacroParamKind::Operand; }
            else if (kstr == "writable_operand") { advance(); mp.kind = MacroParamKind::WritableOperand; }
            else if (kstr == "imm") { advance(); mp.kind = MacroParamKind::Imm; }
            else if (kstr == "label") { advance(); mp.kind = MacroParamKind::Label; }
            else if (kstr == "type") { advance(); mp.kind = MacroParamKind::Type; }
            else { mp.type_constraint = parse_type(); mp.kind = MacroParamKind::Operand; }
            if (match_tok(TokenKind::Lt)) {
                mp.type_constraint = parse_type();
                expect(TokenKind::Gt, "'>'");
            }
        }
        md.params.push_back(mp);
        if (!match_tok(TokenKind::Comma)) break;
        skip_newlines();
    }
    expect(TokenKind::RParen, "')'");
    skip_newlines();
    if (match_tok(TokenKind::KwClobbers)) {
        expect(TokenKind::LParen, "'('");
        while (!at_eof() && !check(TokenKind::RParen)) {
            if (is_ident_like(cur().kind)) md.clobbers.push_back(advance().text);
            if (!match_tok(TokenKind::Comma)) break;
        }
        expect(TokenKind::RParen, "')'");
    }
    md.body = parse_block();
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.decls.emplace(DeclNode{SourceSpan::merge(start, end), std::move(md)});
}

DeclId Parser::parse_comptime_if_decl() {
    SourceSpan start = advance().span;
    expect(TokenKind::KwIf, "'if'");
    ExprId cond = parse_expr();
    expect(TokenKind::LBrace, "'{'");
    skip_newlines();
    std::vector<DeclId> then_d, else_d;
    while (!at_eof() && !check(TokenKind::RBrace)) {
        DeclId d = parse_decl();
        if (d.is_valid()) then_d.push_back(d);
        else sync_to_newline_or_rbrace();
        skip_newlines();
    }
    expect(TokenKind::RBrace, "'}'");
    if (match_tok(TokenKind::KwElse)) {
        expect(TokenKind::LBrace, "'{'");
        skip_newlines();
        while (!at_eof() && !check(TokenKind::RBrace)) {
            DeclId d = parse_decl();
            if (d.is_valid()) else_d.push_back(d);
            else sync_to_newline_or_rbrace();
            skip_newlines();
        }
        expect(TokenKind::RBrace, "'}'");
    }
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.decls.emplace(DeclNode{
        SourceSpan::merge(start, end),
        ComptimeIfDecl{cond, ast_.decl_lists.add(then_d), ast_.decl_lists.add(else_d)},
    });
}

// ---- Statements ----

ListPool<StmtId>::Slice Parser::parse_block() {
    skip_newlines();
    expect(TokenKind::LBrace, "'{'");
    skip_newlines();
    std::vector<StmtId> stmts;
    while (!at_eof() && !check(TokenKind::RBrace)) {
        StmtId s = parse_stmt();
        if (s.is_valid()) stmts.push_back(s);
        else sync_to_newline_or_rbrace();
        skip_newlines();
    }
    expect(TokenKind::RBrace, "'}'");
    return ast_.stmt_lists.add(stmts);
}

StmtId Parser::parse_stmt() {
    skip_newlines();
    SourceSpan start = cur().span;

    // Label: `.foo:` or `foo:`
    if ((check(TokenKind::DotIdent) || check(TokenKind::Ident)) &&
        peek().kind == TokenKind::Colon) {
        Token lbl = advance();
        advance();  // ':'
        return ast_.stmts.emplace(StmtNode{
            SourceSpan::merge(lbl.span, tokens_[pos_ - 1].span),
            LabelStmt{lbl.text},
        });
    }

    switch (cur().kind) {
        case TokenKind::KwReg: return parse_reg_decl();
        case TokenKind::KwLocal: return parse_local_decl();
        case TokenKind::KwScope: {
            advance();
            auto body = parse_block();
            return ast_.stmts.emplace(StmtNode{start, ScopeStmt{body}});
        }
        case TokenKind::KwCall: return parse_call_stmt(false);
        case TokenKind::KwIgnoreResult: {
            advance();
            return parse_call_stmt(true);
        }
        case TokenKind::KwReturn:
            advance();
            return ast_.stmts.emplace(StmtNode{start, ReturnStmt{}});
        case TokenKind::KwIf: return parse_if_stmt();
        case TokenKind::KwWhile: return parse_while_stmt();
        case TokenKind::KwLoop: return parse_loop_stmt();
        case TokenKind::KwBreak:
            advance();
            return ast_.stmts.emplace(StmtNode{start, BreakStmt{}});
        case TokenKind::KwContinue:
            advance();
            return ast_.stmts.emplace(StmtNode{start, ContinueStmt{}});
        case TokenKind::KwMatch: return parse_match_stmt();
        case TokenKind::KwUnchecked: return parse_unchecked_stmt();
        case TokenKind::KwRawAsm: {
            advance();
            auto body = parse_block();
            return ast_.stmts.emplace(StmtNode{start, RawAsmStmt{body}});
        }
        case TokenKind::KwOptimize: {
            advance();
            auto body = parse_block();
            return ast_.stmts.emplace(StmtNode{start, OptimizeStmt{body}});
        }
        case TokenKind::KwComptime: return parse_comptime_stmt();
        case TokenKind::KwStaticAssert: {
            advance();
            ExprId cond = parse_expr();
            std::string_view msg;
            if (match_tok(TokenKind::Comma) && check(TokenKind::StringLit)) {
                msg = strip_quotes(advance().text);
            }
            return ast_.stmts.emplace(StmtNode{start, StaticAssertStmt{cond, msg}});
        }
        default:
            return parse_inst_or_assign_stmt();
    }
}

StmtId Parser::parse_reg_decl() {
    SourceSpan start = advance().span;
    RegDeclStmt rd;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected register alias name");
        return StmtId::invalid();
    }
    rd.name = advance().text;
    if (match_tok(TokenKind::Colon)) rd.type = parse_type();
    expect(TokenKind::Eq, "'='");
    if (match_tok(TokenKind::KwAuto)) {
        rd.is_auto = true;
        if (match_tok(TokenKind::LParen)) {
            while (!at_eof() && !check(TokenKind::RParen)) {
                if (check(TokenKind::Ident) && cur().text == "callee_saved") {
                    advance();
                    rd.auto_class = AutoRegClass::CalleeSaved;
                } else if (check(TokenKind::Ident) && cur().text == "caller_saved") {
                    advance();
                    rd.auto_class = AutoRegClass::CallerSaved;
                } else if (check(TokenKind::Ident) && cur().text == "exclude") {
                    advance();
                    expect(TokenKind::Colon, "':'");
                    while (!at_eof() && !check(TokenKind::RParen)) {
                        if (is_ident_like(cur().kind)) rd.excludes.push_back(advance().text);
                        if (!match_tok(TokenKind::Comma)) break;
                    }
                } else {
                    advance();
                }
                match_tok(TokenKind::Comma);
            }
            expect(TokenKind::RParen, "')'");
        }
    } else if (is_ident_like(cur().kind)) {
        rd.phys_reg = advance().text;
    } else {
        diag_.error(gen::diag_id(gen::DiagCode::E0014), cur().span,
                    "expected physical register or 'auto'");
    }
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), std::move(rd)});
}

StmtId Parser::parse_local_decl() {
    SourceSpan start = advance().span;
    LocalDeclStmt ld;
    if (!check(TokenKind::Ident)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected local variable name");
        return StmtId::invalid();
    }
    ld.name = advance().text;
    expect(TokenKind::Colon, "':'");
    ld.type = parse_type();
    if (match_tok(TokenKind::KwAlign)) {
        expect(TokenKind::LParen, "'('");
        ld.align_expr = parse_expr();
        expect(TokenKind::RParen, "')'");
    }
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), ld});
}

StmtId Parser::parse_call_stmt(bool ignore_res) {
    SourceSpan start = cur().span;
    expect(TokenKind::KwCall, "'call'");
    CallStmt cs;
    cs.ignore_result = ignore_res;
    if (check(TokenKind::Ident) || check(TokenKind::DotIdent)) {
        cs.callee = advance().text;
    } else {
        diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span, "expected call target");
        return StmtId::invalid();
    }
    if (match_tok(TokenKind::LParen)) {
        cs.has_arg_list = true;
        std::vector<OperandId> args;
        while (!at_eof() && !check(TokenKind::RParen)) {
            OperandId op = parse_operand();
            if (op.is_valid()) args.push_back(op);
            if (!match_tok(TokenKind::Comma)) break;
        }
        expect(TokenKind::RParen, "')'");
        cs.args = ast_.operand_lists.add(args);
    }
    if (match_tok(TokenKind::Arrow)) {
        if (check(TokenKind::Ident)) cs.result_reg = advance().text;
    }
    if (match_tok(TokenKind::KwElse)) {
        if (check(TokenKind::DotIdent) || check(TokenKind::Ident)) {
            cs.else_label = advance().text;
        }
    }
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), cs});
}

StmtId Parser::parse_if_stmt() {
    SourceSpan start = advance().span;
    IfStmt is;
    is.cond = parse_expr();
    if (match_tok(TokenKind::KwLikely)) is.hint = BranchHint::Likely;
    else if (match_tok(TokenKind::KwUnlikely)) is.hint = BranchHint::Unlikely;
    is.then_body = parse_block();
    if (match_tok(TokenKind::KwElse)) {
        if (check(TokenKind::KwIf)) {
            StmtId elif = parse_if_stmt();
            std::array<StmtId, 1> arr = {elif};
            is.else_body = ast_.stmt_lists.add(arr);
        } else {
            is.else_body = parse_block();
        }
    }
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), is});
}

StmtId Parser::parse_while_stmt() {
    SourceSpan start = advance().span;
    ExprId cond = parse_expr();
    auto body = parse_block();
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), WhileStmt{cond, body}});
}

StmtId Parser::parse_loop_stmt() {
    SourceSpan start = advance().span;
    auto body = parse_block();
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), LoopStmt{body}});
}

StmtId Parser::parse_match_stmt() {
    SourceSpan start = advance().span;
    MatchStmt ms;
    ms.scrutinee = parse_expr();
    expect(TokenKind::LBrace, "'{'");
    skip_newlines();
    while (!at_eof() && !check(TokenKind::RBrace)) {
        MatchArm arm;
        arm.span = cur().span;
        if (match_tok(TokenKind::KwElse)) {
            arm.is_else = true;
        } else {
            arm.pattern = parse_expr();
        }
        expect(TokenKind::FatArrow, "'=>'");
        if (check(TokenKind::LBrace)) {
            arm.body = parse_block();
        } else if (check(TokenKind::DotIdent) || check(TokenKind::Ident)) {
            arm.jump_label = advance().text;
        } else {
            diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                        "expected label or block after '=>'");
        }
        ms.arms.push_back(arm);
        match_tok(TokenKind::Comma);
        skip_newlines();
    }
    SourceSpan end = cur().span;
    expect(TokenKind::RBrace, "'}'");
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), std::move(ms)});
}

StmtId Parser::parse_unchecked_stmt() {
    SourceSpan start = advance().span;
    UncheckedStmt us;
    if (match_tok(TokenKind::LParen)) {
        while (!at_eof() && !check(TokenKind::RParen)) {
            if (is_ident_like(cur().kind)) us.checks.push_back(advance().text);
            if (!match_tok(TokenKind::Comma)) break;
        }
        expect(TokenKind::RParen, "')'");
    }
    us.body = parse_block();
    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{SourceSpan::merge(start, end), std::move(us)});
}

StmtId Parser::parse_comptime_stmt() {
    SourceSpan start = advance().span;
    if (match_tok(TokenKind::KwIf)) {
        ExprId cond = parse_expr();
        auto then_b = parse_block();
        ListPool<StmtId>::Slice else_b{};
        if (match_tok(TokenKind::KwElse)) else_b = parse_block();
        return ast_.stmts.emplace(StmtNode{start, ComptimeIfStmt{cond, then_b, else_b}});
    }
    if (match_tok(TokenKind::KwFor)) {
        std::string_view var = check(TokenKind::Ident) ? advance().text : "";
        expect(TokenKind::KwIn, "'in'");
        ExprId iter = parse_expr();
        auto body = parse_block();
        return ast_.stmts.emplace(StmtNode{start, ComptimeForStmt{var, iter, body}});
    }
    diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                "expected 'if' or 'for' after 'comptime'");
    return StmtId::invalid();
}

StmtId Parser::parse_inst_or_assign_stmt() {
    SourceSpan start = cur().span;

    // Algebraic sugar: `rax = rbx`, `rax += rcx`, `[rdi] = rax`
    if ((check(TokenKind::Ident) && is_assign_op(peek().kind)) ||
        (check(TokenKind::Ident) && peek().kind == TokenKind::Dot &&
         peek(2).kind == TokenKind::Ident && is_assign_op(peek(3).kind))) {
        OperandId dst = parse_operand();
        TokenKind opk = advance().kind;
        OperandId rhs = parse_operand();
        SourceSpan end = rhs.is_valid() ? ast_.operands[rhs].span : start;
        return ast_.stmts.emplace(StmtNode{
            SourceSpan::merge(start, end),
            AssignSugarStmt{dst, to_assign_op(opk), rhs},
        });
    }

    if (!is_ident_like(cur().kind)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0010), cur().span,
                    std::format("unexpected token '{}' in statement", cur().text));
        return StmtId::invalid();
    }

    // Parse mnemonic, allowing dotted mnemonics like `b.eq`, `zero.noflags`, `atomic.add`.
    Token first = advance();
    const char* mn_ptr = first.text.data();
    std::size_t mn_len = first.text.size();
    SourceSpan mn_span = first.span;
    while (check(TokenKind::Dot) && adjacent(tokens_[pos_ - 1], cur()) &&
           is_ident_like(peek().kind) && adjacent(cur(), peek())) {
        advance();  // '.'
        Token part = advance();
        mn_len = static_cast<std::size_t>((part.text.data() + part.text.size()) - mn_ptr);
        mn_span = SourceSpan::merge(mn_span, part.span);
    }
    std::string_view mnemonic{mn_ptr, mn_len};

    // Support `lock add ...` -> `lock_add` or `dmb ish` -> `dmb_ish`? Handle via operands cleanly.
    std::vector<OperandId> ops;
    if (!check(TokenKind::Newline) && !check(TokenKind::RBrace) && !check(TokenKind::Arrow) &&
        !at_eof()) {
        // Optional call-style macro invocation `my_macro(a, b)`
        if (match_tok(TokenKind::LParen)) {
            while (!at_eof() && !check(TokenKind::RParen)) {
                OperandId op = parse_operand();
                if (op.is_valid()) ops.push_back(op);
                if (!match_tok(TokenKind::Comma)) break;
            }
            expect(TokenKind::RParen, "')'");
        } else {
            while (!at_eof() && !check(TokenKind::Newline) && !check(TokenKind::RBrace) &&
                   !check(TokenKind::Arrow)) {
                OperandId op = parse_operand();
                if (op.is_valid()) ops.push_back(op);
                if (!match_tok(TokenKind::Comma)) break;
            }
        }
    }

    std::string_view flag_out;
    if (match_tok(TokenKind::Arrow)) {
        if (check(TokenKind::Ident)) flag_out = advance().text;
    }

    SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
    return ast_.stmts.emplace(StmtNode{
        SourceSpan::merge(mn_span, end),
        InstStmt{mnemonic, ast_.operand_lists.add(ops), flag_out, {}},
    });
}

// ---- Operands ----

OperandId Parser::parse_operand() {
    SourceSpan start = cur().span;

    // Optional width hint: byte/word/dword/qword [ ... ]
    MemWidthHint whint = MemWidthHint::None;
    if (check(TokenKind::Ident) && peek().kind == TokenKind::LBracket) {
        if (cur().text == "byte") { whint = MemWidthHint::Byte; advance(); }
        else if (cur().text == "word") { whint = MemWidthHint::Word; advance(); }
        else if (cur().text == "dword") { whint = MemWidthHint::Dword; advance(); }
        else if (cur().text == "qword") { whint = MemWidthHint::Qword; advance(); }
    }

    // Memory operand: `[expr]` or ARM64 `[x0, #8]` / `[sp, #-16]!` / `[sp], #16`
    if (check(TokenKind::LBracket)) {
        advance();  // '['
        ExprId addr = parse_expr();
        // ARM64 comma offset inside brackets: `[x0, #16]` -> synthesize BinaryExpr(Add, x0, 16)
        if (match_tok(TokenKind::Comma)) {
            match_tok(TokenKind::Hash);
            ExprId off = parse_expr();
            if (addr.is_valid() && off.is_valid()) {
                addr = ast_.exprs.emplace(ExprNode{
                    SourceSpan::merge(ast_.exprs[addr].span, ast_.exprs[off].span),
                    BinaryExpr{BinaryOp::Add, addr, off},
                });
            }
        }
        SourceSpan end = cur().span;
        expect(TokenKind::RBracket, "']'");
        MemOp mop;
        mop.width = whint;
        mop.addr = addr;
        if (match_tok(TokenKind::Bang)) {
            mop.pre_index = true;
            end = tokens_[pos_ - 1].span;
        } else if (check(TokenKind::Comma) && peek().kind == TokenKind::Hash) {
            advance();  // ','
            advance();  // '#'
            mop.post_index = true;
            mop.post_imm = parse_expr();
            if (mop.post_imm.is_valid()) end = ast_.exprs[mop.post_imm].span;
        }
        return ast_.operands.emplace(OperandNode{SourceSpan::merge(start, end), mop});
    }

    // Label operand `.done`
    if (check(TokenKind::DotIdent)) {
        Token t = advance();
        return ast_.operands.emplace(OperandNode{t.span, LabelOp{t.text}});
    }

    // ARM64 shift operand `lsl #16`
    if (check(TokenKind::Ident) &&
        (cur().text == "lsl" || cur().text == "lsr" || cur().text == "asr") &&
        (peek().kind == TokenKind::Hash || peek().kind == TokenKind::IntLit)) {
        Token s = advance();
        match_tok(TokenKind::Hash);
        ExprId amt = parse_expr();
        SourceSpan end = amt.is_valid() ? ast_.exprs[amt].span : s.span;
        return ast_.operands.emplace(OperandNode{
            SourceSpan::merge(s.span, end),
            ShiftOp{s.text, amt},
        });
    }

    // Explicit immediate `#123`
    if (match_tok(TokenKind::Hash)) {
        ExprId e = parse_expr();
        SourceSpan end = e.is_valid() ? ast_.exprs[e].span : start;
        return ast_.operands.emplace(OperandNode{SourceSpan::merge(start, end), ImmOp{e}});
    }

    // Simple register or identifier (possibly with subregister projection `count.u32`)
    if (check(TokenKind::Ident) &&
        (peek().kind == TokenKind::Comma || peek().kind == TokenKind::Newline ||
         peek().kind == TokenKind::RParen || peek().kind == TokenKind::RBrace ||
         peek().kind == TokenKind::Arrow || peek().kind == TokenKind::Eof ||
         is_assign_op(peek().kind))) {
        Token id = advance();
        return ast_.operands.emplace(OperandNode{id.span, RegOrSymOp{id.text, {}}});
    }
    if (check(TokenKind::Ident) && peek().kind == TokenKind::Dot &&
        peek(2).kind == TokenKind::Ident &&
        (peek(3).kind == TokenKind::Comma || peek(3).kind == TokenKind::Newline ||
         peek(3).kind == TokenKind::RParen || peek(3).kind == TokenKind::Arrow ||
         peek(3).kind == TokenKind::Eof || is_assign_op(peek(3).kind))) {
        Token base = advance();
        advance();  // '.'
        Token sub = advance();
        if (sub.text == "u64" || sub.text == "u32" || sub.text == "u16" || sub.text == "u8" ||
            sub.text == "i64" || sub.text == "i32" || sub.text == "i16" || sub.text == "i8") {
            return ast_.operands.emplace(OperandNode{
                SourceSpan::merge(base.span, sub.span),
                RegOrSymOp{base.text, sub.text},
            });
        }
        // Otherwise treat as field expression immediate (e.g. `Value.payload.mask` or `PyObject.ob_type`)
        ExprId b = ast_.exprs.emplace(ExprNode{base.span, IdentExpr{base.text}});
        ExprId f = ast_.exprs.emplace(ExprNode{
            SourceSpan::merge(base.span, sub.span),
            FieldExpr{b, sub.text},
        });
        return ast_.operands.emplace(OperandNode{ast_.exprs[f].span, ImmOp{f}});
    }

    // General immediate / expression operand
    ExprId e = parse_expr();
    if (!e.is_valid()) return OperandId::invalid();
    return ast_.operands.emplace(OperandNode{ast_.exprs[e].span, ImmOp{e}});
}

// ---- Types ----

TypeExprId Parser::parse_type() {
    SourceSpan start = cur().span;

    // Array type: `[T : N]` or `[T, N]`
    if (match_tok(TokenKind::LBracket)) {
        TypeExprId elem = parse_type();
        ExprId len = ExprId::invalid();
        if (match_tok(TokenKind::Colon) || match_tok(TokenKind::Comma)) {
            len = parse_expr();
        } else if (!check(TokenKind::RBracket)) {
            len = parse_expr();
        }
        SourceSpan end = cur().span;
        expect(TokenKind::RBracket, "']'");
        return ast_.types.emplace(TypeExprNode{
            SourceSpan::merge(start, end),
            ArrayTypeExpr{elem, len},
        });
    }

    // Function pointer type: `fn(T1, T2) -> R`
    if (match_tok(TokenKind::KwFn)) {
        expect(TokenKind::LParen, "'('");
        std::vector<TypeExprId> params;
        while (!at_eof() && !check(TokenKind::RParen)) {
            params.push_back(parse_type());
            if (!match_tok(TokenKind::Comma)) break;
        }
        expect(TokenKind::RParen, "')'");
        TypeExprId ret = TypeExprId::invalid();
        if (match_tok(TokenKind::Arrow)) ret = parse_type();
        std::string_view abi;
        if (match_tok(TokenKind::KwAbi)) {
            expect(TokenKind::LParen, "'('");
            if (is_ident_like(cur().kind)) abi = advance().text;
            expect(TokenKind::RParen, "')'");
        }
        SourceSpan end = tokens_[pos_ > 0 ? pos_ - 1 : 0].span;
        return ast_.types.emplace(TypeExprNode{
            SourceSpan::merge(start, end),
            FnTypeExpr{ast_.type_lists.add(params), ret, abi},
        });
    }

    if (!check(TokenKind::Ident) && !check(TokenKind::KwHandler)) {
        diag_.error(gen::diag_id(gen::DiagCode::E0012), cur().span,
                    std::format("expected type name, found '{}'", cur().text));
        return TypeExprId::invalid();
    }

    Token name = advance();
    TypeExprId base = TypeExprId::invalid();

    if (match_tok(TokenKind::Lt)) {
        GenericTypeExpr gt;
        gt.name = name.text;
        if (name.text == "bits") {
            gt.bit_width = parse_expr(8);
        } else if (name.text == "handler") {
            if (check(TokenKind::Ident)) gt.ctx_name = advance().text;
        } else {
            gt.inner = parse_type();
        }
        SourceSpan end = cur().span;
        expect(TokenKind::Gt, "'>'");
        base = ast_.types.emplace(TypeExprNode{SourceSpan::merge(start, end), gt});
    } else {
        base = ast_.types.emplace(TypeExprNode{name.span, NamedTypeExpr{name.text}});
    }

    // Suffix array `T[]` or `T[N]`
    if (match_tok(TokenKind::LBracket)) {
        ExprId len = ExprId::invalid();
        if (!check(TokenKind::RBracket)) len = parse_expr();
        SourceSpan end = cur().span;
        expect(TokenKind::RBracket, "']'");
        base = ast_.types.emplace(TypeExprNode{
            SourceSpan::merge(start, end),
            ArrayTypeExpr{base, len},
        });
    }
    return base;
}

// ---- Pratt Expression Parser ----

int Parser::binary_prec(TokenKind k) noexcept {
    switch (k) {
        case TokenKind::PipePipe: return 1;
        case TokenKind::AmpAmp: return 2;
        case TokenKind::Pipe: return 3;
        case TokenKind::Caret: return 4;
        case TokenKind::Amp: return 5;
        case TokenKind::EqEq:
        case TokenKind::BangEq: return 6;
        case TokenKind::Lt:
        case TokenKind::LtEq:
        case TokenKind::Gt:
        case TokenKind::GtEq:
        case TokenKind::LtS:
        case TokenKind::LtEqS:
        case TokenKind::GtS:
        case TokenKind::GtEqS:
        case TokenKind::LtU:
        case TokenKind::LtEqU:
        case TokenKind::GtU:
        case TokenKind::GtEqU: return 7;
        case TokenKind::Shl:
        case TokenKind::Shr: return 8;
        case TokenKind::Plus:
        case TokenKind::Minus: return 9;
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent: return 10;
        default: return 0;
    }
}

std::optional<BinaryOp> Parser::to_binary_op(TokenKind k) noexcept {
    switch (k) {
        case TokenKind::Plus: return BinaryOp::Add;
        case TokenKind::Minus: return BinaryOp::Sub;
        case TokenKind::Star: return BinaryOp::Mul;
        case TokenKind::Slash: return BinaryOp::Div;
        case TokenKind::Percent: return BinaryOp::Mod;
        case TokenKind::Amp: return BinaryOp::BitAnd;
        case TokenKind::Pipe: return BinaryOp::BitOr;
        case TokenKind::Caret: return BinaryOp::BitXor;
        case TokenKind::Shl: return BinaryOp::Shl;
        case TokenKind::Shr: return BinaryOp::Shr;
        case TokenKind::EqEq: return BinaryOp::Eq;
        case TokenKind::BangEq: return BinaryOp::Ne;
        case TokenKind::Lt: return BinaryOp::Lt;
        case TokenKind::LtEq: return BinaryOp::Le;
        case TokenKind::Gt: return BinaryOp::Gt;
        case TokenKind::GtEq: return BinaryOp::Ge;
        case TokenKind::LtS: return BinaryOp::LtS;
        case TokenKind::LtEqS: return BinaryOp::LeS;
        case TokenKind::GtS: return BinaryOp::GtS;
        case TokenKind::GtEqS: return BinaryOp::GeS;
        case TokenKind::LtU: return BinaryOp::LtU;
        case TokenKind::LtEqU: return BinaryOp::LeU;
        case TokenKind::GtU: return BinaryOp::GtU;
        case TokenKind::GtEqU: return BinaryOp::GeU;
        case TokenKind::AmpAmp: return BinaryOp::LogAnd;
        case TokenKind::PipePipe: return BinaryOp::LogOr;
        default: return std::nullopt;
    }
}

ExprId Parser::parse_expr(int min_prec) {
    ExprId lhs = parse_primary_expr();
    if (!lhs.is_valid()) return lhs;

    while (true) {
        // Postfix field access `.field` and index `[expr]`
        if (match_tok(TokenKind::Dot)) {
            if (!is_ident_like(cur().kind)) {
                diag_.error(gen::diag_id(gen::DiagCode::E0011), cur().span,
                            "expected field name after '.'");
                return lhs;
            }
            Token f = advance();
            lhs = ast_.exprs.emplace(ExprNode{
                SourceSpan::merge(ast_.exprs[lhs].span, f.span),
                FieldExpr{lhs, f.text},
            });
            continue;
        }
        int prec = binary_prec(cur().kind);
        if (prec < min_prec) break;
        TokenKind opk = advance().kind;
        auto bop = to_binary_op(opk);
        ExprId rhs = parse_expr(prec + 1);
        if (!rhs.is_valid()) return lhs;
        lhs = ast_.exprs.emplace(ExprNode{
            SourceSpan::merge(ast_.exprs[lhs].span, ast_.exprs[rhs].span),
            BinaryExpr{*bop, lhs, rhs},
        });
    }
    return lhs;
}

ExprId Parser::parse_aggregate_init() {
    SourceSpan start = advance().span;  // '{'
    skip_newlines();
    AggregateInitExpr agg;
    while (!at_eof() && !check(TokenKind::RBrace)) {
        if (match_tok(TokenKind::DotDot)) {
            agg.has_default = true;
            if (check(TokenKind::Ident) && cur().text == "zero") {
                advance();
                agg.default_zero = true;
            } else {
                agg.default_expr = parse_expr();
            }
        } else if (is_ident_like(cur().kind) && peek().kind == TokenKind::Colon) {
            Token f = advance();
            advance();  // ':'
            ExprId v = parse_expr();
            agg.fields.push_back(InitField{f.text, ExprId::invalid(), v, f.span});
        } else {
            SourceSpan fspan = cur().span;
            ExprId first = parse_expr();
            if (match_tok(TokenKind::Colon)) {
                ExprId val = parse_expr();
                agg.fields.push_back(InitField{{}, first, val, fspan});
            } else {
                agg.fields.push_back(InitField{{}, ExprId::invalid(), first, fspan});
            }
        }
        match_tok(TokenKind::Comma);
        skip_newlines();
    }
    SourceSpan end = cur().span;
    expect(TokenKind::RBrace, "'}'");
    return ast_.exprs.emplace(ExprNode{SourceSpan::merge(start, end), std::move(agg)});
}

ExprId Parser::parse_primary_expr() {
    SourceSpan start = cur().span;

    if (check(TokenKind::LBrace)) return parse_aggregate_init();

    if (match_tok(TokenKind::LParen)) {
        ExprId inner = parse_expr();
        expect(TokenKind::RParen, "')'");
        return inner;
    }

    // Unary prefix ops: -, ~, !, &
    if (check(TokenKind::Minus) || check(TokenKind::Tilde) ||
        check(TokenKind::Bang) || check(TokenKind::Amp)) {
        TokenKind uk = advance().kind;
        UnaryOp uop = UnaryOp::Neg;
        if (uk == TokenKind::Tilde) uop = UnaryOp::BitNot;
        else if (uk == TokenKind::Bang) uop = UnaryOp::LogNot;
        else if (uk == TokenKind::Amp) uop = UnaryOp::AddrOf;
        ExprId sub = parse_expr(11);
        SourceSpan end = sub.is_valid() ? ast_.exprs[sub].span : start;
        return ast_.exprs.emplace(ExprNode{SourceSpan::merge(start, end), UnaryExpr{uop, sub}});
    }

    switch (cur().kind) {
        case TokenKind::IntLit:
        case TokenKind::CharLit: {
            Token t = advance();
            return ast_.exprs.emplace(ExprNode{t.span, IntLitExpr{t.int_val}});
        }
        case TokenKind::FloatLit: {
            Token t = advance();
            return ast_.exprs.emplace(ExprNode{t.span, FloatLitExpr{t.text}});
        }
        case TokenKind::StringLit: {
            Token t = advance();
            return ast_.exprs.emplace(ExprNode{t.span, StringLitExpr{strip_quotes(t.text)}});
        }
        case TokenKind::KwTrue:
            advance();
            return ast_.exprs.emplace(ExprNode{start, BoolLitExpr{true}});
        case TokenKind::KwFalse:
            advance();
            return ast_.exprs.emplace(ExprNode{start, BoolLitExpr{false}});
        case TokenKind::KwNull:
            advance();
            return ast_.exprs.emplace(ExprNode{start, NullLitExpr{}});
        case TokenKind::KwSizeof: {
            advance();
            expect(TokenKind::LParen, "'('");
            TypeExprId ty = parse_type();
            SourceSpan end = cur().span;
            expect(TokenKind::RParen, "')'");
            return ast_.exprs.emplace(ExprNode{SourceSpan::merge(start, end), SizeofExpr{ty}});
        }
        case TokenKind::KwAlignof: {
            advance();
            expect(TokenKind::LParen, "'('");
            TypeExprId ty = parse_type();
            SourceSpan end = cur().span;
            expect(TokenKind::RParen, "')'");
            return ast_.exprs.emplace(ExprNode{SourceSpan::merge(start, end), AlignofExpr{ty}});
        }
        case TokenKind::KwOffsetof: {
            advance();
            expect(TokenKind::LParen, "'('");
            TypeExprId ty = parse_type();
            expect(TokenKind::Comma, "','");
            std::string_view fld = is_ident_like(cur().kind) ? advance().text : "";
            SourceSpan end = cur().span;
            expect(TokenKind::RParen, "')'");
            return ast_.exprs.emplace(
                ExprNode{SourceSpan::merge(start, end), OffsetofExpr{ty, fld}});
        }
        case TokenKind::KwFields: {
            advance();
            expect(TokenKind::LParen, "'('");
            TypeExprId ty = parse_type();
            SourceSpan end = cur().span;
            expect(TokenKind::RParen, "')'");
            return ast_.exprs.emplace(ExprNode{SourceSpan::merge(start, end), FieldsExpr{ty}});
        }
        case TokenKind::Ident:
        case TokenKind::DotIdent: {
            Token id = advance();
            if (match_tok(TokenKind::LParen)) {
                std::vector<ExprId> args;
                while (!at_eof() && !check(TokenKind::RParen)) {
                    args.push_back(parse_expr());
                    if (!match_tok(TokenKind::Comma)) break;
                }
                SourceSpan end = cur().span;
                expect(TokenKind::RParen, "')'");
                return ast_.exprs.emplace(ExprNode{
                    SourceSpan::merge(id.span, end),
                    CallExpr{id.text, ast_.expr_lists.add(args)},
                });
            }
            return ast_.exprs.emplace(ExprNode{id.span, IdentExpr{id.text}});
        }
        default:
            diag_.error(gen::diag_id(gen::DiagCode::E0013), cur().span,
                        std::format("expected expression, found '{}'", cur().text));
            return ExprId::invalid();
    }
}

// ---- AST Dumper ----

std::string dump_ast(const AstContext& ast) {
    std::string out;
    auto indent = [&](int d) { out.append(static_cast<std::size_t>(d) * 2, ' '); };

    auto dump_stmt = [&](auto&& self, StmtId sid, int d) -> void {
        if (!sid.is_valid()) return;
        indent(d);
        match(
            ast.stmts[sid].kind,
            [&](const LabelStmt& s) { out += std::format("Label({})\n", s.name); },
            [&](const RegDeclStmt& s) {
                out += std::format("RegDecl({} = {})\n", s.name, s.is_auto ? "auto" : s.phys_reg);
            },
            [&](const LocalDeclStmt& s) { out += std::format("Local({})\n", s.name); },
            [&](const ScopeStmt& s) {
                out += "Scope\n";
                for (StmtId c : ast.stmt_lists.get(s.body)) self(self, c, d + 1);
            },
            [&](const InstStmt& s) {
                out += std::format("Inst({} ops={}{})\n", s.mnemonic, s.operands.size(),
                                   s.flag_out.empty() ? "" : std::format(" -> {}", s.flag_out));
            },
            [&](const CallStmt& s) {
                out += std::format("Call({} args={}{}{})\n", s.callee, s.args.size(),
                                   s.ignore_result ? " ignore" : "",
                                   s.else_label.empty() ? "" : std::format(" else {}", s.else_label));
            },
            [&](const ReturnStmt&) { out += "Return\n"; },
            [&](const IfStmt& s) {
                out += "If\n";
                for (StmtId c : ast.stmt_lists.get(s.then_body)) self(self, c, d + 1);
                if (!s.else_body.empty()) {
                    indent(d);
                    out += "Else\n";
                    for (StmtId c : ast.stmt_lists.get(s.else_body)) self(self, c, d + 1);
                }
            },
            [&](const WhileStmt& s) {
                out += "While\n";
                for (StmtId c : ast.stmt_lists.get(s.body)) self(self, c, d + 1);
            },
            [&](const LoopStmt& s) {
                out += "Loop\n";
                for (StmtId c : ast.stmt_lists.get(s.body)) self(self, c, d + 1);
            },
            [&](const BreakStmt&) { out += "Break\n"; },
            [&](const ContinueStmt&) { out += "Continue\n"; },
            [&](const MatchStmt& s) {
                out += std::format("Match(arms={})\n", s.arms.size());
            },
            [&](const UncheckedStmt& s) {
                out += std::format("Unchecked(n={})\n", s.checks.size());
                for (StmtId c : ast.stmt_lists.get(s.body)) self(self, c, d + 1);
            },
            [&](const RawAsmStmt& s) {
                out += "RawAsm\n";
                for (StmtId c : ast.stmt_lists.get(s.body)) self(self, c, d + 1);
            },
            [&](const OptimizeStmt& s) {
                out += "Optimize\n";
                for (StmtId c : ast.stmt_lists.get(s.body)) self(self, c, d + 1);
            },
            [&](const ComptimeIfStmt&) { out += "ComptimeIf\n"; },
            [&](const ComptimeForStmt& s) { out += std::format("ComptimeFor({})\n", s.var_name); },
            [&](const StaticAssertStmt&) { out += "StaticAssert\n"; },
            [&](const AssignSugarStmt&) { out += "AssignSugar\n"; });
    };

    for (DeclId did : ast.root_decls) {
        match(
            ast.decls[did].kind,
            [&](const ImportDecl& d) { out += std::format("Import(\"{}\")\n", d.path); },
            [&](const ConstDecl& d) { out += std::format("Const({})\n", d.name); },
            [&](const StaticAssertDecl&) { out += "StaticAssert\n"; },
            [&](const StructDecl& d) {
                out += std::format("{}({}, fields={})\n", d.is_union ? "Union" : "Struct",
                                   d.name, d.fields.size());
            },
            [&](const EnumDecl& d) {
                out += std::format("Enum({}, variants={})\n", d.name, d.variants.size());
            },
            [&](const BitstructDecl& d) {
                out += std::format("Bitstruct({}, fields={})\n", d.name, d.fields.size());
            },
            [&](const StaticDecl& d) { out += std::format("Static({})\n", d.name); },
            [&](const FnDecl& d) {
                out += std::format("{}Fn({}, abi={})\n", d.is_extern ? "Extern" : "", d.name,
                                   d.abi);
                for (StmtId s : ast.stmt_lists.get(d.body)) dump_stmt(dump_stmt, s, 1);
            },
            [&](const ContextDecl& d) {
                out += std::format("Context({}, bindings={})\n", d.name, d.bindings.size());
            },
            [&](const HandlerDecl& d) {
                out += std::format("Handler({} in {})\n", d.name, d.context_name);
                for (StmtId s : ast.stmt_lists.get(d.body)) dump_stmt(dump_stmt, s, 1);
            },
            [&](const MacroDecl& d) {
                out += std::format("Macro({}, params={})\n", d.name, d.params.size());
            },
            [&](const ComptimeIfDecl&) { out += "ComptimeIfDecl\n"; });
    }
    return out;
}

}  // namespace aw::fe
