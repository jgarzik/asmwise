#!/usr/bin/env python3
"""Verify that the aggregate test suite exercises 100% of tests/feature_matrix.toml."""

from pathlib import Path
import sys
import tomllib


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    matrix_path = root / "tests" / "feature_matrix.toml"
    with matrix_path.open("rb") as f:
        doc = tomllib.load(f)

    # Preload text of all test/tool files per directory
    dir_corpus: dict[str, str] = {}
    def get_corpus(rel_dir: str) -> str:
        if rel_dir not in dir_corpus:
            p = root / rel_dir
            chunks = []
            if p.exists():
                for fp in sorted(p.rglob("*")):
                    if fp.is_file() and fp.suffix in (".cpp", ".hpp", ".aw", ".c", ".py"):
                        chunks.append(fp.read_text(encoding="utf-8", errors="ignore"))
            dir_corpus[rel_dir] = "\n".join(chunks)
        return dir_corpus[rel_dir]

    features = doc.get("feature", [])
    missing = 0
    for feat in features:
        fid = feat["id"]
        corpus = "\n".join(get_corpus(d) for d in feat["search_dirs"])
        unmatched = [pat for pat in feat["patterns"] if pat not in corpus]
        if unmatched:
            print(f"[COV FAIL] {fid}: uncovered pattern(s) {unmatched}", file=sys.stderr)
            missing += 1

    # Also verify all 5 ABI files in data/abi/*.toml are referenced in tests
    abi_corpus = get_corpus("tests")
    for abi_f in sorted((root / "data" / "abi").glob("*.toml")):
        abi_name = abi_f.stem
        if abi_name not in abi_corpus:
            print(f"[COV FAIL] ABI '{abi_name}' has no test references", file=sys.stderr)
            missing += 1

    covered = len(features) - missing
    print(f"[COVERAGE] {covered}/{len(features)} feature-matrix entries verified in aggregate tests")
    return 1 if missing else 0


if __name__ == "__main__":
    raise SystemExit(main())
