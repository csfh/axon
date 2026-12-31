import { RiCloseLine, RiMenuLine } from "@remixicon/react";
import {
  createRootRoute,
  createRoute,
  createRouter,
  Link,
  Outlet,
  useLocation,
} from "@tanstack/react-router";
import { useEffect, useState } from "react";
import { HomePage } from "./app";
import { Code, Text } from "./components/code";
import { CtaLink } from "./components/cta-link";
import { DocsSearch } from "./components/docs-search";
import { Logo } from "./components/logo";
import {
  docsNavigation,
  docsPageByPath,
  docsPages,
  headingId,
  type DocsBlock,
  type DocsPage,
} from "./docs/content";
import { activeNavItem, footerLinkGroups, installCta, primaryNav } from "./docs/site";
import { InstallPage } from "./install";

const SITE = "Axon programming language";

function useTitle(title: string | null) {
  useEffect(() => {
    document.title = title ? `${title} - Axon` : SITE;
  }, [title]);
}

function DocsNavigationList({ onNavigate }: { onNavigate?: () => void }) {
  const { pathname } = useLocation();
  return (
    <div className="space-y-8">
      {docsNavigation.map((group) => (
        <section key={group.title}>
          <h2 className="text-base font-bold">{group.title}</h2>
          <ul className="mt-2">
            {group.links.map((link) => {
              const active = pathname.replace(/(.)\/$/, "$1") === link.to;
              return (
                <li key={link.to}>
                  <Link
                    aria-current={active ? "page" : undefined}
                    className={`-ml-3 flex min-h-9 items-center rounded-full px-3 text-base transition-colors ${
                      active ? "bg-ink font-semibold text-white" : "text-dim hover:bg-mist hover:text-ink"
                    }`}
                    onClick={onNavigate}
                    to={link.to as "/"}
                  >
                    {link.label}
                  </Link>
                </li>
              );
            })}
          </ul>
        </section>
      ))}
    </div>
  );
}

function Topbar() {
  const { pathname } = useLocation();
  const [isMenuOpen, setIsMenuOpen] = useState(false);
  const active = activeNavItem(pathname);
  const onDocs = pathname.startsWith("/docs");

  useEffect(() => setIsMenuOpen(false), [pathname]);

  useEffect(() => {
    if (!isMenuOpen) return;
    const prev = document.body.style.overflow;
    document.body.style.overflow = "hidden";
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") setIsMenuOpen(false);
    };
    window.addEventListener("keydown", onKey);
    return () => {
      document.body.style.overflow = prev;
      window.removeEventListener("keydown", onKey);
    };
  }, [isMenuOpen]);

  return (
    <header className="fixed inset-x-0 top-0 z-50 border-b border-line bg-white">
      <div className="mx-auto flex h-18 w-full max-w-[81rem] items-center gap-8 px-5 sm:px-8">
        <Link aria-label="Axon home" className="text-[2rem]" to="/">
          <Logo />
        </Link>
        <nav aria-label="Primary navigation" className="hidden flex-1 gap-7 text-base font-semibold md:flex">
          {primaryNav.map((item) => (
            <Link
              className={`decoration-signal decoration-[3px] underline-offset-8 hover:underline ${active === item.to ? "underline" : ""}`}
              key={item.to}
              to={item.to as "/"}
            >
              {item.label}
            </Link>
          ))}
        </nav>
        <div className="ml-auto flex items-center gap-2">
          <DocsSearch />
          <Link
            className="hidden min-h-11 items-center rounded-full bg-ink px-5 text-base font-semibold text-white transition-colors hover:bg-signal hover:text-ink sm:inline-flex"
            to="/install"
          >
            Install
          </Link>
          <button
            aria-expanded={isMenuOpen}
            aria-label={isMenuOpen ? "Close menu" : "Open menu"}
            className={`grid size-11 place-items-center rounded-full hover:bg-mist ${onDocs ? "lg:hidden" : "md:hidden"}`}
            onClick={() => setIsMenuOpen((v) => !v)}
            type="button"
          >
            {isMenuOpen ? <RiCloseLine size={24} /> : <RiMenuLine size={24} />}
          </button>
        </div>
      </div>

      {isMenuOpen ? (
        <nav
          aria-label="Site menu"
          className="h-[calc(100dvh-4.5rem)] overflow-y-auto bg-white px-5 pb-12 pt-4 sm:px-8"
        >
          {[...primaryNav, installCta].map(({ label, to }) => (
            <Link
              className="block border-b border-line py-4 text-2xl font-semibold"
              key={to}
              onClick={() => setIsMenuOpen(false)}
              to={to as "/"}
            >
              {label}
            </Link>
          ))}
          {onDocs ? (
            <div className="mt-8">
              <DocsNavigationList onNavigate={() => setIsMenuOpen(false)} />
            </div>
          ) : null}
        </nav>
      ) : null}
    </header>
  );
}

function SiteFooter() {
  return (
    <footer className="bg-ink px-5 py-16 text-white sm:px-8 lg:py-20">
      <div className="mx-auto grid w-full max-w-[77rem] gap-12 lg:grid-cols-[minmax(0,1fr)_2fr]">
        <div>
          <p className="text-[2.5rem]">
            <Logo />
          </p>
          <p className="mt-5 max-w-xs text-pretty text-base leading-7 text-white/80">
            A small programming language that compiles to native code. The compiler is written in
            C23.
          </p>
          <p className="mt-6 text-base text-white/70">© 2026 Christoffer Hallas</p>
        </div>
        <nav aria-label="Footer navigation" className="grid grid-cols-2 gap-10 sm:grid-cols-3">
          {footerLinkGroups.map((group) => (
            <section key={group.title}>
              <h2 className="text-lg font-bold">{group.title}</h2>
              <ul className="mt-3">
                {group.links.map((link) => {
                  const look = "flex min-h-9 items-center text-base text-white/80 hover:text-white";
                  return (
                    <li key={link.label}>
                      {link.href.startsWith("http") ? (
                        <a className={look} href={link.href} rel="noreferrer" target="_blank">
                          {link.label}
                        </a>
                      ) : (
                        <Link className={look} to={link.href as "/"}>
                          {link.label}
                        </Link>
                      )}
                    </li>
                  );
                })}
              </ul>
            </section>
          ))}
        </nav>
      </div>
    </footer>
  );
}

/* The heading that is being read: the last one above the upper part of the window. */
function useActiveHeading(headings: string[]): string {
  const [active, setActive] = useState(headings[0] ?? "");
  useEffect(() => {
    let raf = 0;
    function update() {
      const above = headings.findLast((h) => {
        const el = document.getElementById(headingId(h));
        return el ? el.getBoundingClientRect().top <= 160 : false;
      });
      setActive(above ?? headings[0] ?? "");
    }
    function schedule() {
      window.cancelAnimationFrame(raf);
      raf = window.requestAnimationFrame(update);
    }
    schedule();
    window.addEventListener("scroll", schedule, { passive: true });
    window.addEventListener("resize", schedule);
    return () => {
      window.cancelAnimationFrame(raf);
      window.removeEventListener("scroll", schedule);
      window.removeEventListener("resize", schedule);
    };
  }, [headings]);
  return active;
}

function DocsLayout() {
  return (
    <main className="mx-auto grid w-full max-w-[81rem] gap-12 px-5 pb-24 pt-28 sm:px-8 lg:grid-cols-[13rem_minmax(0,1fr)] lg:gap-16 lg:pt-32">
      <aside className="hidden lg:block">
        <nav
          aria-label="Documentation"
          className="sticky top-28 max-h-[calc(100vh-8rem)] overflow-y-auto pb-6 pl-3"
        >
          <DocsNavigationList />
        </nav>
      </aside>
      <Outlet />
    </main>
  );
}

function renderBlock(block: DocsBlock, idx: number) {
  if (block.kind === "p") {
    return (
      <p className="mt-5 text-pretty text-lg leading-8" key={idx}>
        <Text>{block.text}</Text>
      </p>
    );
  }
  if (block.kind === "code") {
    return (
      <div className="mt-6" key={idx}>
        <Code code={block.code} language={block.language} output={block.output} />
      </div>
    );
  }
  /* Signs are short, so they get a narrow column. */
  const signs = block.items.every((item) => item.term.length === 1);
  return (
    <dl className="mt-6 border-t border-line" key={idx}>
      {block.items.map((item) => (
        <div
          className={`grid items-baseline gap-x-5 border-b border-line py-3 ${
            signs ? "grid-cols-[2.5rem_minmax(0,1fr)]" : "sm:grid-cols-[12.5rem_minmax(0,1fr)]"
          }`}
          key={item.term}
        >
          <dt
            className={
              signs
                ? "grid h-7 place-items-center rounded-full bg-ink font-mono text-base font-semibold text-white"
                : "text-base font-semibold"
            }
          >
            {item.term}
          </dt>
          <dd className="text-base leading-7 text-dim">
            <Text>{item.text}</Text>
          </dd>
        </div>
      ))}
    </dl>
  );
}

const HEADINGS = new Map(docsPages.map((page) => [page.path, page.sections.map((s) => s.title)]));

function DocsPageView({ page }: { page: DocsPage }) {
  const headings = HEADINGS.get(page.path) ?? [];
  const active = useActiveHeading(headings);
  useTitle(page.path === "/docs" ? "Docs" : page.title);

  const idx = docsPages.indexOf(page);
  const near = "text-lg font-bold decoration-signal decoration-[3px] underline-offset-4 hover:underline";
  return (
    <div className="grid min-w-0 gap-16 xl:grid-cols-[minmax(0,46rem)_12rem] xl:justify-between">
      <article className="min-w-0 max-w-[46rem]">
        <h1 className="text-[clamp(2.4rem,5vw,3.25rem)] font-semibold leading-[1.05] tracking-[-0.035em]">
          {page.title}
        </h1>
        <p className="mt-4 text-pretty text-xl leading-8 text-dim">{page.summary}</p>
        {page.sections.map((section) => (
          <section className="mt-14" id={headingId(section.title)} key={section.title}>
            <h2 className="text-[1.75rem] font-semibold leading-tight tracking-[-0.035em]">
              {section.title}
            </h2>
            {section.blocks.map(renderBlock)}
          </section>
        ))}
        <nav
          aria-label="Next and previous page"
          className="mt-16 flex justify-between gap-6 border-t-2 border-ink pt-6"
        >
          {idx > 0 ? (
            <Link className={near} to={docsPages[idx - 1].path as "/"}>
              ← {docsPages[idx - 1].title}
            </Link>
          ) : (
            <span />
          )}
          {idx + 1 < docsPages.length ? (
            <Link className={`text-right ${near}`} to={docsPages[idx + 1].path as "/"}>
              {docsPages[idx + 1].title} →
            </Link>
          ) : null}
        </nav>
      </article>
      <aside className="hidden xl:block">
        <nav aria-label="On this page" className="sticky top-32">
          <h2 className="text-base font-bold">On this page</h2>
          <ul className="mt-3 border-l-2 border-line">
            {headings.map((h) => (
              <li key={h}>
                <a
                  className={`-ml-0.5 block border-l-2 py-1.5 pl-4 text-base leading-6 ${
                    active === h
                      ? "border-signal font-semibold"
                      : "border-transparent text-dim hover:text-ink"
                  }`}
                  href={`#${headingId(h)}`}
                >
                  {h}
                </a>
              </li>
            ))}
          </ul>
        </nav>
      </aside>
    </div>
  );
}

function NotFoundPage() {
  useTitle("Page not found");
  return (
    <main className="bg-mist px-5 pb-32 pt-40 sm:px-8">
      <section className="mx-auto max-w-3xl">
        <h1 className="text-[clamp(2.5rem,6vw,4rem)] font-semibold leading-none tracking-[-0.035em]">
          There is no page here
        </h1>
        <p className="mt-5 text-xl leading-8">It may have moved. The docs have a search.</p>
        <div className="mt-8 flex flex-wrap gap-3">
          <CtaLink to="/docs">Open the docs</CtaLink>
          <CtaLink to="/" variant="secondary">
            Home
          </CtaLink>
        </div>
      </section>
    </main>
  );
}

function requirePage(path: string): DocsPage {
  const page = docsPageByPath.get(path);
  if (!page) throw new Error(`Missing docs page: ${path}`);
  return page;
}

const rootRoute = createRootRoute({
  component: () => (
    <>
      <Topbar />
      <Outlet />
      <SiteFooter />
    </>
  ),
  notFoundComponent: NotFoundPage,
});

const indexRoute = createRoute({
  getParentRoute: () => rootRoute,
  path: "/",
  component: () => {
    useTitle(null);
    return <HomePage />;
  },
});

const installRoute = createRoute({
  getParentRoute: () => rootRoute,
  path: "/install",
  component: () => {
    useTitle("Install");
    return <InstallPage />;
  },
});

const docsLayoutRoute = createRoute({
  getParentRoute: () => rootRoute,
  path: "/docs",
  component: DocsLayout,
});

const docsIndexRoute = createRoute({
  getParentRoute: () => docsLayoutRoute,
  path: "/",
  component: () => <DocsPageView page={requirePage("/docs")} />,
});

const docsSubRoutes = docsPages
  .filter((p) => p.path !== "/docs")
  .map((page) =>
    createRoute({
      getParentRoute: () => docsLayoutRoute,
      path: page.path.slice("/docs/".length),
      component: () => <DocsPageView page={requirePage(page.path)} />,
    }),
  );

const routeTree = rootRoute.addChildren([
  indexRoute,
  installRoute,
  docsLayoutRoute.addChildren([docsIndexRoute, ...docsSubRoutes]),
]);

export const router = createRouter({
  routeTree,
  scrollRestoration: true,
});

declare module "@tanstack/react-router" {
  interface Register {
    router: typeof router;
  }
}
