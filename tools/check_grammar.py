#!/usr/bin/env python3
"""Zero-dependency Packrat PEG oracle & differential parser fuzzer for spec/grammar.peg.

Verifies in CI:
  1. spec/grammar.peg is well-formed and synchronized with all keywords in spec/lexical.toml.
  2. Every .aw fixture under tests/ parses cleanly under spec/grammar.peg.
  3. Every concrete .aw/asm code block in docs/USER_GUIDE.md and spec/SPEC.md parses cleanly.
  4. Negative syntax cases are rejected by BOTH spec/grammar.peg and `asmwise --check-syntax`.
  5. Grammar-guided differential fuzzing: 50 deterministically generated valid .aw modules are
     accepted by BOTH spec/grammar.peg and `asmwise --check-syntax` (zero drift / zero hangs).
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile
import tomllib

# Per-invocation limit for asmwise subprocesses; it only guards against hangs. Each call takes
# milliseconds normally, but debug g++ ASan/UBSan builds on arm64 CI runners are about 100x slower
# and run beside the other test suites under `make -j`, which pushed a 5 s limit over the edge.
CLI_TIMEOUT = 60


# ---- PEG AST ----

@dataclass(frozen=True)
class Seq:
    items: tuple[object, ...]

@dataclass(frozen=True)
class Choice:
    alts: tuple[object, ...]

@dataclass(frozen=True)
class Repeat:
    expr: object
    min_count: int
    max_count: int | None  # None = unbounded

@dataclass(frozen=True)
class Pred:
    expr: object
    positive: bool

@dataclass(frozen=True)
class Ref:
    name: str

@dataclass(frozen=True)
class Lit:
    text: str

@dataclass(frozen=True)
class CharClass:
    ranges: tuple[tuple[str, str], ...]
    negated: bool

@dataclass(frozen=True)
class AnyChar:
    pass


# ---- Meta-Parser for spec/grammar.peg ----

class PegMetaParser:
    def __init__(self, src: str) -> None:
        self.src = src
        self.n = len(src)
        self.pos = 0

    def skip_ws(self) -> None:
        while self.pos < self.n:
            c = self.src[self.pos]
            if c in " \t\r\n":
                self.pos += 1
            elif c == "#":
                while self.pos < self.n and self.src[self.pos] != "\n":
                    self.pos += 1
            else:
                break

    def peek_is_rule_start(self) -> bool:
        saved = self.pos
        self.skip_ws()
        m = re.match(r"[A-Za-z_][A-Za-z0-9_]*[ \t]*<-", self.src[self.pos:])
        self.pos = saved
        return m is not None

    def parse_grammar(self) -> dict[str, object]:
        rules: dict[str, object] = {}
        self.skip_ws()
        while self.pos < self.n:
            m = re.match(r"([A-Za-z_][A-Za-z0-9_]*)[ \t]*<-", self.src[self.pos:])
            if not m:
                line = self.src[: self.pos].count("\n") + 1
                raise SyntaxError(f"Expected PEG rule at line {line}: {self.src[self.pos:self.pos+30]!r}")
            name = m.group(1)
            self.pos += m.end()
            expr = self.parse_choice()
            if name in rules:
                raise SyntaxError(f"Duplicate PEG rule '{name}'")
            rules[name] = expr
            self.skip_ws()
        return rules

    def parse_choice(self) -> object:
        alts = [self.parse_seq()]
        while True:
            self.skip_ws()
            if self.pos < self.n and self.src[self.pos] == "/":
                self.pos += 1
                alts.append(self.parse_seq())
            else:
                break
        return alts[0] if len(alts) == 1 else Choice(tuple(alts))

    def parse_seq(self) -> object:
        items: list[object] = []
        while True:
            self.skip_ws()
            if self.pos >= self.n or self.src[self.pos] in ")/":
                break
            if self.peek_is_rule_start():
                break
            items.append(self.parse_prefix())
        if not items:
            return Lit("")
        return items[0] if len(items) == 1 else Seq(tuple(items))

    def parse_prefix(self) -> object:
        self.skip_ws()
        if self.pos < self.n and self.src[self.pos] in "&!":
            pos_pred = self.src[self.pos] == "&"
            self.pos += 1
            return Pred(self.parse_suffix(), pos_pred)
        return self.parse_suffix()

    def parse_suffix(self) -> object:
        atom = self.parse_atom()
        self.skip_ws()
        if self.pos < self.n and self.src[self.pos] in "?*+":
            op = self.src[self.pos]
            self.pos += 1
            if op == "?":
                return Repeat(atom, 0, 1)
            if op == "*":
                return Repeat(atom, 0, None)
            return Repeat(atom, 1, None)
        return atom

    def _read_escape(self) -> str:
        self.pos += 1
        c = self.src[self.pos]
        self.pos += 1
        return {"n": "\n", "r": "\r", "t": "\t", "\\": "\\", "'": "'", '"': '"'}.get(c, c)

    def parse_atom(self) -> object:
        self.skip_ws()
        c = self.src[self.pos]
        if c == "(":
            self.pos += 1
            inner = self.parse_choice()
            self.skip_ws()
            if self.pos >= self.n or self.src[self.pos] != ")":
                raise SyntaxError(f"Unclosed '(' near offset {self.pos}")
            self.pos += 1
            return inner
        if c in ("'", '"'):
            quote = c
            self.pos += 1
            chars: list[str] = []
            while self.pos < self.n and self.src[self.pos] != quote:
                if self.src[self.pos] == "\\":
                    chars.append(self._read_escape())
                else:
                    chars.append(self.src[self.pos])
                    self.pos += 1
            self.pos += 1
            return Lit("".join(chars))
        if c == "[":
            self.pos += 1
            neg = False
            if self.pos < self.n and self.src[self.pos] == "^":
                neg = True
                self.pos += 1
            ranges: list[tuple[str, str]] = []
            while self.pos < self.n and self.src[self.pos] != "]":
                if self.src[self.pos] == "\\":
                    lo = self._read_escape()
                else:
                    lo = self.src[self.pos]
                    self.pos += 1
                if self.pos + 1 < self.n and self.src[self.pos] == "-" and self.src[self.pos + 1] != "]":
                    self.pos += 1
                    if self.src[self.pos] == "\\":
                        hi = self._read_escape()
                    else:
                        hi = self.src[self.pos]
                        self.pos += 1
                    ranges.append((lo, hi))
                else:
                    ranges.append((lo, lo))
            self.pos += 1
            return CharClass(tuple(ranges), neg)
        if c == ".":
            self.pos += 1
            return AnyChar()
        m = re.match(r"[A-Za-z_][A-Za-z0-9_]*", self.src[self.pos:])
        if m:
            self.pos += m.end()
            return Ref(m.group(0))
        raise SyntaxError(f"Unexpected char in PEG grammar at {self.pos}: {c!r}")


# ---- Memoized Packrat Evaluator ----

class PackratParser:
    def __init__(self, rules: dict[str, object]) -> None:
        self.rules = rules

    def parse(self, text: str, start: str = "File") -> tuple[bool, int]:
        n = len(text)
        memo: dict[tuple[str, int], int] = {}
        furthest = 0

        def eval_node(node: object, pos: int) -> int:
            nonlocal furthest
            if isinstance(node, Lit):
                if text.startswith(node.text, pos):
                    end = pos + len(node.text)
                    if end > furthest:
                        furthest = end
                    return end
                return -1
            if isinstance(node, AnyChar):
                if pos < n:
                    if pos + 1 > furthest:
                        furthest = pos + 1
                    return pos + 1
                return -1
            if isinstance(node, CharClass):
                if pos >= n:
                    return -1
                ch = text[pos]
                hit = any(lo <= ch <= hi for lo, hi in node.ranges)
                if hit != node.negated:
                    if pos + 1 > furthest:
                        furthest = pos + 1
                    return pos + 1
                return -1
            if isinstance(node, Ref):
                key = (node.name, pos)
                res = memo.get(key)
                if res is not None:
                    return res
                # Guard against accidental left-recursion
                memo[key] = -1
                res = eval_node(self.rules[node.name], pos)
                memo[key] = res
                return res
            if isinstance(node, Seq):
                cur = pos
                for item in node.items:
                    cur = eval_node(item, cur)
                    if cur < 0:
                        return -1
                return cur
            if isinstance(node, Choice):
                for alt in node.alts:
                    res = eval_node(alt, pos)
                    if res >= 0:
                        return res
                return -1
            if isinstance(node, Repeat):
                cur = pos
                count = 0
                while node.max_count is None or count < node.max_count:
                    nxt = eval_node(node.expr, cur)
                    if nxt < 0 or nxt == cur:
                        break
                    cur = nxt
                    count += 1
                return cur if count >= node.min_count else -1
            if isinstance(node, Pred):
                res = eval_node(node.expr, pos)
                ok = (res >= 0) if node.positive else (res < 0)
                return pos if ok else -1
            raise TypeError(f"Unknown PEG node: {node!r}")

        sys.setrecursionlimit(max(sys.getrecursionlimit(), 10000))
        res = eval_node(Ref(start), 0)
        return (res == n), furthest


def collect_refs(node: object, out: set[str]) -> None:
    if isinstance(node, Ref):
        out.add(node.name)
    elif isinstance(node, Seq):
        for it in node.items:
            collect_refs(it, out)
    elif isinstance(node, Choice):
        for alt in node.alts:
            collect_refs(alt, out)
    elif isinstance(node, (Repeat, Pred)):
        collect_refs(node.expr, out)


def format_pos(text: str, pos: int) -> str:
    line = text[:pos].count("\n") + 1
    col = pos - (text.rfind("\n", 0, pos) + 1) + 1
    line_text = text.splitlines()[line - 1] if line - 1 < len(text.splitlines()) else ""
    return f"line {line}, col {col}: {line_text.strip()!r}"


# ---- Deterministic Grammar-Guided Differential Fuzzer ----

def generate_fuzz_module(rng: random.Random, idx: int) -> str:
    regs_x86 = ["rax", "rbx", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11"]
    types = ["u8", "u16", "u32", "u64", "i32", "i64", "ptr<u64>", "[u8 : 8]"]
    out: list[str] = [f"; generated fuzz module #{idx}"]

    # Const & static_assert
    cval = rng.randint(1, 64)
    out.append(f"const C_{idx}: u64 = ({cval} << 2) + 3")
    out.append(f"static_assert C_{idx} > 0, \"positive\"")

    # Struct / Union / Enum / Bitstruct
    out.append(f"struct S_{idx} layout(explicit) align(8) {{")
    out.append("    a: u32 @ 0")
    out.append("    b: u32 @ 4")
    out.append("    guarded(mu) { c: u64 @ 8 }")
    out.append("}")
    out.append(f"union U_{idx} {{ i: u64, f: f64 }}")
    out.append(f"enum E_{idx} : u8 {{ V0 = 0, V1 = 1, V2 }}")
    out.append(f"bitstruct B_{idx} : u64 {{ tag: bits<4> @ 0, val: bits<12> @ 4 }}")
    out.append(f"static mut DATA_{idx}: [u8 : 4] section(\".data\") = \"ab\\n\\0\"")
    out.append(f"static TBL_{idx}: [fn(u64) -> u64 abi(sysv64) : 1] = {{ 0: &f_{idx} }}")
    out.append(f"comptime if is_x86_64 {{ const ARCH_W_{idx} = 64 }} else {{ const ARCH_W_{idx} = 64 }}")

    # Macro
    out.append(f"macro inc_twice_{idx}(r: reg) clobbers(flags) {{")
    out.append("    inc r")
    out.append("    inc r")
    out.append("}")

    # Context + Handler
    out.append(f"context Ctx_{idx} {{")
    out.append("    pinned base: ptr<u64> @ r12")
    out.append("    scratch: rax, rcx")
    out.append("    exit: ret")
    out.append("}")
    out.append(f"handler h_{idx} in Ctx_{idx} {{")
    out.append("    mov rax, [base]")
    out.append("    ret")
    out.append("}")

    # Extern fn + pub fn with diverse statements, operands, and control flow
    out.append(f"extern fn ext_{idx}(a: u64 @ rdi, b: u64 @ rsi) -> u64 @ rax abi(sysv64) fails(rax == 0)")
    attrs = rng.choice([
        "abi(sysv64) frame(auto)",
        "abi(sysv64) frame(auto) optimize",
        "abi(sysv64) frame(auto) unchecked(stack, liveness)",
    ])
    out.append(f"pub fn f_{idx}(x: {rng.choice(types)} @ rdi, y: u64 @ rsi) -> u64 @ rax {attrs} {{")
    out.append("    local slot: u64 align(8)")
    out.append("    reg tmp: u64 = auto(caller_saved, exclude: rax, rdi)")
    out.append(f"    {rng.choice(regs_x86)} = {rng.choice(regs_x86)}")
    out.append(f"    rax += {rng.randint(1, 15)}")
    out.append("    cmp rdi, 0 -> cf")
    out.append("    je cf, .zero_lbl")
    out.append("    if rdi <s rsi unlikely {")
    out.append("        mov rax, [rdi + rsi*8 + 16]")
    out.append("    } else {")
    out.append("        ignore_result call ext_" + str(idx) + "(rdi, rsi) else .zero_lbl")
    out.append("    }")
    out.append("    while rsi != 0 {")
    out.append("        dec rsi")
    out.append("        if rsi == 1 { break }")
    out.append("    }")
    out.append("    loop { continue }")
    out.append("    stp x29, x30, [sp, #-16]!")
    out.append("    ldr x0, [x1, #16]")
    out.append("    ldp x29, x30, [sp], #16")
    out.append("    movz x0, #0x1234, lsl #16")
    out.append("    match rdi {")
    out.append("        0 => .zero_lbl")
    out.append("        1 => { nop }")
    out.append("        else => { xor eax, eax }")
    out.append("    }")
    out.append("    comptime if is_x86_64 {")
    out.append("        zero rcx")
    out.append("    }")
    out.append("    comptime for fld in fields(S_" + str(idx) + ") {")
    out.append("        add rax, fld.offset")
    out.append("    }")
    out.append("    scope { raw_asm { nop } }")
    out.append("    optimize { mov rdx, 0 }")
    out.append(".zero_lbl:")
    out.append("    return")
    out.append("}")
    return "\n".join(out) + "\n"


NEGATIVE_SYNTAX_CASES: list[tuple[str, str]] = [
    ("stray_rbrace", "}\n}"),
    ("missing_fn_body_brace", "fn foo(x: u64) -> u64 {\n    ret\n"),
    ("bad_top_level_token", "12345 = 67890\n"),
    ("unclosed_string", 'import "unterminated\n'),
    ("missing_colon_struct", "struct Bad { x u64 }\n"),
    ("bad_bitstruct_missing_at", "bitstruct Bad : u64 { a: bits<4> 0 }\n"),
    ("invalid_static_missing_eq", "static X: u64\n"),
    ("unclosed_paren_expr", "const X = (1 + 2\n"),
]


def extract_markdown_aw_blocks(md_path: Path) -> list[tuple[int, str, str]]:
    """Return list of (start_line, fence_tag, code) for fenced asm/aw blocks."""
    lines = md_path.read_text(encoding="utf-8").splitlines()
    blocks: list[tuple[int, str, str]] = []
    i = 0
    while i < len(lines):
        m = re.match(r"^```(asm|aw)\s*$", lines[i].strip())
        if m:
            prev = lines[i - 1].strip() if i > 0 else ""
            if "non-normative" in prev or "syntax-example-only" in prev:
                i += 1
                while i < len(lines) and not lines[i].strip().startswith("```"):
                    i += 1
                i += 1
                continue
            start_line = i + 2
            tag = m.group(1)
            i += 1
            buf: list[str] = []
            while i < len(lines) and not lines[i].strip().startswith("```"):
                buf.append(lines[i])
                i += 1
            code = "\n".join(buf) + "\n"
            # Skip illustrative pseudo-syntax blocks with `...` or `<placeholder>` metavariables
            placeholder_re = re.compile(r"<(?:name|type|expr|pred|reg|arch|abi|label|cond|stmt|op|check|mutex|ctx|N|T)>")
            if "..." not in code and not placeholder_re.search(code):
                blocks.append((start_line, tag, code))
        i += 1
    return blocks


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate spec/grammar.peg against repo and asmwise")
    ap.add_argument("--bin", type=Path, required=True, help="Path to asmwise binary")
    ap.add_argument("--spec-dir", type=Path, default=Path("spec"))
    ap.add_argument("--fuzz-count", type=int, default=50)
    args = ap.parse_args()

    peg_path = args.spec_dir / "grammar.peg"
    lex_path = args.spec_dir / "lexical.toml"

    # 1. Parse spec/grammar.peg & validate rule completeness + keyword sync with spec/lexical.toml
    rules = PegMetaParser(peg_path.read_text(encoding="utf-8")).parse_grammar()
    refs: set[str] = set()
    for expr in rules.values():
        collect_refs(expr, refs)
    missing_rules = sorted(refs - set(rules.keys()))
    if missing_rules:
        print(f"[GRAMMAR FAIL] Undefined PEG rules: {missing_rules}", file=sys.stderr)
        return 1

    lex_data = tomllib.loads(lex_path.read_text(encoding="utf-8"))
    peg_text = peg_path.read_text(encoding="utf-8")
    lex_kws = {kw["text"] for kw in lex_data["keyword"]}
    for kw in sorted(lex_kws):
        rname = f"KW_{kw}"
        if rname not in rules:
            print(f"[GRAMMAR FAIL] Keyword '{kw}' in lexical.toml missing rule '{rname}' in grammar.peg",
                  file=sys.stderr)
            return 1

    kw_match = re.search(r"Keyword\s*<-\s*\((.*?)\)\s*!IdentCont", peg_text, re.S)
    if not kw_match:
        print("[GRAMMAR FAIL] Could not locate `Keyword <- (...) !IdentCont` rule in grammar.peg",
              file=sys.stderr)
        return 1
    peg_kws = set(re.findall(r"'([a-z0-9_]+)'", kw_match.group(1)))
    if peg_kws != lex_kws:
        print(f"[GRAMMAR FAIL] Keyword set mismatch between lexical.toml and grammar.peg: "
              f"missing={sorted(lex_kws - peg_kws)}, extra={sorted(peg_kws - lex_kws)}",
              file=sys.stderr)
        return 1

    # Also verify every binary operator spelling in spec/lexical.toml is present in grammar.peg
    for op in lex_data["operator"]:
        if op.get("prec", 0) > 0 and f"'{op['text']}'" not in peg_text:
            print(f"[GRAMMAR FAIL] Binary operator '{op['text']}' in lexical.toml missing from grammar.peg",
                  file=sys.stderr)
            return 1

    oracle = PackratParser(rules)
    failures = 0

    # 2. Verify all .aw test fixtures parse cleanly under spec/grammar.peg
    aw_files = sorted(Path("tests").rglob("*.aw"))
    for f in aw_files:
        text = f.read_text(encoding="utf-8")
        ok, pos = oracle.parse(text, "File")
        if not ok:
            print(f"[GRAMMAR FAIL] {f} failed spec/grammar.peg at {format_pos(text, pos)}", file=sys.stderr)
            failures += 1

    # 3. Verify concrete .aw/asm code blocks in docs/USER_GUIDE.md and spec/SPEC.md
    doc_checked = 0
    for md in [Path("docs/USER_GUIDE.md"), args.spec_dir / "SPEC.md"]:
        if not md.exists():
            continue
        for line_no, _tag, code in extract_markdown_aw_blocks(md):
            doc_checked += 1
            ok_file, pos_f = oracle.parse(code, "File")
            if ok_file:
                continue
            ok_stmt, pos_s = oracle.parse(code, "StmtList")
            if ok_stmt:
                continue
            print(f"[GRAMMAR FAIL] {md}:{line_no} failed spec/grammar.peg (File@{format_pos(code, pos_f)}, "
                  f"StmtList@{format_pos(code, pos_s)})", file=sys.stderr)
            failures += 1

    # 4. Verify negative syntax cases are rejected by BOTH spec/grammar.peg and asmwise --check-syntax
    with tempfile.TemporaryDirectory(prefix="asmwise_gram_") as td:
        tmp = Path(td)
        for name, bad_src in NEGATIVE_SYNTAX_CASES:
            ok_peg, _ = oracle.parse(bad_src, "File")
            if ok_peg:
                print(f"[GRAMMAR FAIL] Negative case '{name}' unexpectedly accepted by spec/grammar.peg",
                      file=sys.stderr)
                failures += 1
            bad_path = tmp / f"{name}.aw"
            bad_path.write_text(bad_src, encoding="utf-8")
            rc = subprocess.run([str(args.bin), "--check-syntax", str(bad_path)],
                                capture_output=True, text=True, timeout=CLI_TIMEOUT)
            if rc.returncode == 0:
                print(f"[GRAMMAR FAIL] Negative case '{name}' unexpectedly accepted by asmwise --check-syntax",
                      file=sys.stderr)
                failures += 1

        # 5. Deterministic grammar-guided differential fuzzing
        rng = random.Random(2026)
        for i in range(args.fuzz_count):
            src = generate_fuzz_module(rng, i)
            ok_peg, pos = oracle.parse(src, "File")
            if not ok_peg:
                print(f"[GRAMMAR FAIL] Fuzz module #{i} rejected by spec/grammar.peg at {format_pos(src, pos)}",
                      file=sys.stderr)
                failures += 1
                continue
            fpath = tmp / f"fuzz_{i}.aw"
            fpath.write_text(src, encoding="utf-8")
            rc = subprocess.run([str(args.bin), "--check-syntax", str(fpath)],
                                capture_output=True, text=True, timeout=CLI_TIMEOUT)
            if rc.returncode != 0:
                print(f"[GRAMMAR FAIL] Fuzz module #{i} rejected by asmwise --check-syntax:\n{rc.stderr}",
                      file=sys.stderr)
                failures += 1

    if failures:
        print(f"[GRAMMAR] FAILED ({failures} failure(s))", file=sys.stderr)
        return 1

    print(
        f"[GRAMMAR] OK: {len(rules)} PEG rules, {len(aw_files)} test fixtures, "
        f"{doc_checked} doc snippets, {len(NEGATIVE_SYNTAX_CASES)} negative cases, "
        f"{args.fuzz_count}/{args.fuzz_count} fuzz modules verified"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
