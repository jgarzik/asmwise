#!/usr/bin/env python3
"""Master build-time codegen driver: spec/*.toml + data/*.{toml,csv} -> build/gen/*.hpp."""

import argparse
from pathlib import Path

from gen_arch_abi import generate_arch_and_abi
from gen_diag import generate_diagnostics
from gen_isa import generate_isa
from gen_lexical import generate_lexical


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate constexpr C++23 tables for asmwise")
    ap.add_argument("--spec", type=Path, default=Path("spec"))
    ap.add_argument("--data", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()

    args.out.mkdir(parents=True, exist_ok=True)
    if (args.spec / "lexical.toml").exists():
        generate_lexical(args.spec, args.out)
    generate_diagnostics(args.data, args.out)
    reg_maps = generate_arch_and_abi(args.data, args.out)
    generate_isa(args.data, args.out, reg_maps)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
