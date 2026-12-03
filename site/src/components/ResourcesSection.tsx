import { ArrowUpRight, BookMarked, TerminalSquare } from "lucide-react";
import { GITHUB_RESOURCES, QUICKSTART_COMMANDS } from "../data/content";
import { CodeBlock } from "./CodeBlock";

export function ResourcesSection() {
  return (
    <section id="quickstart" className="py-16 sm:py-24">
      <div className="mx-auto max-w-6xl px-4 sm:px-6 lg:px-8">
        {/* Quick Start */}
        <div className="grid items-start gap-8 lg:grid-cols-12">
          <div className="lg:col-span-5">
            <p className="font-mono text-xs font-semibold tracking-widest text-[var(--accent-emerald)] uppercase">
              Build From Source
            </p>
            <h2 className="mt-2 text-3xl font-bold text-[var(--ink-primary)] sm:text-4xl">
              Up and verifying in seconds
            </h2>
            <p className="mt-3 text-base leading-relaxed text-[var(--ink-secondary)]">
              No CMake sprawl, no package-manager boilerplate. Just a clean GNU{" "}
              <code className="font-mono text-sm text-[var(--ink-primary)]">
                Makefile
              </code>
              , Clang 18+ or GCC 13+, LLVM 18+ dev libraries, and stdlib-only Python
              3.12+.
            </p>
            <div className="mt-6 space-y-2.5">
              <div className="flex items-center gap-2.5 text-sm text-[var(--ink-secondary)]">
                <TerminalSquare
                  className="h-4 w-4 shrink-0 text-[var(--accent-gold)]"
                  aria-hidden="true"
                />
                <span>
                  <strong className="text-[var(--ink-primary)]">6 test suites</strong> —
                  unit, diagnostics, differential encoding oracle, e2e, coverage, and spec
                  sync
                </span>
              </div>
              <div className="flex items-center gap-2.5 text-sm text-[var(--ink-secondary)]">
                <BookMarked
                  className="h-4 w-4 shrink-0 text-[var(--accent-emerald)]"
                  aria-hidden="true"
                />
                <span>
                  <strong className="text-[var(--ink-primary)]">CI verified</strong> on
                  Linux x86_64/arm64, macOS Intel/Apple Silicon, and Windows CLANG64
                </span>
              </div>
            </div>
          </div>

          <div className="lg:col-span-7">
            <CodeBlock
              code={QUICKSTART_COMMANDS}
              language="bash"
              filename="quickstart.sh"
              badge="C++23 · GNU Make"
              badgeTone="gold"
              showLineNumbers={false}
            />
          </div>
        </div>

        {/* GitHub Resource Hub */}
        <div
          id="resources"
          className="mt-20 border-t border-[var(--border-subtle)] pt-16"
        >
          <div className="flex flex-wrap items-end justify-between gap-4">
            <div className="max-w-2xl">
              <p className="font-mono text-xs font-semibold tracking-widest text-[var(--accent-gold)] uppercase">
                GitHub Documentation &amp; Source
              </p>
              <h2 className="mt-2 text-3xl font-bold text-[var(--ink-primary)] sm:text-4xl">
                Dive into the spec, guides, and compiler
              </h2>
            </div>
            <span className="font-mono text-xs text-[var(--ink-muted)]">
              github.com/jgarzik/asmwise
            </span>
          </div>

          <div className="mt-8 grid gap-4 sm:grid-cols-2 lg:grid-cols-3">
            {GITHUB_RESOURCES.map((res) => (
              <a
                key={res.path}
                href={res.href}
                target="_blank"
                rel="noopener noreferrer"
                className="group surface-card flex flex-col justify-between rounded-xl p-5 no-underline transition hover:-translate-y-0.5 hover:border-[var(--border-accent)]"
              >
                <div>
                  <div className="flex items-center justify-between gap-2">
                    <span className="rounded-md border border-[var(--border-subtle)] bg-[var(--bg-elevated)] px-2 py-0.5 font-mono text-[11px] font-medium text-[var(--accent-gold)]">
                      {res.badge}
                    </span>
                    <ArrowUpRight
                      className="h-4 w-4 text-[var(--ink-muted)] transition-transform group-hover:translate-x-0.5 group-hover:-translate-y-0.5 group-hover:text-[var(--accent-gold)]"
                      aria-hidden="true"
                    />
                  </div>
                  <h3 className="mt-3 text-lg font-bold text-[var(--ink-primary)] group-hover:text-[var(--accent-gold)]">
                    {res.title}
                  </h3>
                  <p className="mt-2 text-sm leading-relaxed text-[var(--ink-secondary)]">
                    {res.description}
                  </p>
                </div>
                <p className="mt-4 font-mono text-xs text-[var(--ink-muted)]">
                  {res.path}
                </p>
              </a>
            ))}
          </div>
        </div>
      </div>
    </section>
  );
}
