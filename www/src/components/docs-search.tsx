import { RiCloseLine, RiSearchLine } from "@remixicon/react";
import { useNavigate } from "@tanstack/react-router";
import MiniSearch from "minisearch";
import { useEffect, useMemo, useRef, useState } from "react";
import { docsPages } from "../docs/content";

type SearchDoc = {
  id: string;
  path: string;
  title: string;
  category: string;
  body: string;
};

export function DocsSearch() {
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState("");
  const inputRef = useRef<HTMLInputElement | null>(null);
  const navigate = useNavigate();

  const { index, byId } = useMemo(() => {
    const ms = new MiniSearch<SearchDoc>({
      fields: ["title", "category", "body"],
      storeFields: ["path", "title", "category", "body"],
      searchOptions: { prefix: true, fuzzy: 0.2 },
    });
    const map = new Map<string, SearchDoc>();
    const docs: SearchDoc[] = docsPages.map((page) => {
      const body = [
        page.summary,
        ...page.sections.flatMap((s) => [
          s.title,
          ...s.blocks.map((b) =>
            b.kind === "p"
              ? b.text
              : b.kind === "list"
                ? b.items.map((i) => `${i.term} ${i.text}`).join(" ")
                : b.code,
          ),
        ]),
      ].join(" ");
      const doc: SearchDoc = {
        id: page.path,
        path: page.path,
        title: page.title,
        category: page.category,
        body,
      };
      map.set(doc.id, doc);
      return doc;
    });
    ms.addAll(docs);
    return { index: ms, byId: map };
  }, []);

  const results = useMemo(() => {
    const trimmed = query.trim();
    if (!trimmed) {
      return docsPages.slice(0, 8).map((p) => ({
        path: p.path,
        title: p.title,
        category: p.category,
        summary: p.summary,
      }));
    }
    return index.search(trimmed).slice(0, 8).map((hit) => {
      const doc = byId.get(String(hit.id));
      const page = docsPages.find((p) => p.path === doc?.path);
      return {
        path: doc?.path ?? "/docs",
        title: doc?.title ?? "",
        category: doc?.category ?? "",
        summary: page?.summary ?? "",
      };
    });
  }, [byId, index, query]);

  useEffect(() => {
    function onKey(e: KeyboardEvent) {
      if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === "k") {
        e.preventDefault();
        setOpen((v) => !v);
      } else if (e.key === "Escape") {
        setOpen(false);
      }
    }
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, []);

  useEffect(() => {
    if (open) {
      inputRef.current?.focus();
    } else {
      setQuery("");
    }
  }, [open]);

  function go(path: string) {
    setOpen(false);
    void navigate({ to: path as "/" });
  }

  return (
    <>
      <button
        aria-label="Search the docs"
        className="grid size-11 place-items-center rounded-full transition-colors hover:bg-mist"
        onClick={() => setOpen(true)}
        type="button"
      >
        <RiSearchLine size={22} />
      </button>

      {open ? (
        <div
          className="fixed inset-0 z-[80] flex items-start justify-center bg-ink/60 px-4 pt-20"
          onClick={() => setOpen(false)}
          role="dialog"
          aria-modal="true"
          aria-label="Search the docs"
        >
          <div
            className="w-full max-w-xl overflow-hidden rounded-3xl bg-white"
            onClick={(e) => e.stopPropagation()}
          >
            <div className="flex items-center gap-3 border-b border-line px-5 py-3">
              <RiSearchLine className="shrink-0 text-dim" size={20} />
              <input
                ref={inputRef}
                value={query}
                onChange={(e) => setQuery(e.target.value)}
                onKeyDown={(e) => {
                  if (e.key === "Enter" && results.length > 0) go(results[0].path);
                }}
                aria-label="Search the docs"
                placeholder="Search the docs"
                className="min-h-11 w-full bg-transparent text-lg outline-none placeholder:text-dim"
              />
              <button
                type="button"
                aria-label="Close search"
                onClick={() => setOpen(false)}
                className="grid size-11 shrink-0 place-items-center rounded-full hover:bg-mist"
              >
                <RiCloseLine size={22} />
              </button>
            </div>
            <ul className="max-h-96 overflow-y-auto p-2">
              {results.length === 0 ? (
                <li className="px-3 py-6 text-center text-base text-dim">No page about that.</li>
              ) : (
                results.map((item) => (
                  <li key={item.path}>
                    <button
                      type="button"
                      onClick={() => go(item.path)}
                      className="flex w-full flex-col rounded-2xl px-4 py-3 text-left hover:bg-mist"
                    >
                      <span className="flex items-baseline gap-3 text-base font-semibold">
                        {item.title}
                        <span className="text-sm font-normal text-dim">
                          {item.category}
                        </span>
                      </span>
                      <span className="mt-0.5 line-clamp-1 text-sm text-dim">
                        {item.summary}
                      </span>
                    </button>
                  </li>
                ))
              )}
            </ul>
          </div>
        </div>
      ) : null}
    </>
  );
}
