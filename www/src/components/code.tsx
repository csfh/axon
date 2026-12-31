import { Fragment, useMemo } from "react";
import { highlightAxonHtml } from "../lib/axon-highlight";

type Props = {
  code: string;
  language?: "axon" | "shell" | "text";
  output?: string;
  className?: string;
};

/* A program, and what it prints. */
export function Code({ code, language = "axon", output, className = "bg-mist" }: Props) {
  const html = useMemo(
    () => (language === "axon" ? highlightAxonHtml(code) : null),
    [code, language],
  );
  const pre = "overflow-x-auto px-5 py-4 text-[0.875rem] leading-[1.7]";
  return (
    <div className={`overflow-hidden rounded-2xl ${className}`}>
      <pre className={`axon-code ${pre}`} tabIndex={0}>
        {html != null ? <code dangerouslySetInnerHTML={{ __html: html }} /> : <code>{code}</code>}
      </pre>
      {output != null ? (
        <pre aria-label="Output" className={`bg-ink text-white ${pre}`} tabIndex={0}>
          <code>{output}</code>
        </pre>
      ) : null}
    </div>
  );
}

/* A text in which `...` is code. */
export function Text({ children }: { children: string }) {
  return (
    <span className="prose-code">
      {children
        .split("`")
        .map((part, i) =>
          i % 2 ? (
            <code className={part.length < 24 ? "whitespace-nowrap" : ""} key={i}>
              {part}
            </code>
          ) : (
            <Fragment key={i}>{part}</Fragment>
          ),
        )}
    </span>
  );
}
