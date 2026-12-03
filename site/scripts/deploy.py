#!/usr/bin/env python3
"""Local deployment helper for publishing asmwise.io to Cloudflare Pages.

Privacy-by-design rules:
  - Never stores Cloudflare email, Account ID, API Token, or Pages project slug in git.
  - Reads credentials strictly from environment variables (or gitignored site/.env.local).
  - Never passes secrets on CLI arguments (injects via subprocess env only).
  - Redacts project slug & credentials in printed command echoes.
  - Runs the full lint, typecheck, privacy guard, build, and HTML validation pipeline
    before uploading unless --skip-checks is explicitly passed.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SITE_DIR = Path(__file__).resolve().parent.parent
DIST_DIR = SITE_DIR / "dist"
DEFAULT_ENV_FILE = SITE_DIR / ".env.local"

REQUIRED_VARS = (
    "CLOUDFLARE_ACCOUNT_ID",
    "CLOUDFLARE_API_TOKEN",
    "CF_PAGES_PROJECT",
)

HEX32_RE = re.compile(r"^[0-9a-fA-F]{32}$")
PROJECT_RE = re.compile(r"^[a-z0-9](?:[a-z0-9-]{0,56}[a-z0-9])?$")
BRANCH_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._/-]{0,127}$")


def parse_env_file(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not path.is_file():
        return values
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        if line.startswith("export "):
            line = line[len("export ") :].strip()
        key, val = line.split("=", 1)
        key = key.strip()
        val = val.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
            val = val[1:-1]
        elif " #" in val:
            val = val.split(" #", 1)[0].rstrip()
        if key:
            values[key] = val
    return values


def load_deploy_env(env_file: Path) -> dict[str, str]:
    merged = dict(os.environ)
    file_vals = parse_env_file(env_file)
    for k, v in file_vals.items():
        if not merged.get(k):
            merged[k] = v
    return merged


def redact(value: str, visible: int = 4) -> str:
    if len(value) <= visible * 2:
        return "*" * len(value)
    return f"{value[:visible]}...{value[-visible:]}"


def current_git_branch() -> str:
    proc = subprocess.run(
        ["git", "rev-parse", "--abbrev-ref", "HEAD"],
        cwd=SITE_DIR.parent,
        capture_output=True,
        text=True,
        check=False,
    )
    branch = proc.stdout.strip()
    if proc.returncode == 0 and branch and branch != "HEAD":
        return branch
    return "preview"


def is_git_dirty() -> bool:
    proc = subprocess.run(
        ["git", "status", "--porcelain"],
        cwd=SITE_DIR.parent,
        capture_output=True,
        text=True,
        check=False,
    )
    return proc.returncode != 0 or bool(proc.stdout.strip())


def resolve_wrangler() -> list[str]:
    if shutil.which("wrangler"):
        return ["wrangler"]
    if shutil.which("npx"):
        return ["npx", "--yes", "wrangler@4.69.0"]
    raise RuntimeError("Neither `wrangler` nor `npx` was found on PATH.")


def validate_env(env: dict[str, str], *, require_all: bool) -> list[str]:
    problems: list[str] = []
    for var in REQUIRED_VARS:
        if not env.get(var):
            if require_all:
                problems.append(f"Missing required environment variable: {var}")
            continue

    acct = env.get("CLOUDFLARE_ACCOUNT_ID", "")
    if acct and not HEX32_RE.match(acct):
        problems.append("CLOUDFLARE_ACCOUNT_ID does not look like a 32-character hex ID.")

    proj = env.get("CF_PAGES_PROJECT", "")
    if proj and not PROJECT_RE.match(proj):
        problems.append(
            "CF_PAGES_PROJECT must be lowercase letters/digits/hyphens (no leading/trailing hyphen)."
        )

    return problems


def format_safe_cmd(cmd: list[str]) -> str:
    masked: list[str] = []
    for arg in cmd:
        if arg.startswith("--project-name="):
            masked.append("--project-name=<CF_PAGES_PROJECT>")
        else:
            masked.append(arg)
    return " ".join(masked)


def run_step(cmd: list[str], *, cwd: Path, env: dict[str, str] | None = None) -> None:
    print(f"+ {format_safe_cmd(cmd)}")
    subprocess.run(cmd, cwd=cwd, env=env, check=True)


def cmd_check_env(env: dict[str, str], env_file: Path) -> int:
    print(f"Site directory : {SITE_DIR}")
    print(
        f"Env file       : {env_file} ({'found' if env_file.is_file() else 'not found, using shell env'})"
    )
    for var in REQUIRED_VARS:
        val = env.get(var, "")
        status = redact(val) if val else "<unset>"
        print(f"  {var:<24} = {status}")

    try:
        wrangler_cmd = resolve_wrangler()
        print(f"Wrangler       : {' '.join(wrangler_cmd)}")
    except RuntimeError as exc:
        print(f"Wrangler       : MISSING ({exc})", file=sys.stderr)
        return 1

    problems = validate_env(env, require_all=True)
    if problems:
        print("\nConfiguration issues:", file=sys.stderr)
        for p in problems:
            print(f"  - {p}", file=sys.stderr)
        print(
            "\nTip: copy site/.env.example to site/.env.local (gitignored) and populate your values.",
            file=sys.stderr,
        )
        return 1

    run_step([sys.executable, "scripts/check_privacy.py"], cwd=SITE_DIR)
    print("\nEnvironment looks ready for Cloudflare Pages deployment.")
    return 0


def run(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build, verify, and deploy asmwise.io to Cloudflare Pages."
    )
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument(
        "--check-env",
        action="store_true",
        help="Validate Cloudflare env vars, wrangler availability, and privacy guard.",
    )
    mode.add_argument(
        "--dry-run",
        action="store_true",
        help="Run full lint/build/privacy checks and print deploy plan without uploading.",
    )
    mode.add_argument(
        "--prod",
        action="store_true",
        help="Deploy built site to Cloudflare Pages production (branch: main).",
    )
    mode.add_argument(
        "--preview",
        nargs="?",
        const="__CURRENT_BRANCH__",
        metavar="BRANCH",
        help="Deploy a preview build to a non-production Cloudflare Pages branch.",
    )
    parser.add_argument(
        "--env-file",
        type=Path,
        default=DEFAULT_ENV_FILE,
        help="Path to local gitignored env file (default: site/.env.local).",
    )
    parser.add_argument(
        "--skip-checks",
        action="store_true",
        help="Skip `npm run check` (only use if site/dist was just built cleanly).",
    )
    parser.add_argument(
        "--allow-dirty",
        action="store_true",
        help="Allow `--prod` deployment from a dirty git working tree.",
    )

    args = parser.parse_args(argv)
    env = load_deploy_env(args.env_file)

    if args.check_env:
        return cmd_check_env(env, args.env_file)

    if not args.skip_checks:
        run_step(["npm", "run", "check"], cwd=SITE_DIR)
    else:
        run_step([sys.executable, "scripts/check_privacy.py"], cwd=SITE_DIR)

    if not DIST_DIR.is_dir():
        print(f"Build directory not found: {DIST_DIR}", file=sys.stderr)
        return 1

    dirty = is_git_dirty()
    if args.prod:
        if dirty and not args.allow_dirty:
            print(
                "Refusing --prod from a dirty git working tree (commit first, or pass --allow-dirty).",
                file=sys.stderr,
            )
            return 2
        branch = "main"
    elif args.preview is not None:
        raw_branch = (
            current_git_branch()
            if args.preview == "__CURRENT_BRANCH__"
            else args.preview
        )
        branch = raw_branch.strip()
        if branch.lower() == "main":
            print(
                "Refusing --preview on branch `main`; pass `--prod` for production or `--preview <name>`.",
                file=sys.stderr,
            )
            return 2
        if not BRANCH_RE.match(branch):
            print(
                f"Invalid preview branch name `{branch}` (use alphanumeric, '.', '_', '/', '-').",
                file=sys.stderr,
            )
            return 2
    else:
        branch = current_git_branch()

    wrangler_cmd = resolve_wrangler()
    project = env.get("CF_PAGES_PROJECT", "<CF_PAGES_PROJECT>")
    deploy_cmd = [
        *wrangler_cmd,
        "pages",
        "deploy",
        str(DIST_DIR),
        f"--project-name={project}",
        f"--branch={branch}",
        f"--commit-dirty={'true' if dirty else 'false'}",
    ]

    if args.dry_run:
        problems = validate_env(env, require_all=False)
        for p in problems:
            print(f"Warning: {p}", file=sys.stderr)
        print("\nDry run complete. Would execute:")
        print(f"  {format_safe_cmd(deploy_cmd)}")
        return 0

    problems = validate_env(env, require_all=True)
    if problems:
        for p in problems:
            print(f"Error: {p}", file=sys.stderr)
        return 1

    # Inject only required Cloudflare secrets via subprocess env (never CLI args).
    deploy_env = dict(os.environ)
    deploy_env["CLOUDFLARE_ACCOUNT_ID"] = env["CLOUDFLARE_ACCOUNT_ID"]
    deploy_env["CLOUDFLARE_API_TOKEN"] = env["CLOUDFLARE_API_TOKEN"]

    run_step(deploy_cmd, cwd=SITE_DIR, env=deploy_env)
    return 0


def main(argv: list[str] | None = None) -> int:
    try:
        return run(argv)
    except subprocess.CalledProcessError as exc:
        print(f"Command failed with exit code {exc.returncode}.", file=sys.stderr)
        return exc.returncode or 1
    except (RuntimeError, OSError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
