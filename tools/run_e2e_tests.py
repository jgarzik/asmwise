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


def find_c_compiler(host_os: str) -> str | None:
    if host_os == "Darwin":
        # Prefer Apple's system clang on macOS so SDK sysroot resolution works even when
        # Homebrew LLVM precedes /usr/bin in PATH.
        if Path("/usr/bin/clang").is_file():
            return "/usr/bin/clang"
        return shutil.which("clang") or shutil.which("cc")
    return shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")


def verify_debug_and_unwind(obj_path: Path, fmt: str, label: str) -> bool:
    if fmt == "elf":
        if shutil.which("readelf"):
            r = run_cmd(["readelf", "-S", str(obj_path)])
            if r.returncode != 0 or ".eh_frame" not in r.stdout or ".debug_info" not in r.stdout:
                print(f"[E2E FAIL] {label}: missing .eh_frame or .debug_info\n{r.stderr}",
                      file=sys.stderr)
                return False
    elif fmt == "macho":
        if shutil.which("otool"):
            r = run_cmd(["otool", "-l", str(obj_path)])
            has_unwind = "__compact_unwind" in r.stdout or "__eh_frame" in r.stdout
            has_debug = "__debug_info" in r.stdout
            if r.returncode != 0 or not has_unwind or not has_debug:
                print(f"[E2E FAIL] {label}: missing Mach-O unwind or __debug_info\n{r.stderr}",
                      file=sys.stderr)
                return False
    return True


def verify_aarch64_disasm(obj_path: Path, host_os: str, host_arch: str, label: str) -> bool:
    objdump: str | None = shutil.which("aarch64-linux-gnu-objdump")
    if not objdump and host_os == "Linux" and host_arch == "aarch64":
        objdump = shutil.which("objdump")
    if not objdump:
        objdump = shutil.which("llvm-objdump")
    if not objdump:
        return True
    rd = run_cmd([objdump, "-d", str(obj_path)])
    if rd.returncode != 0 or "ret" not in rd.stdout:
        print(f"[E2E FAIL] aarch64 objdump ({objdump}) {label}:\n{rd.stdout}{rd.stderr}",
              file=sys.stderr)
        return False
    return True


def run_native_c_interop(
    aw_file: Path,
    c_driver: Path,
    obj_out: Path,
    exe_out: Path,
    host_os: str,
    host_arch: str,
    cc: str | None,
) -> bool:
    if not c_driver.exists():
        return True
    if not cc:
        print(f"[E2E FAIL] {aw_file.name}: no C compiler available for native link",
              file=sys.stderr)
        return False

    link_cmd = [cc]
    if host_os == "Linux" and host_arch == "x86_64":
        link_cmd.append("-no-pie")
    link_cmd.extend([str(c_driver), str(obj_out), "-o", str(exe_out)])

    r2 = run_cmd(link_cmd)
    if r2.returncode != 0:
        print(f"[E2E FAIL] link {aw_file.name} ({' '.join(link_cmd)}):\n{r2.stderr}",
              file=sys.stderr)
        return False

    r3 = run_cmd([str(exe_out)])
    if r3.returncode != 0:
        print(f"[E2E FAIL] run {aw_file.name} rc={r3.returncode}:\n{r3.stdout}{r3.stderr}",
              file=sys.stderr)
        dis = shutil.which("llvm-objdump") or shutil.which("objdump")
        if dis:
            rd = run_cmd([dis, "-d", "-r", str(obj_out)])
            if rd.stdout:
                print(f"--- {dis} -d -r {obj_out.name} ---\n{rd.stdout}", file=sys.stderr)
        return False
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--dir", type=Path, required=True)
    args = ap.parse_args()

    host_os = platform.system()
    raw_arch = platform.machine().lower()
    if raw_arch in ("x86_64", "amd64"):
        host_arch = "x86_64"
    elif raw_arch in ("aarch64", "arm64"):
        host_arch = "aarch64"
    else:
        host_arch = raw_arch

    native_triple: str | None = None
    if host_os == "Linux" and host_arch in ("x86_64", "aarch64"):
        native_triple = f"{host_arch}-linux-elf"
    elif host_os == "Darwin" and host_arch in ("x86_64", "aarch64"):
        native_triple = f"{host_arch}-macos-macho"

    cc = find_c_compiler(host_os) if native_triple else None

    passed = 0
    failed = 0

    # Verify CLI --version output matches the release version.
    vr = run_cmd([args.bin, "--version"])
    if vr.returncode != 0 or not vr.stdout.startswith("asmwise 0.5.0 "):
        print(f"[E2E FAIL] {args.bin} --version unexpected output: rc={vr.returncode} out={vr.stdout!r} err={vr.stderr!r}",
              file=sys.stderr)
        failed += 1
    else:
        passed += 1

    asm2aw_bin = Path(args.bin).with_name("asm2aw" + Path(args.bin).suffix)
    if asm2aw_bin.is_file():
        vr2 = run_cmd([str(asm2aw_bin), "--version"])
        if vr2.returncode != 0 or not vr2.stdout.startswith("asm2aw 0.5.0 "):
            print(f"[E2E FAIL] {asm2aw_bin} --version unexpected output: rc={vr2.returncode} out={vr2.stdout!r} err={vr2.stderr!r}",
                  file=sys.stderr)
            failed += 1
        else:
            passed += 1

    suites = [
        ("*_x86_64.aw", [
            ("x86_64-linux-elf", ".elf.o", "elf"),
            ("x86_64-macos-macho", ".macho.o", "macho"),
            ("x86_64-windows-coff", ".coff.obj", "coff"),
        ]),
        ("*_aarch64.aw", [
            ("aarch64-linux-elf", ".elf.o", "elf"),
            ("aarch64-macos-macho", ".macho.o", "macho"),
            ("aarch64-windows-coff", ".coff.obj", "coff"),
        ]),
    ]

    with tempfile.TemporaryDirectory(prefix="asmwise_e2e_") as td:
        tmp = Path(td)

        for pattern, targets in suites:
            for aw_file in sorted(args.dir.glob(pattern)):
                ok = True
                for triple, ext, fmt in targets:
                    out_p = tmp / (aw_file.stem + ext)
                    r = run_cmd([args.bin, "--target", triple, "-I", str(args.dir),
                                 "-o", str(out_p), str(aw_file)])
                    if r.returncode != 0 or not out_p.exists() or out_p.stat().st_size < 64:
                        print(f"[E2E FAIL] assemble {triple} {aw_file.name}:\n{r.stderr}",
                              file=sys.stderr)
                        ok = False
                        break

                    if triple == "aarch64-linux-elf":
                        if not verify_aarch64_disasm(out_p, host_os, host_arch, aw_file.name):
                            ok = False
                            break

                    if triple == native_triple:
                        if not verify_debug_and_unwind(out_p, fmt, aw_file.name):
                            ok = False
                            break
                        exe_out = tmp / aw_file.stem
                        if not run_native_c_interop(
                            aw_file, aw_file.with_suffix(".c"), out_p, exe_out,
                            host_os, host_arch, cc
                        ):
                            ok = False
                            break

                if ok:
                    passed += 1
                else:
                    failed += 1

    mode = f"native={native_triple}" if native_triple else "cross-only"
    print(f"[E2E] {passed} passed, {failed} failed ({host_os}/{host_arch}, {mode})")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
