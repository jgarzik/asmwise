import { type KeyboardEvent, useRef, useState } from "react";
import {
  AlertTriangle,
  ArrowRightLeft,
  CheckCircle2,
  Code2,
  Cpu,
  Terminal,
} from "lucide-react";
import {
  ASM2AW_LEGACY_NASM,
  ASM2AW_TRANSLATED,
  CROSS_TARGET_CLI,
  DIAGNOSTIC_DEMOS,
  TASTE_CALLOUTS,
  TASTE_CODE,
} from "../data/content";
import { CodeBlock } from "./CodeBlock";

type ShowcaseTab = "taste" | "diagnostics" | "asm2aw" | "cli";

const TABS: { id: ShowcaseTab; label: string; icon: typeof Code2 }[] = [
  { id: "taste", label: "A Taste of .aw", icon: Code2 },
  { id: "diagnostics", label: "Catch Bugs at Assembly Time", icon: AlertTriangle },
  { id: "asm2aw", label: "asm2aw Migration", icon: ArrowRightLeft },
  { id: "cli", label: "Cross-Target & Drop-in as", icon: Terminal },
];

export function CodeShowcase() {
  const [activeTab, setActiveTab] = useState<ShowcaseTab>("taste");
  const [diagId, setDiagId] = useState<string>(DIAGNOSTIC_DEMOS[0]?.id ?? "clobber");
  const [showFixed, setShowFixed] = useState(false);
  const tabRefs = useRef<(HTMLButtonElement | null)[]>([]);

  const selectedDiag =
    DIAGNOSTIC_DEMOS.find((d) => d.id === diagId) ?? DIAGNOSTIC_DEMOS[0];

  const handleTabKeyDown = (event: KeyboardEvent<HTMLButtonElement>, index: number) => {
    let nextIndex: number | null = null;
    if (event.key === "ArrowRight") {
      nextIndex = (index + 1) % TABS.length;
    } else if (event.key === "ArrowLeft") {
      nextIndex = (index - 1 + TABS.length) % TABS.length;
    } else if (event.key === "Home") {
      nextIndex = 0;
    } else if (event.key === "End") {
      nextIndex = TABS.length - 1;
    }

    if (nextIndex !== null) {
      event.preventDefault();
      const targetTab = TABS[nextIndex];
      if (targetTab) {
        setActiveTab(targetTab.id);
        tabRefs.current[nextIndex]?.focus();
      }
    }
  };

  return (
    <section id="code" className="border-b border-[var(--border-subtle)] py-16 sm:py-24">
      <div className="mx-auto max-w-6xl px-4 sm:px-6 lg:px-8">
        <div className="max-w-3xl">
          <p className="font-mono text-xs font-semibold tracking-widest text-[var(--accent-gold)] uppercase">
            Zero-Cost Abstractions
          </p>
          <h2 className="mt-2 text-3xl font-bold text-[var(--ink-primary)] sm:text-4xl">
            Human-readable assembly that proves its own invariants
          </h2>
          <p className="mt-3 text-base text-[var(--ink-secondary)]">
            Types, register bindings, flag handles, ownership obligations, and lock
            contracts vanish completely at assembly time. Inspect real{" "}
            <code className="rounded bg-[var(--bg-elevated)] px-1.5 py-0.5 text-sm text-[var(--ink-primary)]">
              .aw
            </code>{" "}
            syntax, actual diagnostics from the verifier suite, and side-by-side legacy
            translation.
          </p>
        </div>

        {/* Primary showcase tabs */}
        <div
          role="tablist"
          aria-label="asmwise code examples"
          className="mt-8 flex flex-wrap gap-2 border-b border-[var(--border-subtle)] pb-4"
        >
          {TABS.map((tab, index) => {
            const Icon = tab.icon;
            const isSelected = activeTab === tab.id;
            return (
              <button
                key={tab.id}
                ref={(el) => {
                  tabRefs.current[index] = el;
                }}
                type="button"
                role="tab"
                id={`tab-${tab.id}`}
                tabIndex={isSelected ? 0 : -1}
                aria-selected={isSelected}
                aria-controls={`panel-${tab.id}`}
                onClick={() => setActiveTab(tab.id)}
                onKeyDown={(event) => handleTabKeyDown(event, index)}
                className={`inline-flex cursor-pointer items-center gap-2 rounded-xl border px-4 py-2.5 text-sm font-semibold transition ${
                  isSelected
                    ? "border-[var(--border-accent)] bg-[var(--accent-gold-soft)] text-[var(--accent-gold)]"
                    : "border-[var(--border-subtle)] bg-[var(--bg-surface)] text-[var(--ink-secondary)] hover:border-[var(--border-strong)] hover:text-[var(--ink-primary)]"
                }`}
              >
                <Icon className="h-4 w-4" aria-hidden="true" />
                <span>{tab.label}</span>
              </button>
            );
          })}
        </div>

        {/* Tab 1: Taste of .aw */}
        {activeTab === "taste" ? (
          <div
            role="tabpanel"
            id="panel-taste"
            aria-labelledby="tab-taste"
            className="mt-8 grid items-start gap-6 lg:grid-cols-12"
          >
            <div className="lg:col-span-8">
              <CodeBlock
                code={TASTE_CODE}
                language="aw"
                filename="item_new.aw"
                badge="abi(sysv64) · verified"
                badgeTone="emerald"
              />
            </div>
            <div className="space-y-3 lg:col-span-4">
              <div className="surface-card rounded-xl p-5">
                <div className="flex items-center gap-2 text-sm font-semibold text-[var(--ink-primary)]">
                  <Cpu className="h-4 w-4 text-[var(--accent-gold)]" aria-hidden="true" />
                  <span>What asmwise verifies here</span>
                </div>
                <p className="mt-2 text-xs leading-relaxed text-[var(--ink-secondary)]">
                  Every instruction emitted is still yours — zero hidden spills, zero
                  surprise rewrites — while the assembler proves these four contracts
                  statically:
                </p>
                <ul className="mt-4 space-y-3">
                  {TASTE_CALLOUTS.map((callout) => (
                    <li
                      key={callout.badge}
                      className="rounded-lg border border-[var(--border-subtle)] bg-[var(--bg-elevated)] p-3"
                    >
                      <code className="font-mono text-xs font-semibold text-[var(--accent-gold)]">
                        {callout.badge}
                      </code>
                      <p className="mt-1 text-xs leading-relaxed text-[var(--ink-secondary)]">
                        {callout.detail}
                      </p>
                    </li>
                  ))}
                </ul>
              </div>
            </div>
          </div>
        ) : null}

        {/* Tab 2: Catch Bugs at Assembly Time */}
        {activeTab === "diagnostics" && selectedDiag ? (
          <div
            role="tabpanel"
            id="panel-diagnostics"
            aria-labelledby="tab-diagnostics"
            className="mt-8 space-y-6"
          >
            <div className="flex flex-wrap items-center justify-between gap-4">
              <div
                role="group"
                aria-label="Diagnostic examples"
                className="flex flex-wrap gap-2"
              >
                {DIAGNOSTIC_DEMOS.map((demo) => {
                  const isCurrent = demo.id === selectedDiag.id;
                  return (
                    <button
                      key={demo.id}
                      type="button"
                      aria-pressed={isCurrent}
                      onClick={() => {
                        setDiagId(demo.id);
                        setShowFixed(false);
                      }}
                      className={`inline-flex cursor-pointer items-center gap-2 rounded-lg border px-3 py-1.5 font-mono text-xs font-medium transition ${
                        isCurrent
                          ? "border-[var(--border-accent)] bg-[var(--accent-gold-soft)] text-[var(--accent-gold)]"
                          : "border-[var(--border-subtle)] bg-[var(--bg-surface)] text-[var(--ink-secondary)] hover:text-[var(--ink-primary)]"
                      }`}
                    >
                      <span>{demo.code}</span>
                      <span className="font-sans">{demo.title}</span>
                    </button>
                  );
                })}
              </div>

              <div
                role="group"
                aria-label="Code state toggle"
                className="inline-flex rounded-lg border border-[var(--border-subtle)] bg-[var(--bg-surface)] p-1"
              >
                <button
                  type="button"
                  aria-pressed={!showFixed}
                  onClick={() => setShowFixed(false)}
                  className={`cursor-pointer rounded-md px-3 py-1 font-mono text-xs font-semibold transition ${
                    !showFixed
                      ? "bg-[var(--accent-crimson-soft)] text-[var(--accent-crimson)]"
                      : "text-[var(--ink-secondary)] hover:text-[var(--ink-primary)]"
                  }`}
                >
                  Buggy .aw
                </button>
                <button
                  type="button"
                  aria-pressed={showFixed}
                  onClick={() => setShowFixed(true)}
                  className={`cursor-pointer rounded-md px-3 py-1 font-mono text-xs font-semibold transition ${
                    showFixed
                      ? "bg-[var(--accent-emerald-soft)] text-[var(--accent-emerald-bright)]"
                      : "text-[var(--ink-secondary)] hover:text-[var(--ink-primary)]"
                  }`}
                >
                  Fixed .aw
                </button>
              </div>
            </div>

            <div className="grid items-start gap-6 lg:grid-cols-12">
              <div className="lg:col-span-7">
                <CodeBlock
                  code={showFixed ? selectedDiag.fixedCode : selectedDiag.brokenCode}
                  language="aw"
                  filename={
                    showFixed ? selectedDiag.fixedFilename : selectedDiag.brokenFilename
                  }
                  badge={showFixed ? "verified" : selectedDiag.code}
                  badgeTone={showFixed ? "emerald" : "crimson"}
                  highlightLine={
                    showFixed ? selectedDiag.fixedLine : selectedDiag.brokenLine
                  }
                  highlightTone={showFixed ? "emerald" : "crimson"}
                />
              </div>

              <div className="space-y-4 lg:col-span-5">
                <div className="surface-card rounded-xl p-5">
                  <div className="flex items-center justify-between gap-2">
                    <span className="font-mono text-xs font-semibold text-[var(--accent-gold)]">
                      {selectedDiag.specRule}
                    </span>
                    <span
                      className={`rounded-full px-2.5 py-0.5 font-mono text-[11px] font-semibold ${
                        showFixed
                          ? "bg-[var(--accent-emerald-soft)] text-[var(--accent-emerald-bright)]"
                          : "bg-[var(--accent-crimson-soft)] text-[var(--accent-crimson)]"
                      }`}
                    >
                      {showFixed ? "0 errors" : `Rejected (${selectedDiag.code})`}
                    </span>
                  </div>
                  <p className="mt-2.5 text-sm leading-relaxed text-[var(--ink-secondary)]">
                    {selectedDiag.summary}
                  </p>
                </div>

                {showFixed ? (
                  <div className="rounded-xl border border-emerald-500/30 bg-[var(--bg-code)] p-4">
                    <div className="flex items-center gap-2 font-mono text-xs font-semibold text-emerald-400">
                      <CheckCircle2 className="h-4 w-4" aria-hidden="true" />
                      <span>asmwise --check {selectedDiag.fixedFilename}</span>
                    </div>
                    <p className="mt-2.5 font-mono text-xs leading-6 text-emerald-300">
                      ok: all static verifiers passed (0 errors, 0 warnings)
                    </p>
                    <p className="mt-2 text-xs leading-relaxed text-slate-300">
                      {selectedDiag.fixNote}
                    </p>
                  </div>
                ) : (
                  <div className="overflow-hidden rounded-xl border border-rose-500/35 bg-[var(--bg-code)]">
                    <div className="border-b border-rose-500/20 bg-rose-950/30 px-4 py-2 font-mono text-xs text-rose-300">
                      asmwise --check {selectedDiag.brokenFilename}
                    </div>
                    <pre className="m-0 overflow-x-auto p-4 font-mono text-xs leading-6 text-rose-200">
                      <code>{selectedDiag.diagnosticOutput}</code>
                    </pre>
                  </div>
                )}
              </div>
            </div>
          </div>
        ) : null}

        {/* Tab 3: asm2aw Migration */}
        {activeTab === "asm2aw" ? (
          <div
            role="tabpanel"
            id="panel-asm2aw"
            aria-labelledby="tab-asm2aw"
            className="mt-8 space-y-6"
          >
            <div className="grid gap-6 lg:grid-cols-2">
              <CodeBlock
                code={ASM2AW_LEGACY_NASM}
                language="asm"
                filename="sum_u64.asm (Legacy NASM)"
                badge="Before"
                badgeTone="gold"
              />
              <CodeBlock
                code={ASM2AW_TRANSLATED}
                language="aw"
                filename="sum_u64.aw (Typed asmwise)"
                badge="After · Verified"
                badgeTone="emerald"
              />
            </div>
            <div className="surface-elevated flex flex-wrap items-center justify-between gap-4 rounded-xl px-5 py-4">
              <p className="max-w-3xl text-sm text-[var(--ink-secondary)]">
                <strong className="text-[var(--ink-primary)]">
                  Incremental adoption:
                </strong>{" "}
                <code className="font-mono text-xs text-[var(--accent-gold)]">
                  asm2aw
                </code>{" "}
                translates GAS (AT&amp;T, Intel, AArch64), NASM/YASM, MASM/ML64, and MSVC{" "}
                <code className="font-mono text-xs">armasm64</code> at{" "}
                <strong className="text-[var(--ink-primary)]">1.3–3.5M LOC/sec</strong>{" "}
                with built-in macro preprocessing and zero LLVM dependency — or pass{" "}
                <code className="font-mono text-xs">.s/.S/.asm</code> directly to{" "}
                <code className="font-mono text-xs">asmwise</code> in drop-in{" "}
                <code className="font-mono text-xs">as</code> mode.
              </p>
            </div>
          </div>
        ) : null}

        {/* Tab 4: Cross-Target & Drop-in as */}
        {activeTab === "cli" ? (
          <div role="tabpanel" id="panel-cli" aria-labelledby="tab-cli" className="mt-8">
            <CodeBlock
              code={CROSS_TARGET_CLI}
              language="bash"
              filename="cli-workflows.sh"
              badge="ELF64 · Mach-O64 · PE/COFF64"
              badgeTone="gold"
              showLineNumbers={false}
            />
          </div>
        ) : null}
      </div>
    </section>
  );
}
