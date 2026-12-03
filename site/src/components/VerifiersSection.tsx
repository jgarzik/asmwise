import { ShieldAlert, ShieldCheck } from "lucide-react";
import { VERIFIERS } from "../data/content";

export function VerifiersSection() {
  return (
    <section
      id="verifiers"
      className="border-b border-[var(--border-subtle)] bg-[var(--bg-surface)] py-16 sm:py-24"
    >
      <div className="mx-auto max-w-6xl px-4 sm:px-6 lg:px-8">
        <div className="max-w-3xl">
          <p className="font-mono text-xs font-semibold tracking-widest text-[var(--accent-emerald)] uppercase">
            Static Verification Suite
          </p>
          <h2 className="mt-2 text-3xl font-bold text-[var(--ink-primary)] sm:text-4xl">
            Seven assembly-time verifiers. Zero runtime cost.
          </h2>
          <p className="mt-3 text-base text-[var(--ink-secondary)]">
            Every verifier runs by default over the control-flow graph of every function
            and maps directly to traceable{" "}
            <code className="rounded bg-[var(--bg-elevated)] px-1.5 py-0.5 font-mono text-sm text-[var(--ink-primary)]">
              r[aw.*]
            </code>{" "}
            normative rules in the formal specification.
          </p>
        </div>

        <div className="mt-10 grid gap-4 sm:grid-cols-2 lg:grid-cols-3">
          {VERIFIERS.map((v) => (
            <article
              key={v.id}
              className="flex flex-col justify-between rounded-xl border border-[var(--border-subtle)] bg-[var(--bg-canvas)] p-5 transition hover:border-[var(--border-accent)]"
            >
              <div>
                <div className="flex items-center justify-between gap-2">
                  <span className="inline-flex items-center gap-1.5 font-mono text-[11px] font-semibold text-[var(--accent-emerald)]">
                    <ShieldCheck className="h-3.5 w-3.5" aria-hidden="true" />
                    <span>{v.codes}</span>
                  </span>
                  <span className="font-mono text-[11px] text-[var(--ink-muted)]">
                    {v.specRule}
                  </span>
                </div>
                <h3 className="mt-3 text-lg font-bold text-[var(--ink-primary)]">
                  {v.name}
                </h3>
                <p className="mt-2 text-sm leading-relaxed text-[var(--ink-secondary)]">
                  {v.summary}
                </p>
              </div>
              <div className="mt-4 rounded-lg border border-[var(--border-subtle)] bg-[var(--bg-code)] px-3 py-2 font-mono text-xs text-amber-300">
                {v.snippet}
              </div>
            </article>
          ))}

          {/* Escape hatches callout card filling the 8th slot in the 3-col / 2-col grid cleanly */}
          <article className="flex flex-col justify-between rounded-xl border border-[var(--border-accent)] bg-[var(--accent-gold-soft)] p-5 sm:col-span-2 lg:col-span-2">
            <div>
              <div className="inline-flex items-center gap-1.5 font-mono text-[11px] font-semibold tracking-wider text-[var(--accent-gold)] uppercase">
                <ShieldAlert className="h-3.5 w-3.5" aria-hidden="true" />
                <span>Auditable Escape Hatches</span>
              </div>
              <h3 className="mt-3 text-lg font-bold text-[var(--ink-primary)]">
                Full low-level authority whenever hardware demands it
              </h3>
              <p className="mt-2 max-w-2xl text-sm leading-relaxed text-[var(--ink-secondary)]">
                Writing an interrupt trampoline, kernel context switch, or custom
                coroutine stack pivot? Scope granular{" "}
                <code className="font-mono text-xs text-[var(--ink-primary)]">
                  unchecked(stack, flags)
                </code>{" "}
                blocks, custom{" "}
                <code className="font-mono text-xs text-[var(--ink-primary)]">
                  context / handler
                </code>{" "}
                contracts, or raw{" "}
                <code className="font-mono text-xs text-[var(--ink-primary)]">
                  raw_asm
                </code>{" "}
                instructions without disabling verification across the rest of your
                module.
              </p>
            </div>
            <div className="mt-4 flex flex-wrap gap-2 font-mono text-xs">
              <span className="rounded-md border border-[var(--border-accent)] bg-[var(--bg-canvas)] px-2.5 py-1 text-[var(--ink-primary)]">
                unchecked(...)
              </span>
              <span className="rounded-md border border-[var(--border-accent)] bg-[var(--bg-canvas)] px-2.5 py-1 text-[var(--ink-primary)]">
                raw_asm
              </span>
              <span className="rounded-md border border-[var(--border-accent)] bg-[var(--bg-canvas)] px-2.5 py-1 text-[var(--ink-primary)]">
                ignore_result
              </span>
              <span className="rounded-md border border-[var(--border-accent)] bg-[var(--bg-canvas)] px-2.5 py-1 text-[var(--ink-primary)]">
                context / handler
              </span>
            </div>
          </article>
        </div>
      </div>
    </section>
  );
}
