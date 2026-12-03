#include "core/bits.hpp"
#include "core/diag.hpp"
#include "core/handles.hpp"
#include "core/intern.hpp"
#include "core/overloaded.hpp"
#include "core/source.hpp"
#include "core/version.hpp"
#include "tests/test_harness.hpp"

#include <string>
#include <variant>

using namespace aw;

namespace {
struct DummyTag {};
using DummyId = Id<DummyTag>;
}  // namespace

AW_TEST(core, handles_and_arena) {
    Arena<int, DummyId> arena;
    AW_CHECK(arena.empty());
    DummyId invalid = DummyId::invalid();
    AW_CHECK(!invalid.is_valid());
    AW_CHECK(!static_cast<bool>(invalid));

    DummyId a = arena.emplace(10);
    DummyId b = arena.push(20);
    AW_CHECK(a.is_valid());
    AW_CHECK(a < b);
    AW_CHECK_EQ(arena[a], 10);
    AW_CHECK_EQ(arena[b], 20);

    std::array<int, 3> more = {30, 40, 50};
    auto range = arena.push_range(more);
    AW_CHECK_EQ(range.size(), 3u);
    auto sl = arena.slice(range);
    AW_CHECK_EQ(sl[0], 30);
    AW_CHECK_EQ(sl[2], 50);

    int sum = 0;
    for (DummyId id : range) sum += arena[id];
    AW_CHECK_EQ(sum, 120);
}

AW_TEST(core, list_pool) {
    ListPool<uint32_t> pool;
    std::array<uint32_t, 2> a = {7, 8};
    std::array<uint32_t, 3> b = {9, 10, 11};
    auto sa = pool.add(a);
    auto sb = pool.add(b);
    AW_CHECK_EQ(pool.get(sa).size(), 2u);
    AW_CHECK_EQ(pool.get(sa)[1], 8u);
    AW_CHECK_EQ(pool.get(sb)[2], 11u);
}

AW_TEST(core, bitset_constexpr_and_ops) {
    constexpr BitSet<128> a = BitSet<128>::single(5) | BitSet<128>::single(70);
    constexpr BitSet<128> b = BitSet<128>::single(70) | BitSet<128>::single(127);
    static_assert(a.test(5) && a.test(70) && !a.test(6));
    static_assert(a.count() == 2);
    static_assert((a & b).count() == 1);
    static_assert((a & b).test(70));
    static_assert(a.intersects(b));
    static_assert(!a.difference(b).test(70));
    static_assert(a.difference(b).test(5));

    std::vector<std::size_t> bits;
    a.for_each_set([&](std::size_t bit) { bits.push_back(bit); });
    AW_REQUIRE(bits.size() == 2);
    AW_CHECK_EQ(bits[0], 5u);
    AW_CHECK_EQ(bits[1], 70u);

    static_assert(fits_signed<8>(-128));
    static_assert(fits_signed<8>(127));
    static_assert(!fits_signed<8>(128));
    static_assert(fits_unsigned<12>(4095));
    static_assert(!fits_unsigned<12>(4096));
    static_assert(sign_extend<8>(0xFF) == -1);
}

AW_TEST(core, bytebuf_and_leb128) {
    ByteBuf bb;
    bb.emit_u16_le(0x1234);
    bb.emit_u32_le(0xDEADBEEFu);
    bb.patch_u16_le(0, 0x5678);
    AW_REQUIRE(bb.size() == 6);
    AW_CHECK_EQ(bb.bytes()[0], 0x78);
    AW_CHECK_EQ(bb.bytes()[1], 0x56);
    AW_CHECK_EQ(bb.bytes()[2], 0xEF);
    AW_CHECK_EQ(bb.bytes()[5], 0xDE);

    ByteBuf leb;
    leb.emit_uleb128(624485);
    AW_REQUIRE(leb.size() == 3);
    AW_CHECK_EQ(leb.bytes()[0], 0xE5);
    AW_CHECK_EQ(leb.bytes()[1], 0x8E);
    AW_CHECK_EQ(leb.bytes()[2], 0x26);

    ByteBuf sleb;
    sleb.emit_sleb128(-123456);
    AW_REQUIRE(sleb.size() == 3);
    AW_CHECK_EQ(sleb.bytes()[0], 0xC0);
    AW_CHECK_EQ(sleb.bytes()[1], 0xBB);
    AW_CHECK_EQ(sleb.bytes()[2], 0x78);
}

AW_TEST(core, string_interner) {
    StringInterner interner;
    SymStr s1 = interner.intern("rax");
    SymStr s2 = interner.intern("rbx");
    SymStr s3 = interner.intern("rax");
    AW_CHECK_EQ(s1, s3);
    AW_CHECK(s1 != s2);
    AW_CHECK_EQ(interner.view(s1), std::string_view{"rax"});
    AW_CHECK_EQ(interner.lookup("rbx"), s2);
    AW_CHECK(!interner.lookup("missing").is_valid());
}

AW_TEST(core, source_and_diagnostics) {
    SourceManager sm;
    FileId fid = sm.add_file("demo.aw", "fn foo() {\n    mov rax, [obj.bad]\n}\n");
    SourceSpan span{fid, 24, 9};
    auto lc = sm.line_col(span);
    AW_CHECK_EQ(lc.line, 2u);
    AW_CHECK_EQ(lc.col, 14u);
    AW_CHECK_EQ(sm.file(fid).slice(span), std::string_view{"[obj.bad]"});

    DiagEngine diag;
    auto err = diag.error("E0101", span, "width mismatch on field 'bad'",
                          "expected 32-bit operand", "use eax instead of rax");
    AW_CHECK(diag.has_errors());
    AW_CHECK_EQ(diag.error_count(), 1u);
    AW_CHECK_EQ(err.index, 0u);

    std::string rendered = diag.render_all(sm);
    AW_CHECK(rendered.find("error[E0101]: width mismatch") != std::string::npos);
    AW_CHECK(rendered.find("demo.aw:2:14") != std::string::npos);
    AW_CHECK(rendered.find("^^^^^^^^^ expected 32-bit operand") != std::string::npos);
    AW_CHECK(rendered.find("= help: use eax instead of rax") != std::string::npos);

    Result<int> r = unexpected(err);
    AW_CHECK(!r.has_value());
    AW_CHECK_EQ(r.value_or(42), 42);

    Result<int> ok = 10;
    auto doubled = ok.transform([](int x) { return x * 2; });
    AW_CHECK(doubled.has_value());
    AW_CHECK_EQ(*doubled, 20);
}

AW_TEST(core, overloaded_match) {
    std::variant<int, std::string_view> v = std::string_view{"x86_64"};
    std::size_t len = match(
        v,
        [](int x) -> std::size_t { return static_cast<std::size_t>(x); },
        [](std::string_view s) -> std::size_t { return s.size(); });
    AW_CHECK_EQ(len, 6u);
}

AW_TEST(core, version_constants) {
    AW_CHECK_EQ(kVersionMajor, 0);
    AW_CHECK_EQ(kVersionMinor, 5);
    AW_CHECK_EQ(kVersionPatch, 0);
    AW_CHECK_EQ(kVersionString, std::string_view{"0.5.0"});
    AW_CHECK(std::string_view{kAsmwiseVersionBanner}.starts_with("asmwise 0.5.0 "));
    AW_CHECK(std::string_view{kAsm2AwVersionBanner}.starts_with("asm2aw 0.5.0 "));
}
