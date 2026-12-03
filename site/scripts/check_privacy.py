#!/usr/bin/env python3
"""Privacy and secret leak guard for the asmwise.io public website.

Scans website sources, configuration, documentation, Makefile, and CI workflows
to ensure private Cloudflare metadata (email addresses, Account IDs, Zone IDs,
API tokens, or *.pages.dev project slugs) is never committed to the public repo.
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

SITE_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = SITE_DIR.parent

SCAN_ROOTS = [
    SITE_DIR,
    REPO_ROOT / ".github" / "workflows",
    REPO_ROOT / "Makefile",
]

SKIP_DIRS = {
    "node_modules",
    "dist",
    ".wrangler",
    "__pycache__",
    ".git",
}

SKIP_SUFFIXES = {
    ".png",
    ".jpg",
    ".jpeg",
    ".webp",
    ".gif",
    ".ico",
    ".woff",
    ".woff2",
    ".ttf",
    ".lock",
}

SKIP_FILENAMES = {
    "package-lock.json",
    "check_privacy.py",
    ".dev.vars",
}

# Patterns that must NEVER appear in committed site or workflow files.
FORBIDDEN_PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    (
        "Email address detected (keep personal/account emails out of public site files)",
        re.compile(r"\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}\b"),
    ),
    (
        "Cloudflare dashboard URL containing a 32-hex account ID",
        re.compile(r"dash\.cloudflare\.com/[0-9a-fA-F]{32}\b"),
    ),
    (
        "Hardcoded Cloudflare Account/Zone ID assignment (32-hex value)",
        re.compile(
            r"(?:CLOUDFLARE_ACCOUNT_ID|CLOUDFLARE_ZONE_ID|CF_ACCOUNT_ID|CF_ZONE_ID|account_id|zone_id|accountId|zoneId)['\"]?\s*[:=]\s*['\"]?[0-9a-fA-F]{32}['\"]?",
            re.IGNORECASE,
        ),
    ),
    (
        "Hardcoded Cloudflare API token, prefixed token, or Global API key",
        re.compile(
            r"(?:(?:CLOUDFLARE_API_TOKEN|CF_API_TOKEN|CF_API_KEY|X-Auth-Key)['\"]?\s*[:=]\s*['\"]?[A-Za-z0-9_-]{20,}['\"]?|\bcf[au]t_[A-Za-z0-9_-]{20,}\b)",
            re.IGNORECASE,
        ),
    ),
    (
        "Hardcoded CF_PAGES_PROJECT literal assignment (keep project slug in secrets/env)",
        re.compile(
            r"CF_PAGES_PROJECT['\"]?\s*[:=]\s*['\"]?(?!\$)(?!<)[a-z0-9][a-z0-9-]{1,56}['\"]?",
            re.IGNORECASE,
        ),
    ),
    (
        "Hardcoded *.pages.dev project URL (keep CF Pages project slug in secrets/env)",
        re.compile(r"\b[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.pages\.dev\b", re.IGNORECASE),
    ),
]


def iter_target_files() -> list[Path]:
    files: list[Path] = []
    for root in SCAN_ROOTS:
        if not root.exists():
            continue
        if root.is_file():
            files.append(root)
            continue
        for path in sorted(root.rglob("*")):
            if not path.is_file():
                continue
            if any(part in SKIP_DIRS for part in path.parts):
                continue
            if path.name in SKIP_FILENAMES:
                continue
            if path.name.startswith(".env") and path.name != ".env.example":
                continue
            if path.suffix.lower() in SKIP_SUFFIXES:
                continue
            files.append(path)
    return files


def check_tracked_secret_files() -> list[str]:
    errors: list[str] = []
    try:
        proc = subprocess.run(
            ["git", "ls-files"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError as exc:
        return [f"Failed to execute git ls-files: {exc}"]

    if proc.returncode != 0:
        return [f"git ls-files failed (rc={proc.returncode}): {proc.stderr.strip()}"]

    for raw in proc.stdout.splitlines():
        rel = raw.strip()
        if not rel:
            continue
        name = Path(rel).name
        if name == ".dev.vars" or (name.startswith(".env") and name != ".env.example"):
            errors.append(f"{rel}: tracked secret env file must be removed from git")
    return errors


def scan_file(path: Path) -> list[str]:
    findings: list[str] = []
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        return [f"{path}: unable to read file ({exc})"]

    rel = path.relative_to(REPO_ROOT)
    for lineno, line in enumerate(text.splitlines(), start=1):
        for label, pattern in FORBIDDEN_PATTERNS:
            if pattern.search(line):
                findings.append(f"{rel}:{lineno}: {label}")
    return findings


def main() -> int:
    errors = check_tracked_secret_files()
    files = iter_target_files()
    for path in files:
        errors.extend(scan_file(path))

    if errors:
        print("Privacy guard FAILED — potential private/CF metadata leak:", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(f"Privacy guard OK ({len(files)} files scanned, 0 leaks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
