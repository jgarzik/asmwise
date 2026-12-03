import {
  ArrowRight,
  ArrowUpRight,
  BookOpen,
  CheckCircle2,
  ShieldCheck,
} from "lucide-react";
import logoArtwork from "../assets/asmwise-logo.webp";
import { GITHUB_LINKS, HERO_METRICS, HERO_VERIFICATION_TELEMETRY } from "../data/content";

export function HeroSection() {
  return (
    <section
      id="top"
      className="silicon-grid relative overflow-hidden border-b border-[var(--border-subtle)]"
    >
      <div
        className="hero-glow pointer-events-none absolute inset-0"
        aria-hidden="true"
      />

      <div className="relative mx-auto max-w-6xl px-4 pt-14 pb-16 sm:px-6 sm:pt-20 sm:pb-24 lg:px-8">
        <div className="grid items-center gap-12 lg:grid-cols-12 lg:gap-10">
          {/* Left column: Value proposition */}
          <div className="lg:col-span-7">
            <div className="mb-6 inline-flex flex-wrap items-center gap-2 rounded-full border border-[var(--border-accent)] bg-[var(--accent-gold-soft)] px-3.5 py-1.5 font-mono text-xs font-medium text-[var(--accent-gold)]">
              <ShieldCheck className="h-3.5 w-3.5 shrink-0" aria-hidden="true" />
              <span>v1 Complete · x86-64 &amp; aarch64 · GPL-3.0</span>
            </div>

            <h1 className="text-4xl leading-[1.06] font-bold tracking-tight text-[var(--ink-primary)] sm:text-5xl lg:text-[3.5rem]">
              Every register is yours.{" "}
              <span className="text-[var(--accent-gold)]">Every path is verified.</span>
            </h1>

            <p className="mt-6 max-w-2xl text-base leading-relaxed text-[var(--ink-secondary)] sm:text-lg">
              <strong className="font-semibold text-[var(--ink-primary)]">asmwise</strong>{" "}
              is a strongly typed, statically verified, zero-overhead native assembler for{" "}
              <span className="font-mono text-[0.95em] text-[var(--ink-primary)]">
                x86-64
              </span>{" "}
              and{" "}
              <span className="font-mono text-[0.95em] text-[var(--ink-primary)]">
                aarch64
              </span>
              . Write the exact machine instructions you mean — while compile-time
              verifiers eliminate stack corruption, register clobbers, flag bugs,
              unchecked errors, resource leaks, and lock violations before a single byte
              is emitted.
            </p>

            <div className="mt-8 flex flex-wrap items-center gap-3">
              <a
                href="#code"
                className="inline-flex items-center gap-2 rounded-xl bg-[var(--accent-gold)] px-5 py-3 text-sm font-semibold text-[var(--accent-gold-ink)] shadow-lg transition hover:bg-[var(--accent-gold-strong)]"
              >
                <span>Explore .aw in Action</span>
                <ArrowRight className="h-4 w-4" aria-hidden="true" />
              </a>
              <a
                href={GITHUB_LINKS.repo}
                target="_blank"
                rel="noopener noreferrer"
                className="inline-flex items-center gap-2 rounded-xl border border-[var(--border-strong)] bg-[var(--bg-surface)] px-5 py-3 text-sm font-semibold text-[var(--ink-primary)] transition hover:border-[var(--border-accent)]"
              >
                <span>View on GitHub</span>
                <ArrowUpRight className="h-4 w-4" aria-hidden="true" />
              </a>
              <a
                href={GITHUB_LINKS.spec}
                target="_blank"
                rel="noopener noreferrer"
                className="inline-flex items-center gap-2 rounded-xl px-4 py-3 text-sm font-medium text-[var(--ink-secondary)] transition hover:text-[var(--ink-primary)]"
              >
                <BookOpen
                  className="h-4 w-4 text-[var(--accent-gold)]"
                  aria-hidden="true"
                />
                <span>Formal Spec</span>
              </a>
            </div>

            {/* Hardware spec metrics strip */}
            <dl className="mt-10 grid grid-cols-2 gap-3 sm:grid-cols-4">
              {HERO_METRICS.map((metric) => (
                <div
                  key={metric.label}
                  className="rounded-xl border border-[var(--border-subtle)] bg-[var(--bg-surface)] px-3.5 py-3"
                >
                  <dt className="font-mono text-[11px] tracking-wider text-[var(--ink-muted)] uppercase">
                    {metric.label}
                  </dt>
                  <dd className="mt-1 font-display text-lg font-bold text-[var(--ink-primary)]">
                    {metric.value}
                  </dd>
                  <p className="mt-0.5 text-[11px] text-[var(--ink-secondary)]">
                    {metric.detail}
                  </p>
                </div>
              ))}
            </dl>
          </div>

          {/* Right column: Monocled Microchip logo artwork + verification telemetry */}
          <div className="lg:col-span-5">
            <div className="surface-card relative overflow-hidden rounded-2xl p-5 sm:p-6">
              <div className="flex items-center justify-between gap-2 border-b border-[var(--border-subtle)] pb-3">
                <div className="flex min-w-0 items-center gap-2">
                  <span
                    className="h-2 w-2 shrink-0 rounded-full bg-[var(--accent-emerald)]"
                    aria-hidden="true"
                  />
                  <span className="truncate font-mono text-xs font-medium text-[var(--ink-secondary)]">
                    asmwise --check --target=x86_64-linux-elf
                  </span>
                </div>
                <span className="rounded border border-[var(--accent-emerald)]/30 bg-[var(--accent-emerald-soft)] px-2 py-0.5 font-mono text-[10px] font-semibold text-[var(--accent-emerald-bright)]">
                  PASS
                </span>
              </div>

              <div className="relative my-5 flex justify-center">
                <div className="relative overflow-hidden rounded-2xl border border-amber-400/20 bg-[#090b0e] p-2 shadow-2xl">
                  <img
                    src={logoArtwork}
                    alt="asmwise monocled silicon microchip logo inspecting a verified register frame"
                    width={320}
                    height={320}
                    fetchPriority="high"
                    className="h-56 w-56 rounded-xl object-cover sm:h-64 sm:w-64"
                  />
                </div>
              </div>

              <ul className="space-y-2 border-t border-[var(--border-subtle)] pt-4">
                {HERO_VERIFICATION_TELEMETRY.map((item) => (
                  <li
                    key={item.check}
                    className="flex items-start justify-between gap-3 rounded-lg bg-[var(--bg-elevated)] px-3 py-2"
                  >
                    <div className="flex items-start gap-2">
                      <CheckCircle2
                        className="mt-0.5 h-4 w-4 shrink-0 text-[var(--accent-emerald)]"
                        aria-hidden="true"
                      />
                      <div>
                        <p className="text-xs font-semibold text-[var(--ink-primary)]">
                          {item.check}
                        </p>
                        <p className="text-[11px] text-[var(--ink-secondary)]">
                          {item.detail}
                        </p>
                      </div>
                    </div>
                    <span className="shrink-0 font-mono text-[10px] text-[var(--accent-gold)]">
                      {item.rule}
                    </span>
                  </li>
                ))}
              </ul>
            </div>
          </div>
        </div>
      </div>
    </section>
  );
}
