export type SiteNavItem = {
  label: string;
  to: string;
};

export type FooterLinkGroup = {
  title: string;
  links: { label: string; href: string }[];
};

export const REPOSITORY = "https://github.com/csfh/axon";

export const primaryNav: SiteNavItem[] = [
  { label: "Docs", to: "/docs" },
  { label: "Signs", to: "/docs/leaders" },
  { label: "Libraries", to: "/docs/modules" },
];

export const installCta: SiteNavItem = { label: "Install", to: "/install" };

export const footerLinkGroups: FooterLinkGroup[] = [
  {
    title: "Learn",
    links: [
      { label: "Install", href: "/install" },
      { label: "Overview", href: "/docs" },
      { label: "Idiomatic Axon", href: "/docs/idiomatic" },
      { label: "Commands", href: "/docs/toolchain" },
    ],
  },
  {
    title: "Language",
    links: [
      { label: "Signs", href: "/docs/leaders" },
      { label: "Errors and unions", href: "/docs/results-unions" },
      { label: "Tasks", href: "/docs/tasks" },
      { label: "Contracts", href: "/docs/contracts" },
    ],
  },
  {
    title: "Source",
    links: [
      { label: "GitHub", href: REPOSITORY },
      { label: "Examples", href: `${REPOSITORY}/tree/main/examples` },
    ],
  },
];

/* The nav item that `pathname` belongs to: the longest one it is, or is under. */
export function activeNavItem(pathname: string): string | null {
  const exact = primaryNav.find((item) => item.to === pathname);
  if (exact) return exact.to;
  return pathname.startsWith("/docs/") ? "/docs" : null;
}

/* The program of the home page, and the lines it goes through when it runs. */
export const trace = {
  code: `/ std/io

$ half = (n) {
  ? n % 2 != 0 {
    ! "{n} is odd"
  }
  ^ n / 2
}

* n: [4, 5] {
  | half(n) {
    $ h {
      io.print(h)
    }
    ! problem {
      io.print(problem)
    }
  }
}`,
  output: "2\n5 is odd",
  steps: [
    { line: 1, note: "/ imports a module" },
    { line: 3, note: "$ binds a name: half is a function" },
    { line: 10, note: "* loops: n is 4" },
    { line: 11, note: "| matches what half(4) gives" },
    { line: 4, note: "? asks whether 4 is odd. It is not" },
    { line: 7, note: "^ returns 2" },
    { line: 12, note: "$ takes the value: h is 2" },
    { line: 13, note: "Prints it", prints: "2" },
    { line: 10, note: "* goes on: n is 5" },
    { line: 11, note: "| matches what half(5) gives" },
    { line: 4, note: "? asks whether 5 is odd. It is" },
    { line: 5, note: "! returns an error" },
    { line: 15, note: "! takes the error" },
    { line: 16, note: "Prints it", prints: "5 is odd" },
  ] as { line: number; note: string; prints?: string }[],
};

export type Feature = {
  title: string;
  text: string;
  to: string;
  code: string;
  output?: string;
  /* What a terminal shows, for a program that does not end. */
  terminal?: string;
};

export const features: Feature[] = [
  {
    title: "The compiler finds the types",
    text: "A function is compiled for each kind of value it is called with. You declare nothing, and nothing is converted behind your back.",
    to: "/docs/closures",
    code: `/ std/io

$ larger = (a, b) {
  ? a > b {
    ^ a
  }
  ^ b
}

io.print(larger(3, 8))
io.print(larger("fig", "pear"))`,
    output: "8\npear",
  },
  {
    title: "No error goes unseen",
    text: "In an & block you write as if nothing could fail. It stops at the first error, and an error nobody looks at does not compile.",
    to: "/docs/results-unions",
    code: `/ std/io
/ std/fs

& text = {
  $ all = fs.read("notes.txt")
  ^ all
}
| text {
  $ t {
    io.print(t)
  }
  ! e {
    io.print(e)
  }
}`,
    output: "No such file or directory (os error 2)",
  },
  {
    title: "Tasks that stay apart",
    text: "+ starts a task and - waits for it. A task that would change a list from outside is a compile error.",
    to: "/docs/tasks",
    code: `/ std/io

$ sum_to = (n) {
  ~ sum = 0
  * i: 1..n {
    ~ sum = sum + i
  }
  ^ sum
}

+ small = sum_to(10)
+ large = sum_to(1000)
- a = small
- b = large
io.print("{a} and {b}")`,
    output: "55 and 500500",
  },
  {
    title: "A web server in ten lines",
    text: "HTTP, JSON, files, and regular expressions are in the standard library, which is built into the compiler.",
    to: "/docs/modules",
    code: `/ std/http

& {
  http.serve("localhost:8080", (req) {
    ? req.path == "/hello" {
      ^ http.json({ hello: "world" })
    }
    ^ http.reply(404, "not found")
  })
}`,
    terminal: `$ curl localhost:8080/hello
{"hello":"world"}`,
  },
];

/* What \`axon verify\` says about a function that breaks its promise. */
export const proof = {
  code: `$ half = (n) [
  ? n >= 0,
  ^ . < n
] {
  ^ n / 2
}`,
  says: `FAIL    half(i64)
  half.axon:3: postcondition of 'half' failed: ^ . < n, at half.axon:5
    counterexample: n = 0`,
};

export const swap = `$ axon run --watch examples/hotswap.axon
v1 tick=0
v1 tick=1
[watch] gen 1: swapped 1 (step), added 0, unchanged 3, cache 0 hit / 1 miss (8.6 ms)
v2 tick=2`;
