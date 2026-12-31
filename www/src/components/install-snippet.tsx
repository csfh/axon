import { useState } from "react";

export function InstallSnippet({ code }: { code: string }) {
  const [copied, setCopied] = useState(false);

  async function copy() {
    try {
      await navigator.clipboard.writeText(code);
      setCopied(true);
      window.setTimeout(() => setCopied(false), 1600);
    } catch {
      setCopied(false);
    }
  }

  return (
    <div className="relative rounded-2xl bg-ink text-white">
      <button
        className="absolute right-3 top-3 min-h-9 rounded-full bg-white/15 px-4 text-sm font-semibold transition-colors hover:bg-white/30"
        onClick={() => void copy()}
        type="button"
      >
        {copied ? "Copied" : "Copy"}
      </button>
      <pre className="overflow-x-auto px-5 pb-5 pt-16 text-[0.875rem] leading-[1.8] sm:pr-28 sm:pt-5" tabIndex={0}>
        <code>{code}</code>
      </pre>
      <span aria-live="polite" className="sr-only">
        {copied ? "Copied to clipboard" : ""}
      </span>
    </div>
  );
}
