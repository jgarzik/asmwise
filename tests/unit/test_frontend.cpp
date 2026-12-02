#include "frontend/ast.hpp"
#include "frontend/lexer.hpp"
#include "frontend/parser.hpp"
#include "tests/test_harness.hpp"

using namespace aw;
using namespace aw::fe;

AW_TEST(frontend, lex_tokens_and_comments) {
    SourceManager sm;
    DiagEngine diag;
    FileId f = sm.add_file("lex.aw", R"(
        ; assembly comment
        // C++ comment
        /* block comment */
        pub fn test(x: u64 @ rdi) -> u64 @ rax {
            if eax <s ebx {
                cmp rax, 0x10_20 -> cmp_flags
                je cmp_flags, .done
            }
        .done:
            zero.noflags rax
            return
        }
    )");
    Lexer lex(sm, f, diag);
    auto toks = lex.tokenize();
    AW_CHECK(!diag.has_errors());
    AW_CHECK(toks.size() > 20);

    bool saw_lts = false, saw_dot_ident = false, saw_hex = false;
    for (const auto& t : toks) {
        if (t.kind == TokenKind::LtS) saw_lts = true;
        if (t.kind == TokenKind::DotIdent && t.text == ".done") saw_dot_ident = true;
        if (t.kind == TokenKind::IntLit && t.int_val == 0x1020) saw_hex = true;
    }
    AW_CHECK(saw_lts);
    AW_CHECK(saw_dot_ident);
    AW_CHECK(saw_hex);
}

AW_TEST(frontend, parse_full_phase1_to_6_surface) {
    SourceManager sm;
    DiagEngine diag;
    FileId f = sm.add_file("full.aw", R"(
import "defs.aw"

const MAGIC: u64 = 0xDEAD + 1

struct PyObject layout(explicit) {
    ob_ref_local:  u32               @ 0
    ob_ref_shared: atomic<u32>       @ 4
    ob_mutex:      u32               @ 8
    guarded(ob_mutex) {
        ob_type:   ptr<u64>          @ 16
    }
}

static_assert sizeof(PyObject) == 24

bitstruct Value: u64 {
    payload: bits<60> @ 0
    tag:     bits<4>  @ 60
}

enum Tag: u8 {
    TAG_INT = 1,
    TAG_PTR = 2,
}

static item_zero: PyObject = {
    ob_ref_local: 1,
    ..zero
}

extern fn malloc(size: usize)
    -> owned<void> @ rax
    abi(sysv64)
    fails(rax == 0)
    must_check

context PythonVM {
    entry: jump
    stack_alignment: 16
    pinned ip: ptr<u8> @ rbx
    input arg: u32 @ ecx
    scratch: rax, rcx, rdx
    exit: dispatch, vm_return
}

macro INCREF(obj: reg) clobbers(flags) {
    add dword [obj], 1
}

pub fn item_new(val: u64 @ rdi)
    -> owned<PyObject> @ rax
    abi(sysv64)
    frame(auto)
{
    local saved: u64
    reg tmp: u64 = auto(caller_saved, exclude: rax, rdx)

    mov [saved], val
    call malloc(sizeof(PyObject)) -> obj else .error
    mov tmp, [saved]
    mov [obj.ob_ref_local], tmp.u32

    if tmp <s 10 unlikely {
        add tmp, 1
    } else {
        sub tmp, 1
    }

    while tmp != 0 {
        dec tmp
    }

    match val {
        TAG_INT => .is_int
        else => .error
    }

    unchecked(stack, flags) {
        cmp rax, rbx -> f
        je f, .is_int
    }

    raw_asm {
        nop
    }

    optimize {
        rax = rbx
        rax += rcx
    }

    comptime if sizeof(PyObject) == 24 {
        zero rdx
    }

.is_int:
    return
.error:
    zero.noflags rax
    return
}

handler op_nop in PythonVM {
    nop
    jmp dispatch
}
)");

    Lexer lex(sm, f, diag);
    auto toks = lex.tokenize();
    AW_REQUIRE(!diag.has_errors());

    AstContext ast;
    Parser parser(toks, ast, diag);
    parser.parse_file(ast.root_decls);
    if (diag.has_errors()) {
        std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    }
    AW_REQUIRE(!diag.has_errors());
    AW_CHECK_EQ(ast.root_decls.size(), 12u);

    std::string dumped = dump_ast(ast);
    AW_CHECK(dumped.find("Struct(PyObject, fields=4)") != std::string::npos);
    AW_CHECK(dumped.find("Bitstruct(Value, fields=2)") != std::string::npos);
    AW_CHECK(dumped.find("Context(PythonVM, bindings=2)") != std::string::npos);
    AW_CHECK(dumped.find("Fn(item_new, abi=sysv64)") != std::string::npos);
    AW_CHECK(dumped.find("Handler(op_nop in PythonVM)") != std::string::npos);
    AW_CHECK(dumped.find("Inst(zero.noflags ops=1)") != std::string::npos);
    AW_CHECK(dumped.find("Inst(cmp ops=2 -> f)") != std::string::npos);
}

AW_TEST(frontend, parse_aarch64_syntax) {
    SourceManager sm;
    DiagEngine diag;
    FileId f = sm.add_file("arm.aw", R"(
pub fn add_pair(a: u64 @ x0, b: u64 @ x1) -> u64 @ x0 abi(aapcs64) frame(auto) {
    stp x29, x30, [sp, #-16]!
    add x0, x0, x1
    subs x2, x0, #10 -> f
    b.eq f, .done
    ldr x3, [x0, #8]
    ldp x29, x30, [sp], #16
.done:
    ret
}
)");
    Lexer lex(sm, f, diag);
    auto toks = lex.tokenize();
    AstContext ast;
    Parser parser(toks, ast, diag);
    parser.parse_file(ast.root_decls);
    if (diag.has_errors()) {
        std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    }
    AW_REQUIRE(!diag.has_errors());
    AW_CHECK_EQ(ast.root_decls.size(), 1u);
    std::string d = dump_ast(ast);
    AW_CHECK(d.find("Inst(b.eq ops=2)") != std::string::npos);
    AW_CHECK(d.find("Inst(subs ops=3 -> f)") != std::string::npos);
}
