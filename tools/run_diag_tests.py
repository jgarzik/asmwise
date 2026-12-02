#!/usr/bin/env python3
"""Run negative diagnostic test fixtures under tests/diagnostics/*.aw.

Each fixture specifies expected diagnostic codes via inline comments:
  // expected-error [E0401]
  // target: x86_64-linux-elf   (optional, defaults to x86_64-linux-elf)
"""

import argparse
from pathlib import Path
import re
import subprocess
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--dir", type=Path, required=True)
    args = ap.parse_args()

    files = sorted(args.dir.glob("*.aw"))
    if not files:
        print("[SKIP] test-diag: no .aw fixtures found")
        return 0

    passed = 0
    failed = 0
    for f in files:
        text = f.read_text(encoding="utf-8")
        m_tgt = re.search(r"//\s*target:\s*(\S+)", text)
        target = m_tgt.group(1) if m_tgt else "x86_64-linux-elf"
        expected_errs = re.findall(r"//\s*expected-(?:error|warning)\s*\[([EW]\d{4})\]", text)
        expect_ok = bool(re.search(r"//\s*expected-ok", text))

        res = subprocess.run(
            [args.bin, "--target", target, "--check", str(f)],
            text=True, capture_output=True,
        )
        combined = res.stdout + res.stderr

        ok = True
        if expect_ok:
            if res.returncode != 0:
                print(f"[DIAG FAIL] {f.name}: expected success, got rc={res.returncode}\n{combined}",
                      file=sys.stderr)
                ok = False
        else:
            if res.returncode == 0 and any(c.startswith("E") for c in expected_errs):
                print(f"[DIAG FAIL] {f.name}: expected error {expected_errs}, but succeeded!",
                      file=sys.stderr)
                ok = False
            for code in expected_errs:
                if f"[{code}]" not in combined:
                    print(f"[DIAG FAIL] {f.name}: missing expected [{code}] in output:\n{combined}",
                          file=sys.stderr)
                    ok = False

        if ok:
            passed += 1
        else:
            failed += 1

    print(f"[DIAG] {passed} passed, {failed} failed ({len(files)} fixtures)")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
