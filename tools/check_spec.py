#!/usr/bin/env python3
"""Formal specification synchronization & rule-level traceability checker.

Modes:
  --update : Regenerate all `<!-- BEGIN GENERATED: ... -->` sections inside spec/SPEC.md
             directly from spec/lexical.toml and data/{diagnostics,abi/*,isa/*_pseudo}.toml.
  --check  : Enforce zero drift in CI:
               1. All generated sections in spec/SPEC.md match SSoT tables byte-for-byte.
               2. All `r[aw.*]` rule IDs in spec/SPEC.md are unique and well-formed.
               3. Every diagnostic in data/diagnostics.toml links to a valid `r[aw.*]` rule.
               4. Every `r[aw.*]` rule in spec/SPEC.md is mapped in spec/conformance.toml
                  to existing test files whose contents match all declared evidence patterns.
"""

from __future__ import annotations

import argparse
from collections import defaultdict
from pathlib import Path
import re
import sys
import tomllib


RULE_RE = re.compile(r"^r\[(aw\.[a-z0-9_]+(?:\.[a-z0-9_]+)+)\]\s*$", re.MULTILINE)
GEN_BLOCK_RE = re.compile(
    r"(<!-- BEGIN GENERATED: ([a-z0-9_]+) -->\n)(.*?)(<!-- END GENERATED: \2 -->)",
    re.DOTALL,
)


def render_keywords_table(spec_dir: Path) -> str:
    data = tomllib.loads((spec_dir / "lexical.toml").read_text(encoding="utf-8"))
    by_group: dict[str, list[str]] = defaultdict(list)
    for kw in sorted(data["keyword"], key=lambda k: k["text"]):
        by_group[kw["group"]].append(f"`{kw['text']}`")
    lines = ["| Group | Reserved Keywords |", "|---|---|"]
    for grp in sorted(by_group):
        lines.append(f"| `{grp}` | {', '.join(by_group[grp])} |")
    return "\n".join(lines)


def render_precedence_table(spec_dir: Path) -> str:
    data = tomllib.loads((spec_dir / "lexical.toml").read_text(encoding="utf-8"))
    by_prec: dict[int, list[str]] = defaultdict(list)
    for op in data["operator"]:
        p = op.get("prec", 0)
        if p > 0:
            by_prec[p].append(f"`{op['text']}`")
    lines = ["| Precedence | Associativity | Operators |", "|---:|---|---|"]
    for p in sorted(by_prec, reverse=True):
        lines.append(f"| {p} | Left | {', '.join(by_prec[p])} |")
    return "\n".join(lines)


def render_abis_table(data_dir: Path) -> str:
    lines = [
        "| ABI | Arch | Int Args | Int Ret | Stack Align | Shadow Space | Red Zone |",
        "|---|---|---|---|---:|---:|---:|",
    ]
    for p in sorted((data_dir / "abi").glob("*.toml")):
        d = tomllib.loads(p.read_text(encoding="utf-8"))
        name = d["name"]
        arch = d["arch"]
        iargs = ", ".join(d.get("int_args", []))
        irets = ", ".join(d.get("int_rets", []))
        salign = d.get("stack_align", 16)
        shadow = d.get("shadow_space", 0)
        rz = d.get("red_zone", 0)
        lines.append(f"| `{name}` | `{arch}` | `{iargs}` | `{irets}` | {salign} | {shadow} | {rz} |")
    return "\n".join(lines)


def render_pseudos_table(data_dir: Path) -> str:
    x86 = {p["name"]: p for p in tomllib.loads((data_dir / "isa" / "x86_64_pseudo.toml").read_text(encoding="utf-8"))["pseudo"]}
    arm = {p["name"]: p for p in tomllib.loads((data_dir / "isa" / "aarch64_pseudo.toml").read_text(encoding="utf-8"))["pseudo"]}
    names = sorted(set(x86) | set(arm))
    lines = [
        "| Pseudo-Op | Arity | x86-64 Lowering | AArch64 Lowering |",
        "|---|---:|---|---|",
    ]
    for name in names:
        arity = x86.get(name, arm.get(name))["arity"]
        arity_s = "variadic" if arity < 0 else str(arity)
        xl = f"`{x86[name]['lowering']}`" if name in x86 else "—"
        al = f"`{arm[name]['lowering']}`" if name in arm else "—"
        lines.append(f"| `{name}` | {arity_s} | {xl} | {al} |")
    return "\n".join(lines)


def render_diagnostics_table(data_dir: Path) -> str:
    diags = tomllib.loads((data_dir / "diagnostics.toml").read_text(encoding="utf-8"))["diag"]
    lines = [
        "| Code | Severity | Category | Spec Rule | Description |",
        "|---|---|---|---|---|",
    ]
    for d in diags:
        rule = d.get("spec_rule", "")
        lines.append(
            f"| `{d['code']}` | {d['severity']} | `{d['category']}` | `r[{rule}]` | {d['template']} |"
        )
    return "\n".join(lines)


def build_generated_sections(spec_dir: Path, data_dir: Path) -> dict[str, str]:
    return {
        "keywords": render_keywords_table(spec_dir),
        "precedence": render_precedence_table(spec_dir),
        "abis": render_abis_table(data_dir),
        "pseudos": render_pseudos_table(data_dir),
        "diagnostics": render_diagnostics_table(data_dir),
    }


def apply_generated_sections(spec_text: str, sections: dict[str, str]) -> str:
    def repl(m: re.Match[str]) -> str:
        name = m.group(2)
        if name not in sections:
            raise KeyError(f"Unknown generated section '{name}' in spec/SPEC.md")
        return f"{m.group(1)}{sections[name]}\n{m.group(4)}"

    return GEN_BLOCK_RE.sub(repl, spec_text)


def main() -> int:
    ap = argparse.ArgumentParser(description="Check or update spec/SPEC.md SSoT synchronization")
    ap.add_argument("--spec-dir", type=Path, default=Path("spec"))
    ap.add_argument("--data-dir", type=Path, default=Path("data"))
    ap.add_argument("--update", action="store_true", help="Regenerate synced tables in spec/SPEC.md")
    ap.add_argument("--check", action="store_true", help="Verify sync and rule traceability")
    args = ap.parse_args()

    spec_path = args.spec_dir / "SPEC.md"
    conf_path = args.spec_dir / "conformance.toml"
    spec_text = spec_path.read_text(encoding="utf-8")
    sections = build_generated_sections(args.spec_dir, args.data_dir)

    if args.update:
        updated = apply_generated_sections(spec_text, sections)
        spec_path.write_text(updated, encoding="utf-8")
        print(f"[SPEC] Updated {len(sections)} generated section(s) in {spec_path}")
        if not args.check:
            return 0
        spec_text = updated

    failures = 0

    # 1. Verify all generated sections are present and strictly in sync
    found_sections = set(m.group(2) for m in GEN_BLOCK_RE.finditer(spec_text))
    missing_sections = sorted(set(sections) - found_sections)
    if missing_sections:
        print(f"[SPEC FAIL] Missing generated section markers in {spec_path}: {missing_sections}",
              file=sys.stderr)
        failures += 1
    else:
        expected = apply_generated_sections(spec_text, sections)
        if expected != spec_text:
            print(f"[SPEC FAIL] Generated tables in {spec_path} are out of date; run "
                  "`python3 tools/check_spec.py --update`", file=sys.stderr)
            failures += 1

    # 2. Extract and validate uniqueness of all r[aw.*] rule IDs
    raw_rules = RULE_RE.findall(spec_text)
    seen: set[str] = set()
    dups: list[str] = []
    for rid in raw_rules:
        if rid in seen:
            dups.append(rid)
        seen.add(rid)
    if dups:
        print(f"[SPEC FAIL] Duplicate rule IDs in {spec_path}: {sorted(set(dups))}", file=sys.stderr)
        failures += 1

    # 3. Verify every diagnostic in data/diagnostics.toml links to a valid r[aw.*] rule
    diags = tomllib.loads((args.data_dir / "diagnostics.toml").read_text(encoding="utf-8"))["diag"]
    for d in diags:
        rid = d.get("spec_rule", "")
        if not rid or rid not in seen:
            print(f"[SPEC FAIL] Diagnostic {d['code']} references unknown spec_rule '{rid}'",
                  file=sys.stderr)
            failures += 1

    # 4. Verify 100% rule-level test traceability via spec/conformance.toml
    conf = tomllib.loads(conf_path.read_text(encoding="utf-8"))
    mapped_rules: dict[str, dict] = {}
    for entry in conf.get("rule", []):
        rid = entry["id"]
        if rid in mapped_rules:
            print(f"[SPEC FAIL] Duplicate conformance entry for '{rid}'", file=sys.stderr)
            failures += 1
        mapped_rules[rid] = entry

    unmapped = sorted(seen - set(mapped_rules))
    stale = sorted(set(mapped_rules) - seen)
    if unmapped:
        print(f"[SPEC FAIL] Spec rules missing from {conf_path}: {unmapped}", file=sys.stderr)
        failures += 1
    if stale:
        print(f"[SPEC FAIL] Conformance entries referencing nonexistent spec rules: {stale}",
              file=sys.stderr)
        failures += 1

    file_cache: dict[Path, str] = {}
    for rid, entry in sorted(mapped_rules.items()):
        files = [Path(p) for p in entry.get("tests", [])]
        patterns = entry.get("patterns", [])
        if not files:
            print(f"[SPEC FAIL] Rule '{rid}' has no test files listed", file=sys.stderr)
            failures += 1
            continue
        corpus_parts: list[str] = []
        for fp in files:
            if not fp.exists():
                print(f"[SPEC FAIL] Rule '{rid}' references missing test file '{fp}'", file=sys.stderr)
                failures += 1
                continue
            if fp not in file_cache:
                file_cache[fp] = fp.read_text(encoding="utf-8", errors="ignore")
            corpus_parts.append(file_cache[fp])
        corpus = "\n".join(corpus_parts)
        for pat in patterns:
            if pat not in corpus:
                print(f"[SPEC FAIL] Rule '{rid}' evidence pattern {pat!r} not found in {[str(p) for p in files]}",
                      file=sys.stderr)
                failures += 1

    if failures:
        print(f"[SPEC] FAILED ({failures} error(s))", file=sys.stderr)
        return 1

    print(
        f"[SPEC] OK: {len(seen)} normative r[aw.*] rules, {len(diags)} diagnostics linked, "
        f"{len(sections)} synced tables, 100% conformance traceability verified"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
