import { useState } from "react";
import { ChevronRight, Layers } from "lucide-react";
import { PIPELINE_STAGES } from "../data/content";

export function ArchitectureSection() {
  const [activeId, setActiveId] = useState<string>(PIPELINE_STAGES[0]?.id ?? "tables");
  const current =
    PIPELINE_STAGES.find((stage) => stage.id === activeId) ?? PIPELINE_STAGES[0];

  return (
    <section
      id="architecture"
      className="border-b border-[var(--border-subtle)] bg-[var(--bg-surface)] py-16 sm:py-24"
    >
      <div className="mx-auto max-w-6xl px-4 sm:px-6 lg:px-8">
        <div className="max-w-3xl">
          <p className="font-mono text-xs font-semibold tracking-widest text-[var(--accent-gold)] uppercase">
            Massively Table-Driven Architecture
          </p>
          <h2 className="mt-2 text-3xl font-bold text-[var(--ink-primary)] sm:text-4xl">
            Zero runtime dependencies. Pure C++23 &amp; declarative ISA tables.
          </h2>
          <p className="mt-3 text-base text-[var(--ink-secondary)]">
            Built with C++23 (
            <code className="font-mono text-sm text-[var(--ink-primary)]">
              -fno-exceptions -fno-rtti
            </code>
            ), a plain GNU{" "}
            <code className="font-mono text-sm text-[var(--ink-primary)]">Makefile</code>,
            Python 3.12 stdlib codegen, and LLVM MC for native object emission. Tested in
            CI across Linux (x86_64 &amp; arm64), macOS, and Windows.
          </p>
        </div>

        {/* Interactive pipeline selector */}
        <div
          role="group"
          aria-label="Compiler pipeline stages"
          className="mt-10 grid gap-3 md:grid-cols-4"
        >
          {PIPELINE_STAGES.map((stage, idx) => {
            const isSelected = stage.id === current?.id;
            return (
              <button
                key={stage.id}
                type="button"
                aria-pressed={isSelected}
                onClick={() => setActiveId(stage.id)}
                className={`group relative flex cursor-pointer flex-col justify-between rounded-xl border p-4 text-left transition ${
                  isSelected
                    ? "border-[var(--border-accent)] bg-[var(--bg-canvas)] shadow-lg"
                    : "border-[var(--border-subtle)] bg-[var(--bg-canvas)]/70 hover:border-[var(--border-strong)]"
                }`}
              >
                <div>
                  <div className="flex items-center justify-between">
                    <span
                      className={`font-mono text-xs font-bold ${
                        isSelected
                          ? "text-[var(--accent-gold)]"
                          : "text-[var(--ink-muted)]"
                      }`}
                    >
                      STAGE {stage.step}
                    </span>
                    {idx < PIPELINE_STAGES.length - 1 ? (
                      <ChevronRight
                        className="hidden h-4 w-4 text-[var(--ink-muted)] md:block"
                        aria-hidden="true"
                      />
                    ) : null}
                  </div>
                  <h3 className="mt-2 text-base font-bold text-[var(--ink-primary)]">
                    {stage.title}
                  </h3>
                  <p className="mt-1 font-mono text-[11px] text-[var(--ink-secondary)]">
                    {stage.subtitle}
                  </p>
                </div>
                <div
                  className={`mt-3 h-0.5 w-full rounded-full transition ${
                    isSelected ? "bg-[var(--accent-gold)]" : "bg-[var(--border-subtle)]"
                  }`}
                />
              </button>
            );
          })}
        </div>

        {current ? (
          <div className="surface-card mt-6 rounded-2xl p-6">
            <div className="flex flex-wrap items-start justify-between gap-4">
              <div className="max-w-3xl">
                <div className="flex items-center gap-2 font-mono text-xs font-semibold text-[var(--accent-gold)]">
                  <Layers className="h-4 w-4" aria-hidden="true" />
                  <span>
                    Stage {current.step} · {current.subtitle}
                  </span>
                </div>
                <h3 className="mt-2 text-xl font-bold text-[var(--ink-primary)]">
                  {current.title}
                </h3>
                <p className="mt-2 text-sm leading-relaxed text-[var(--ink-secondary)]">
                  {current.details}
                </p>
              </div>
              <div className="flex flex-wrap gap-2">
                {current.artifacts.map((artifact) => (
                  <span
                    key={artifact}
                    className="rounded-lg border border-[var(--border-subtle)] bg-[var(--bg-elevated)] px-3 py-1.5 font-mono text-xs text-[var(--ink-primary)]"
                  >
                    {artifact}
                  </span>
                ))}
              </div>
            </div>
          </div>
        ) : null}
      </div>
    </section>
  );
}
