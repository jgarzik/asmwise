import { useEffect, useRef, useState } from "react";
import { Check, Copy } from "lucide-react";
import type { CodeLanguage } from "../data/content";
import { tokenizeLine } from "../lib/highlight";

interface CodeBlockProps {
  code: string;
  language: CodeLanguage;
  filename: string;
  badge?: string | undefined;
  badgeTone?: "gold" | "emerald" | "crimson" | undefined;
  highlightLine?: number | undefined;
  highlightTone?: "crimson" | "emerald" | undefined;
  showLineNumbers?: boolean | undefined;
}

const BADGE_CLASSES: Record<"gold" | "emerald" | "crimson", string> = {
  gold: "border-amber-400/30 bg-amber-400/10 text-amber-300",
  emerald: "border-emerald-400/30 bg-emerald-400/10 text-emerald-300",
  crimson: "border-rose-400/35 bg-rose-500/15 text-rose-300",
};

export function CodeBlock({
  code,
  language,
  filename,
  badge,
  badgeTone = "gold",
  highlightLine,
  highlightTone = "crimson",
  showLineNumbers = true,
}: CodeBlockProps) {
  const [copiedCode, setCopiedCode] = useState<string | null>(null);
  const timerRef = useRef<number | null>(null);

  const copied = copiedCode === code;
  const lines = code.split("\n");

  useEffect(() => {
    return () => {
      if (timerRef.current !== null) {
        window.clearTimeout(timerRef.current);
      }
    };
  }, []);

  const handleCopy = () => {
    const clipboard = navigator.clipboard as Clipboard | undefined;
    if (!clipboard) {
      return;
    }
    void clipboard
      .writeText(code)
      .then(() => {
        setCopiedCode(code);
        if (timerRef.current !== null) {
          window.clearTimeout(timerRef.current);
        }
        timerRef.current = window.setTimeout(() => {
          setCopiedCode(null);
          timerRef.current = null;
        }, 1800);
      })
      .catch(() => {
        setCopiedCode(null);
      });
  };

  return (
    <div className="overflow-hidden rounded-xl border border-slate-700/60 bg-[var(--bg-code)] shadow-xl">
      <div className="flex items-center justify-between gap-3 border-b border-slate-800/90 bg-[var(--bg-code-header)] px-4 py-2.5">
        <div className="flex min-w-0 items-center gap-2.5">
          <span className="flex items-center gap-1.5" aria-hidden="true">
            <span className="h-2.5 w-2.5 rounded-full bg-slate-600/80" />
            <span className="h-2.5 w-2.5 rounded-full bg-slate-600/80" />
            <span className="h-2.5 w-2.5 rounded-full bg-slate-600/80" />
          </span>
          <span className="truncate font-mono text-xs text-slate-300">{filename}</span>
          {badge ? (
            <span
              className={`hidden rounded-full border px-2 py-0.5 font-mono text-[11px] sm:inline-flex ${BADGE_CLASSES[badgeTone]}`}
            >
              {badge}
            </span>
          ) : null}
        </div>
        <button
          type="button"
          onClick={handleCopy}
          className="inline-flex shrink-0 cursor-pointer items-center gap-1.5 rounded-md border border-slate-700/80 bg-slate-800/70 px-2.5 py-1 font-mono text-xs text-slate-300 transition hover:border-amber-400/50 hover:text-amber-200"
          aria-label={`Copy ${filename}`}
        >
          {copied ? (
            <>
              <Check className="h-3.5 w-3.5 text-emerald-400" aria-hidden="true" />
              <span className="text-emerald-300">Copied</span>
            </>
          ) : (
            <>
              <Copy className="h-3.5 w-3.5" aria-hidden="true" />
              <span>Copy</span>
            </>
          )}
        </button>
      </div>
      <div className="overflow-x-auto py-4">
        <pre className="m-0 w-fit min-w-full font-mono text-[13px] leading-6 text-slate-200">
          <code>
            {lines.map((line, idx) => {
              const lineNumber = idx + 1;
              const isHighlighted = highlightLine === lineNumber;
              const rowClass = isHighlighted
                ? highlightTone === "crimson"
                  ? "border-l-2 border-rose-400 bg-rose-500/15 pr-4 pl-3.5"
                  : "border-l-2 border-emerald-400 bg-emerald-500/12 pr-4 pl-3.5"
                : "px-4";
              const tokens = tokenizeLine(line, language);
              return (
                <div key={lineNumber} className={`flex ${rowClass}`}>
                  {showLineNumbers ? (
                    <span
                      className="mr-4 inline-block w-7 shrink-0 text-right text-slate-600 select-none"
                      aria-hidden="true"
                    >
                      {lineNumber}
                    </span>
                  ) : null}
                  <span className="whitespace-pre">
                    {tokens.length === 0 ? " " : null}
                    {tokens.map((tok, tIdx) => (
                      <span key={tIdx} className={`tok-${tok.type}`}>
                        {tok.text}
                      </span>
                    ))}
                  </span>
                </div>
              );
            })}
          </code>
        </pre>
      </div>
    </div>
  );
}
