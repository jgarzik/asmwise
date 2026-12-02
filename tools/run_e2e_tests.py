#!/usr/bin/env python3
"""Run end-to-end assemble -> link -> execute & cross-platform object verification tests."""

import argparse
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile


def run_cmd(cmd: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--dir", type=Path, required=True)
    args = ap.parse_args()

    passed = 0
    failed = 0

    with tempfile.TemporaryDirectory(prefix="asmwise_e2e_") as td:
        tmp = Path(td)

        # 1. Native x86-64 Linux ELF64 assemble + C-interop link + execute + DWARF/CFI check
        if platform.system() == "Linux" and platform.machine() == "x86_64":
            for aw_file in sorted(args.dir.glob("*_x86_64.aw")):
                c_driver = aw_file.with_suffix(".c")
                obj_out = tmp / (aw_file.stem + ".o")
                exe_out = tmp / aw_file.stem

                r1 = run_cmd([args.bin, "--target", "x86_64-linux-elf", "-I", str(args.dir),
                              "-o", str(obj_out), str(aw_file)])
                if r1.returncode != 0:
                    print(f"[E2E FAIL] assemble {aw_file.name}:\n{r1.stderr}", file=sys.stderr)
                    failed += 1
                    continue

                if c_driver.exists():
                    cc = shutil.which("clang") or shutil.which("gcc")
                    r2 = run_cmd([cc, "-no-pie", str(c_driver), str(obj_out), "-o", str(exe_out)])
                    if r2.returncode != 0:
                        print(f"[E2E FAIL] link {aw_file.name}:\n{r2.stderr}", file=sys.stderr)
                        failed += 1
                        continue

                    r3 = run_cmd([str(exe_out)])
                    if r3.returncode != 0:
                        print(f"[E2E FAIL] run {aw_file.name} rc={r3.returncode}:\n{r3.stdout}{r3.stderr}",
                              file=sys.stderr)
                        failed += 1
                        continue

                # Structural DWARF v5 + .eh_frame verification via readelf if available
                if shutil.which("readelf"):
                    r4 = run_cmd(["readelf", "-S", str(obj_out)])
                    if ".eh_frame" not in r4.stdout or ".debug_info" not in r4.stdout:
                        print(f"[E2E FAIL] {aw_file.name}: missing .eh_frame or .debug_info",
                              file=sys.stderr)
                        failed += 1
                        continue

                # Also verify Mach-O64 & PE/COFF64 cross-emission from same x86_64 .aw source!
                for triple, ext in [("x86_64-macos-macho", ".macho.o"),
                                    ("x86_64-windows-coff", ".coff.obj")]:
                    cross_out = tmp / (aw_file.stem + ext)
                    rc = run_cmd([args.bin, "--target", triple, "-I", str(args.dir),
                                  "-o", str(cross_out), str(aw_file)])
                    if rc.returncode != 0 or not cross_out.exists() or cross_out.stat().st_size < 64:
                        print(f"[E2E FAIL] cross-emit {triple} {aw_file.name}:\n{rc.stderr}",
                              file=sys.stderr)
                        failed += 1
                        break
                else:
                    passed += 1

        # 2. AArch64 cross-assembly + structural verification across ELF64 / Mach-O64 / COFF64
        for aw_file in sorted(args.dir.glob("*_aarch64.aw")):
            ok = True
            for triple, ext in [("aarch64-linux-elf", ".elf.o"),
                                ("aarch64-macos-macho", ".macho.o"),
                                ("aarch64-windows-coff", ".coff.obj")]:
                out_p = tmp / (aw_file.stem + ext)
                r = run_cmd([args.bin, "--target", triple, "-I", str(args.dir),
                             "-o", str(out_p), str(aw_file)])
                if r.returncode != 0 or not out_p.exists():
                    print(f"[E2E FAIL] aarch64 {triple} {aw_file.name}:\n{r.stderr}", file=sys.stderr)
                    ok = False
                    break
                if triple == "aarch64-linux-elf" and shutil.which("aarch64-linux-gnu-objdump"):
                    rd = run_cmd(["aarch64-linux-gnu-objdump", "-d", str(out_p)])
                    if rd.returncode != 0 or "ret" not in rd.stdout:
                        print(f"[E2E FAIL] aarch64 objdump {aw_file.name}:\n{rd.stdout}{rd.stderr}",
                              file=sys.stderr)
                        ok = False
                        break
            if ok:
                passed += 1
            else:
                failed += 1

    print(f"[E2E] {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
