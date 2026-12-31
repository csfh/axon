import { useEffect, useRef, useState } from "react";
import { trace } from "../docs/site";
import { highlightAxonHtml } from "../lib/axon-highlight";

const LINES = trace.code.split("\n").map(highlightAxonHtml);
const STEP_MS = 1000;

/* A program that shows which line it is at, and what the sign of that line does. */
export function Trace() {
  const last = trace.steps.length - 1;
  const [at, setAt] = useState(last);
  const [playing, setPlaying] = useState(false);
  const box = useRef<HTMLDivElement | null>(null);

  function play() {
    setAt(0);
    setPlaying(true);
  }

  /* It runs by itself once, when it comes into view. */
  useEffect(() => {
    const el = box.current;
    if (!el || window.matchMedia("(prefers-reduced-motion: reduce)").matches) return;
    const seen = new IntersectionObserver(
      ([entry]) => {
        if (entry.isIntersecting) {
          seen.disconnect();
          play();
        }
      },
      { threshold: 0.4 },
    );
    seen.observe(el);
    return () => seen.disconnect();
  }, []);

  useEffect(() => {
    if (!playing) return;
    if (at === last) {
      setPlaying(false);
      return;
    }
    const timer = window.setTimeout(() => setAt(at + 1), STEP_MS);
    return () => window.clearTimeout(timer);
  }, [at, last, playing]);

  const step = trace.steps[at];
  const printed = trace.steps
    .slice(0, at + 1)
    .flatMap((s) => (s.prints != null ? [s.prints] : []));
  const button =
    "min-h-10 rounded-full px-4 text-sm font-semibold ring-1 ring-inset ring-white/50 transition-colors hover:bg-white hover:text-ink disabled:opacity-40 disabled:hover:bg-transparent disabled:hover:text-white";

  return (
    <div className="overflow-hidden rounded-3xl bg-ink text-white" ref={box}>
      <div className="overflow-x-auto py-5">
        <ol className="axon-code on-dark m-0 w-max min-w-full list-none p-0 text-[0.9375rem]">
          {LINES.map((html, i) => (
            <li
              className={`h-[1.7rem] border-l-4 px-5 leading-[1.7rem] transition-colors duration-150 sm:px-7 ${
                step.line === i + 1 ? "border-signal bg-white/15" : "border-transparent"
              }`}
              key={i}
            >
              <code className="whitespace-pre" dangerouslySetInnerHTML={{ __html: html || " " }} />
            </li>
          ))}
        </ol>
      </div>
      <div className="flex flex-wrap items-center justify-between gap-x-6 gap-y-3 border-t border-white/20 px-5 py-4 sm:px-8">
        <p className="min-h-6 text-base font-medium">{step.note}</p>
        <div className="flex gap-2">
          <button className={button} disabled={playing} onClick={play} type="button">
            Run
          </button>
          <button
            className={button}
            onClick={() => {
              setPlaying(false);
              setAt(at === last ? 0 : at + 1);
            }}
            type="button"
          >
            Next line
          </button>
        </div>
      </div>
      <pre
        aria-label="Output"
        className="min-h-[5.5rem] border-t border-white/20 px-5 py-4 text-[0.9375rem] leading-7 sm:px-8"
      >
        {printed.join("\n")}
      </pre>
    </div>
  );
}
