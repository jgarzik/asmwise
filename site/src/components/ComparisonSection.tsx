import { Check } from "lucide-react";
import { COMPARISON_ROWS } from "../data/content";

export function ComparisonSection() {
  return (
    <section
      id="compare"
      className="border-b border-[var(--border-subtle)] py-16 sm:py-24"
    >
      <div className="mx-auto max-w-6xl px-4 sm:px-6 lg:px-8">
        <div className="max-w-3xl">
          <p className="font-mono text-xs font-semibold tracking-widest text-[var(--accent-gold)] uppercase">
            Where asmwise Fits
          </p>
          <h2 className="mt-2 text-3xl font-bold text-[var(--ink-primary)] sm:text-4xl">
            Between raw assemblers and systems compilers
          </h2>
          <p className="mt-3 text-base text-[var(--ink-secondary)]">
            Traditional assemblers trust you blindly. Systems compilers optimize behind
            your back. <strong className="text-[var(--ink-primary)]">asmwise</strong>{" "}
            gives you instruction-exact predictability backed by static guarantees.
          </p>
        </div>

        <div className="surface-card mt-10 overflow-hidden rounded-2xl">
          <div className="overflow-x-auto">
            <table className="w-full min-w-[680px] border-collapse text-left text-sm">
              <thead>
                <tr className="border-b border-[var(--border-subtle)] bg-[var(--bg-elevated)]">
                  <th
                    scope="col"
                    className="px-5 py-4 font-mono text-xs font-semibold tracking-wider text-[var(--ink-muted)] uppercase"
                  >
                    Capability
                  </th>
                  <th
                    scope="col"
                    className="px-5 py-4 font-mono text-xs font-semibold tracking-wider text-[var(--ink-muted)] uppercase"
                  >
                    NASM / GAS
                  </th>
                  <th
                    scope="col"
                    className="border-x border-[var(--border-accent)] bg-[var(--accent-gold-soft)] px-5 py-4 font-mono text-xs font-bold tracking-wider text-[var(--accent-gold)] uppercase"
                  >
                    asmwise
                  </th>
                  <th
                    scope="col"
                    className="px-5 py-4 font-mono text-xs font-semibold tracking-wider text-[var(--ink-muted)] uppercase"
                  >
                    C / Rust / Zig
                  </th>
                </tr>
              </thead>
              <tbody className="divide-y divide-[var(--border-subtle)]">
                {COMPARISON_ROWS.map((row) => (
                  <tr
                    key={row.capability}
                    className="transition-colors hover:bg-[var(--bg-elevated)]/60"
                  >
                    <th
                      scope="row"
                      className="px-5 py-4 font-medium text-[var(--ink-primary)]"
                    >
                      {row.capability}
                    </th>
                    <td className="px-5 py-4 text-[var(--ink-secondary)]">
                      {row.traditional}
                    </td>
                    <td className="border-x border-[var(--border-accent)] bg-[var(--accent-gold-soft)]/50 px-5 py-4 font-medium text-[var(--ink-primary)]">
                      <span className="inline-flex items-start gap-2">
                        <Check
                          className="mt-0.5 h-4 w-4 shrink-0 text-[var(--accent-emerald)]"
                          aria-hidden="true"
                        />
                        <span>{row.asmwise}</span>
                      </span>
                    </td>
                    <td className="px-5 py-4 text-[var(--ink-secondary)]">
                      {row.systemsLang}
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        </div>
      </div>
    </section>
  );
}
