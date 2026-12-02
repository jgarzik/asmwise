#include "core/overloaded.hpp"
#include "frontend/loader.hpp"
#include "sema/comptime.hpp"
#include "sema/resolver.hpp"
#include "tests/test_harness.hpp"

#include <filesystem>
#include <fstream>

using namespace aw;

AW_TEST(sema, struct_layouts_bitstructs_comptime_and_statics) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);

    auto mod = loader.load_memory("types.aw", R"(
const BASE_VAL: u64 = 16

struct PyObject layout(explicit) {
    ob_ref_local:  u32         @ 0
    ob_ref_shared: atomic<u32> @ 4
    ob_mutex:      u32         @ 8
    guarded(ob_mutex) {
        ob_type:   ptr<u64>    @ 16
    }
}

static_assert sizeof(PyObject) == 24
static_assert offsetof(PyObject, ob_type) == 16
static_assert alignof(PyObject) == 8

bitstruct Value: u64 {
    payload: bits<60> @ 0
    tag:     bits<4>  @ 60
}

static_assert Value.tag.shift == 60
static_assert Value.tag.width == 4

enum Op: u8 {
    OP_NOP = 0,
    OP_ADD = 1,
}

static_assert OP_ADD == 1

static obj_init: PyObject = {
    ob_ref_local: 42,
    ob_type: &obj_init,
    ..zero
}

static dispatch: [ptr<void> : 4] = {
    OP_NOP: &handler_a,
    OP_ADD: &handler_b,
    ..&handler_default
}

macro INCREF(target: reg) clobbers(flags) {
.loop:
    add target, 1
    jnz .loop
}

pub fn test_fn(x: u64 @ rdi) -> u64 @ rax abi(sysv64) {
    INCREF rdi
    comptime if is_x86_64 {
        mov rax, rdi
    } else {
        mov x0, x1
    }
    comptime for f in fields(PyObject) {
        nop
    }
    return
}
)");
    AW_REQUIRE(mod.has_value());
    if (diag.has_errors()) {
        std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    }
    AW_REQUIRE(!diag.has_errors());

    sema::Resolver resolver(ast, interner, diag, sema::TargetEnv{});
    auto hir = resolver.resolve(loader, *mod);
    if (diag.has_errors()) {
        std::fprintf(stderr, "%s\n", diag.render_all(sm).c_str());
    }
    AW_REQUIRE(!diag.has_errors());

    // Check PyObject layout
    sema::TypeId py_ty = hir.types.lookup_named("PyObject");
    AW_REQUIRE(py_ty.is_valid());
    AW_CHECK_EQ(hir.types.size_of(py_ty), 24u);

    // Check static initializer bytes & relocations
    auto* obj_st = hir.find_static("obj_init");
    AW_REQUIRE(obj_st != nullptr);
    AW_CHECK_EQ(obj_st->data.size(), 24u);
    AW_CHECK_EQ(obj_st->data[0], 42u);
    AW_CHECK_EQ(obj_st->relocs.size(), 1u);
    AW_CHECK_EQ(obj_st->relocs[0].offset, 16u);
    AW_CHECK_EQ(obj_st->relocs[0].symbol, std::string{"obj_init"});

    auto* disp_st = hir.find_static("dispatch");
    AW_REQUIRE(disp_st != nullptr);
    AW_CHECK_EQ(disp_st->data.size(), 32u);
    AW_CHECK_EQ(disp_st->relocs.size(), 4u);  // 2 explicit + 2 default

    // Check macro hygiene & comptime expansion in test_fn:
    // INCREF -> 3 stmts (.loop, add, jnz) + 1 (mov rax, rdi) + 4 (comptime for 4 fields) + 1 (return) = 9
    auto* fn = hir.find_fn("test_fn");
    AW_REQUIRE(fn != nullptr);
    AW_CHECK_EQ(fn->body.size(), 9u);
    // Macro clobber effect attached to last macro statement (index 2)
    AW_CHECK(hir.stmt_macro_effects.contains(fn->body[2].raw));
    // Hygienic label renamed from `.loop`
    auto* lbl = std::get_if<fe::LabelStmt>(&ast.stmts[fn->body[0]].kind);
    AW_REQUIRE(lbl != nullptr);
    AW_CHECK(lbl->name != ".loop");
    AW_CHECK(lbl->name.starts_with(".__m"));
}

AW_TEST(sema, detects_layout_overlap_static_assert_and_macro_arg_errors) {
    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);

    auto mod = loader.load_memory("bad.aw", R"(
struct Bad layout(explicit) {
    a: u64 @ 0
    b: u32 @ 4
}
static_assert 1 == 2, "math broke"
macro NEED_REG(r: reg) {
    inc r
}
fn bad_fn() abi(aapcs64) {
    NEED_REG 123
}
)");
    AW_REQUIRE(mod.has_value());
    sema::Resolver resolver(ast, interner, diag, sema::TargetEnv{});
    auto hir = resolver.resolve(loader, *mod);
    (void)hir;

    bool has_e0202 = false, has_e0111 = false, has_e0400 = false, has_e0122 = false;
    for (const auto& d : diag.all()) {
        if (d.code == "E0202") has_e0202 = true;
        if (d.code == "E0111") has_e0111 = true;
        if (d.code == "E0400") has_e0400 = true;
        if (d.code == "E0122") has_e0122 = true;
    }
    AW_CHECK(has_e0202);
    AW_CHECK(has_e0111);
    AW_CHECK(has_e0400);
    AW_CHECK(has_e0122);
}

AW_TEST(sema, semantic_module_imports_and_cycle_detection) {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "asmwise_mod_test";
    fs::create_directories(tmp);
    ScopeExit cleanup([&]() {
        std::error_code ec;
        fs::remove_all(tmp, ec);
    });

    {
        std::ofstream(tmp / "defs.aw") << "pub const ANSWER: u64 = 42\npub struct Pair { a: u64, b: u64 }\n";
        std::ofstream(tmp / "main.aw") << "import \"defs.aw\"\nstatic_assert ANSWER == 42\nstatic_assert sizeof(Pair) == 16\n";
    }

    SourceManager sm;
    fe::AstContext ast;
    StringInterner interner;
    DiagEngine diag;
    fe::ModuleLoader loader(sm, ast, diag);
    auto root = loader.load_file((tmp / "main.aw").string());
    AW_REQUIRE(root.has_value());
    sema::Resolver resolver(ast, interner, diag, sema::TargetEnv{});
    auto hir = resolver.resolve(loader, *root);
    AW_CHECK(!diag.has_errors());
    AW_CHECK_EQ(hir.consts.at("ANSWER"), 42);

    // Cycle test
    {
        std::ofstream(tmp / "a.aw") << "import \"b.aw\"\n";
        std::ofstream(tmp / "b.aw") << "import \"a.aw\"\n";
    }
    DiagEngine diag2;
    fe::ModuleLoader loader2(sm, ast, diag2);
    auto cyc = loader2.load_file((tmp / "a.aw").string());
    (void)cyc;
    bool has_e0101 = false;
    for (const auto& d : diag2.all()) {
        if (d.code == "E0101") has_e0101 = true;
    }
    AW_CHECK(has_e0101);
}
