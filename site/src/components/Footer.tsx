import { GITHUB_LINKS } from "../data/content";
import { LogoMark } from "./LogoMark";

export function Footer() {
  return (
    <footer className="border-t border-[var(--border-subtle)] bg-[var(--bg-surface)] py-10">
      <div className="mx-auto flex max-w-6xl flex-col items-start justify-between gap-6 px-4 sm:flex-row sm:items-center sm:px-6 lg:px-8">
        <div className="flex items-center gap-3">
          <LogoMark className="h-7 w-7" />
          <div>
            <p className="font-display text-sm font-bold text-[var(--ink-primary)]">
              asmwise
            </p>
            <p className="text-xs text-[var(--ink-muted)]">
              asmwise contributors · GNU General Public License v3.0
            </p>
          </div>
        </div>

        <nav
          aria-label="Footer"
          className="flex flex-wrap items-center gap-x-5 gap-y-2 text-xs"
        >
          <a
            href={GITHUB_LINKS.repo}
            target="_blank"
            rel="noopener noreferrer"
            className="text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
          >
            GitHub
          </a>
          <a
            href={GITHUB_LINKS.spec}
            target="_blank"
            rel="noopener noreferrer"
            className="text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
          >
            Formal Spec
          </a>
          <a
            href={GITHUB_LINKS.userGuide}
            target="_blank"
            rel="noopener noreferrer"
            className="text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
          >
            User Guide
          </a>
          <a
            href={GITHUB_LINKS.asm2aw}
            target="_blank"
            rel="noopener noreferrer"
            className="text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
          >
            asm2aw
          </a>
          <a
            href={GITHUB_LINKS.issues}
            target="_blank"
            rel="noopener noreferrer"
            className="text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
          >
            Issues
          </a>
          <a
            href={GITHUB_LINKS.license}
            target="_blank"
            rel="noopener noreferrer"
            className="text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
          >
            GPL-3.0
          </a>
        </nav>
      </div>
    </footer>
  );
}
