export type DocsBlock =
  | { kind: "p"; text: string }
  | { kind: "code"; code: string; language?: "axon" | "shell" | "text"; output?: string }
  | { kind: "list"; items: { term: string; text: string }[] };

export type DocsSection = {
  title: string;
  blocks: DocsBlock[];
};

export type DocsPage = {
  path: string;
  category: string;
  title: string;
  summary: string;
  sections: DocsSection[];
};

export type DocsNavLink = {
  label: string;
  to: string;
};

export type DocsNavGroup = {
  title: string;
  links: DocsNavLink[];
};

export function headingId(heading: string): string {
  return heading
    .toLowerCase()
    .replace(/[^a-z0-9]+/g, "-")
    .replace(/^-|-$/g, "");
}

/* In texts, `...` is set as code. */
export const docsPages: DocsPage[] = [
  {
    path: "/docs",
    category: "Start",
    title: "Overview",
    summary:
      "Axon is a small language that compiles to native code. You write no types, and every statement starts with a sign that says what it does.",
    sections: [
      {
        title: "First program",
        blocks: [
          {
            kind: "p",
            text: "The statements at the top of a file are the program. There is no main function. Nothing is printed by itself, so import `std/io` to print. The command is `xo`, which is short for Axon.",
          },
          {
            kind: "code",
            code: `/ std/io

$ fib = (n) {
  ? n < 2 {
    ^ n
  }
  ^ fib(n - 1) + fib(n - 2)
}

io.print(fib(10))`,
            output: "55",
          },
          {
            kind: "code",
            language: "shell",
            code: `xo run fib.xo      # compile in memory and run
xo build fib.xo    # make the executable ./fib`,
          },
        ],
      },
      {
        title: "What to expect",
        blocks: [
          {
            kind: "list",
            items: [
              {
                term: "No type annotations",
                text: "Each function is checked and compiled for the types it is called with. Nothing is converted behind your back.",
              },
              {
                term: "Errors are values",
                text: "`!` returns one, an `&` block stops at the first, and an error that nothing looks at does not compile.",
              },
              {
                term: "Tasks",
                text: "`+` starts one and `-` waits for it. They cannot change each other's lists and maps.",
              },
              {
                term: "Contracts",
                text: "Clauses in `[ ... ]` are checked while a program runs, and `xo verify` tries to prove them for every input.",
              },
              {
                term: "Live code",
                text: "`xo run --watch` replaces functions while the program runs.",
              },
              {
                term: "No garbage collector",
                text: "Most values are freed with the block they were made in. What lives longer is counted.",
              },
            ],
          },
        ],
      },
      {
        title: "How a program ends",
        blocks: [
          {
            kind: "p",
            text: "A `^` at the top level gives the exit status: 0 without a value, and an integer as itself. An error that reaches the top level is printed and ends the program with status 1.",
          },
          {
            kind: "p",
            text: "Dividing an integer by zero and reading past the end of a list stop the program with a message. They never give you a wrong value.",
          },
          {
            kind: "p",
            text: "This is version 0.1.0. The language still changes.",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/idiomatic",
    category: "Start",
    title: "Idiomatic Axon",
    summary: "How to write code that looks like the standard library and the examples.",
    sections: [
      {
        title: "Names and layout",
        blocks: [
          {
            kind: "p",
            text: "Names are lowercase with underscores, for shapes as well. The sign already says what a name is, so capitals would add nothing. Constants are `UPPER_CASE`. `xo fmt` takes care of the layout and has no settings.",
          },
          {
            kind: "p",
            text: "Bind with `$` unless you need to change something, and only then with `~`. Return early instead of nesting `?` and `:`.",
          },
          {
            kind: "code",
            code: `/ std/io

$ grade = (score) {
  ? score >= 90 {
    ^ "A"
  }
  ? score >= 80 {
    ^ "B"
  }
  ^ "C"
}

* score: [95, 82, 40] {
  io.print("{score}: {grade(score)}")
}`,
            output: "95: A\n82: B\n40: C",
          },
        ],
      },
      {
        title: "Loop over values",
        blocks: [
          {
            kind: "p",
            text: "Go through a list or a range itself, not through indexes, when you need every element.",
          },
          {
            kind: "code",
            code: `/ std/io

~ total = 0
* price: [3, 5, 8] {
  ~ total = total + price
}
io.print(total)`,
            output: "16",
          },
        ],
      },
      {
        title: "Programs you change while they run",
        blocks: [
          {
            kind: "p",
            text: "Under `xo run --watch`, functions are replaced and the code at the top level goes on as it is. So keep the state in the loop at the top, and the logic in small functions.",
          },
          {
            kind: "code",
            code: `/ std/io
/ std/time

$ step = (tick) {
  ^ tick + 1
}

~ tick = 0
* {
  ~ tick = step(tick)
  io.print("tick {tick}")
  time.sleep_ms(300)
}`,
          },
        ],
      },
    ],
  },
  {
    path: "/docs/leaders",
    category: "Language",
    title: "Signs",
    summary:
      "The first character of a line says what the line does. There are no keywords to learn, only these signs.",
    sections: [
      {
        title: "Names",
        blocks: [
          {
            kind: "list",
            items: [
              { term: "$", text: "binds a name for good" },
              { term: "~", text: "binds a name that can change, or changes it" },
              { term: "#", text: "binds a constant" },
              { term: "%", text: "makes a shape" },
              { term: "@", text: "adds members to a shape" },
              { term: "/", text: "imports a module" },
              { term: "\\", text: "exports names" },
            ],
          },
        ],
      },
      {
        title: "Control",
        blocks: [
          {
            kind: "list",
            items: [
              { term: "?", text: "if" },
              { term: ":", text: "else, and the default of a match" },
              { term: "|", text: "matches a value" },
              { term: "*", text: "loops: forever, while something holds, or over a list or range" },
              { term: "<", text: "leaves the loop" },
              { term: ">", text: "goes on with its next round" },
              { term: "^", text: "returns a value" },
              { term: "!", text: "returns an error" },
              { term: "&", text: "runs a block that stops at the first error" },
              { term: "+", text: "starts a task" },
              { term: "-", text: "waits for a task" },
              { term: ";", text: "starts a comment" },
            ],
          },
          {
            kind: "p",
            text: "Inside an expression, `|` is true and `_` is false.",
          },
        ],
      },
      {
        title: "Loops and matches",
        blocks: [
          {
            kind: "code",
            code: `/ std/io

* i: 1..15 {
  ? i % 15 == 0 {
    io.print("fizzbuzz")
  }
  : i % 5 == 0 {
    io.print("buzz")
  }
  : i > 9 {
    <
  }
}

$ say = (n) {
  | n {
    0 {
      ^ "none"
    }
    1 {
      ^ "one"
    }
    : {
      ^ "many"
    }
  }
}
io.print(say(1))`,
            output: "buzz\nbuzz\none",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/values",
    category: "Language",
    title: "Values and types",
    summary: "Numbers, text, lists, tuples, maps, and durations. All types are found by the compiler.",
    sections: [
      {
        title: "Numbers",
        blocks: [
          {
            kind: "p",
            text: "Integers go from `i8` to `i64` and from `ui8` to `ui64`, and floats are `f32` and `f64`. A plain number takes the type that is needed where it stands, or else `i64`. Variables are never converted. A cast is written with the type in front.",
          },
          {
            kind: "code",
            code: `/ std/io

$ scores = [90, 85, 77]
~ total = 0
* s: scores {
  ~ total = total + s
}
io.print(<f64> total / <f64> scores.len)
io.print(<ui8> 255)`,
            output: "84\n255",
          },
        ],
      },
      {
        title: "Text and bytes",
        blocks: [
          {
            kind: "p",
            text: "Double quotes know escapes and put in what is between braces. Single quotes take everything as it is. A text cannot be changed, and `.len` counts its bytes.",
          },
          {
            kind: "code",
            code: `/ std/io

$ name = "Ada"
io.print("hello {name}, {1 + 2} new")
io.print('no {holes} here')
io.print("tea" + "pot")
io.print(b"raw \\x00 bytes")`,
            output: 'hello Ada, 3 new\nno {holes} here\nteapot\nb"raw \\x00 bytes"',
          },
        ],
      },
      {
        title: "Lists and tuples",
        blocks: [
          {
            kind: "p",
            text: "`~ xs[] = x` appends. A list that was bound with `$` cannot be changed, and neither can its elements. An index out of bounds stops the program.",
          },
          {
            kind: "code",
            code: `/ std/io

~ xs = []
* i: 1..3 {
  ~ xs[] = i * 10
}
~ xs[0] = 5
io.print("{xs}, {xs.len} long")

$ (name, age) = ("Ada", 36)
io.print("{name} is {age}")`,
            output: "[5, 20, 30], 3 long\nAda is 36",
          },
        ],
      },
      {
        title: "Maps",
        blocks: [
          {
            kind: "p",
            text: "Maps are in the standard library. They keep the order in which keys were put in. `get` gives an option, because the key may be missing.",
          },
          {
            kind: "code",
            code: `/ std/io
/ std/collections/map

$ stock = map.make()
stock.put("pear", 3).put("fig", 7)
| stock.get("fig") {
  $ n {
    io.print("{n} figs")
  }
  : {
    io.print("no figs")
  }
}
io.print(stock)`,
            output: '7 figs\nmap{ "pear": 3, "fig": 7 }',
          },
        ],
      },
      {
        title: "Durations",
        blocks: [
          {
            kind: "p",
            text: "`100us`, `5010ms`, `5s`, `2m`, and `1h` are durations. They can be added and compared, but never mixed with plain numbers.",
          },
          {
            kind: "code",
            code: `/ std/io

io.print(1m + 30s)
io.print(5s > 4900ms)`,
            output: "90s\n|",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/shapes",
    category: "Language",
    title: "Shapes and methods",
    summary: "Shapes are named values with fields. Methods are added to them with @.",
    sections: [
      {
        title: "Making a shape",
        blocks: [
          {
            kind: "p",
            text: "`%` lists the fields, with `~` for those that may change. A field with a default can be left out. Shapes are values: binding or passing one makes a copy.",
          },
          {
            kind: "code",
            code: `/ std/io

% point {
  ~ x = 0
  ~ y = 0
}

@ point {
  $ moved = (dx, dy) {
    ~ .x = .x + dx
    ~ .y = .y + dy
  }
  $ doubled = () {
    ~ .x = .x * 2
    ~ .y = .y * 2
  }
}

io.print(point{}.moved(3, 4).doubled())`,
            output: "point{ x: 6, y: 8 }",
          },
          {
            kind: "p",
            text: "In a method, `.` is the value it was called on. A method that returns nothing gives `.` back, so calls can be chained.",
          },
        ],
      },
      {
        title: "Open shapes",
        blocks: [
          {
            kind: "p",
            text: "A field has one type in the whole program. List it in parentheses after the name to let its type vary. Each type makes a version of the shape of its own.",
          },
          {
            kind: "code",
            code: `/ std/io

% box(v) {
  $ v
}

@ box {
  $ then = (f) {
    ^ box{ v: f(.v) }
  }
}

io.print(box{ v: 2 }.then((x) {
  ^ "{x}!"
}))`,
            output: 'box{ v: "2!" }',
          },
        ],
      },
      {
        title: "Objects",
        blocks: [
          {
            kind: "p",
            text: "Values without a named shape are written in braces. Their type is the fields they have, in any order.",
          },
          {
            kind: "code",
            code: `/ std/io

$ a = { y: 2, x: 1 }
$ b = { x: 1, y: 2 }
io.print(a == b)
io.print(a)`,
            output: "|\n{ x: 1, y: 2 }",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/closures",
    category: "Language",
    title: "Functions",
    summary: "Functions are values. One function works for every type that its body allows.",
    sections: [
      {
        title: "One function, many types",
        blocks: [
          {
            kind: "p",
            text: "A function is compiled once for each combination of types it is called with. So there is nothing to declare, and nothing to look up while the program runs.",
          },
          {
            kind: "code",
            code: `/ std/io

$ larger = (a, b) {
  ? a > b {
    ^ a
  }
  ^ b
}

io.print(larger(3, 8))
io.print(larger(2.5, 1.5))
io.print(larger("fig", "pear"))`,
            output: "8\n2.5\npear",
          },
        ],
      },
      {
        title: "Names from outside",
        blocks: [
          {
            kind: "p",
            text: "A function can use the names around it. It uses the names themselves, not copies, so it sees the latest value and can change it.",
          },
          {
            kind: "code",
            code: `/ std/io

~ count = 0
$ add = (n) {
  ~ count = count + n
}

add(2)
add(3)
io.print(count)`,
            output: "5",
          },
          {
            kind: "p",
            text: "A function that another one gives keeps the names it needs.",
          },
          {
            kind: "code",
            code: `/ std/io

$ make_adder = (n) {
  ^ (x) {
    ^ x + n
  }
}

$ add5 = make_adder(5)
$ add10 = make_adder(10)
io.print("{add5(3)}, {add10(3)}")`,
            output: "8, 13",
          },
        ],
      },
      {
        title: "Maybe a value",
        blocks: [
          {
            kind: "p",
            text: "A function that sometimes returns nothing gives an option. A match takes the value out.",
          },
          {
            kind: "code",
            code: `/ std/io

$ first_even = (xs) {
  * x: xs {
    ? x % 2 == 0 {
      ^ x
    }
  }
}

io.print(first_even([3, 4, 5]))
io.print(first_even([3, 5]))`,
            output: "some(4)\nnone",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/results-unions",
    category: "Language",
    title: "Errors and unions",
    summary: "Errors are values that a function returns. The compiler makes sure that somebody looks at them.",
    sections: [
      {
        title: "Returning an error",
        blocks: [
          {
            kind: "p",
            text: "`!` returns an error, `^` a value. A match has an arm for each.",
          },
          {
            kind: "code",
            code: `/ std/io

$ div = (a, b) {
  ? b == 0 {
    ! "cannot divide {a} by zero"
  }
  ^ a / b
}

* b: [2, 0] {
  | div(10, b) {
    $ v {
      io.print(v)
    }
    ! e {
      io.print(e)
    }
  }
}`,
            output: "5\ncannot divide 10 by zero",
          },
        ],
      },
      {
        title: "Stopping at the first error",
        blocks: [
          {
            kind: "p",
            text: "In an `&` block every call that can fail gives its plain value, and the block stops at the first error. With a name, the block's result is bound to it. Without one, the error goes on to the function around it, or ends the program.",
          },
          {
            kind: "code",
            code: `/ std/io
/ std/str

& sum = {
  $ a = str.parse_int("12")
  $ b = str.parse_int("x7")
  ^ a + b
}
| sum {
  $ n {
    io.print(n)
  }
  ! e {
    io.print("no sum: {e}")
  }
}`,
            output: "no sum: parse failed",
          },
          {
            kind: "p",
            text: "A call that can fail cannot stand alone outside such a block: that is a compile error. `$ _ = f()` says that you do not care.",
          },
        ],
      },
      {
        title: "Unions of shapes",
        blocks: [
          {
            kind: "p",
            text: "Where different shapes meet, in a list or in what a function returns, they make a union. A match with `%` tells them apart, and it has to cover all of them.",
          },
          {
            kind: "code",
            code: `/ std/io

% circle {
  $ r
}
% rect {
  $ w
  $ h
}

$ area = (s) {
  | s {
    % circle {
      ^ 3.14 * .r * .r
    }
    % rect {
      ^ .w * .h
    }
  }
}

* s: [circle{ r: 2.0 }, rect{ w: 3.0, h: 4.0 }] {
  io.print(area(s))
}`,
            output: "12.56\n12",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/tasks",
    category: "Language",
    title: "Tasks",
    summary: "Tasks run at the same time on all processors, and cannot get in each other's way.",
    sections: [
      {
        title: "Starting and waiting",
        blocks: [
          {
            kind: "p",
            text: "`+` starts a task and `-` waits for it and takes its result.",
          },
          {
            kind: "code",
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
            kind: "p",
            text: "A `- { ... }` block waits for all tasks that were started in it, and passes on the first error.",
          },
        ],
      },
      {
        title: "Nothing is shared by accident",
        blocks: [
          {
            kind: "p",
            text: "A task sees lists and maps as they were when it started. It cannot change one that comes from outside: that is a compile error, not something to find out later.",
          },
          {
            kind: "code",
            code: `/ std/io

$ first = (xs) {
  ^ xs[0]
}

~ xs = [1, 2]
+ h = first(xs)
~ xs[0] = 5
- r = h
io.print(r)`,
            output: "1",
          },
        ],
      },
      {
        title: "Changing something together",
        blocks: [
          {
            kind: "p",
            text: "`std/sync` holds a value that several tasks change. Each gets its turn.",
          },
          {
            kind: "code",
            code: `/ std/io
/ std/sync

$ count = sync.from(0)
- {
  * _: 1..100 {
    + {
      $ _ = count.change((n) {
        ^ n + 1
      })
    }
  }
}
io.print(count.get())`,
            output: "100",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/contracts",
    category: "Language",
    title: "Contracts",
    summary: "Say what must hold. A running program checks it, and xo verify tries to prove it for every input.",
    sections: [
      {
        title: "Clauses",
        blocks: [
          {
            kind: "p",
            text: "Clauses are in brackets before the body. `?` has to hold when the function is called, `^` for the value it returns, and `!` for its error. In those, `.` is the value.",
          },
          {
            kind: "code",
            code: `/ std/io

$ clamp = (x, lo, hi) [
  ? lo <= hi,
  ^ . >= lo && . <= hi
] {
  ? x < lo {
    ^ lo
  }
  ? x > hi {
    ^ hi
  }
  ^ x
}

io.print(clamp(12, 0, 10))`,
            output: "10",
          },
          {
            kind: "p",
            text: "On a shape, `?` holds for every value that is built or changed. On a loop, it holds before and after every round.",
          },
        ],
      },
      {
        title: "Proving them",
        blocks: [
          {
            kind: "p",
            text: "This function breaks its own promise at zero. `xo verify` finds that without running the program, and gives the input that shows it.",
          },
          {
            kind: "code",
            code: `$ half = (n) [
  ? n >= 0,
  ^ . < n
] {
  ^ n / 2
}

$ _ = half(8)`,
          },
          {
            kind: "code",
            language: "text",
            code: `$ xo verify half.xo
ok      main: 1 obligation
FAIL    half(i64)
  half.xo:3: postcondition of 'half' failed: ^ . < n, at half.xo:5
    counterexample: n = 0
1 ok, 1 failed, 0 unknown`,
          },
          {
            kind: "p",
            text: "It also looks for indexes out of bounds and for divisions by zero. What it cannot decide it calls `unknown`, such as floats and values that a function uses from outside. It needs the solver `z3`.",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/modules",
    category: "Libraries",
    title: "Modules and std",
    summary: "Import with /, export with \\. The standard library is built into the compiler.",
    sections: [
      {
        title: "Your own modules",
        blocks: [
          {
            kind: "p",
            text: "An import binds the last part of its path. A path that starts with a dot is a file next to this one, or a folder whose files make one module together. Only exported names can be seen from outside.",
          },
          {
            kind: "code",
            language: "text",
            code: `; greet.xo
\\ hello

$ hello = (name) {
  ^ "hello {name}"
}

; main.xo
/ std/io
/ ./greet

io.print(greet.hello("Ada"))`,
          },
        ],
      },
      {
        title: "Standard library",
        blocks: [
          {
            kind: "list",
            items: [
              { term: "std/io", text: "printing, and reading what comes in" },
              { term: "std/fs", text: "files, folders, and paths" },
              { term: "std/cli", text: "the options a program is started with, from its help text" },
              { term: "std/os", text: "arguments, environment, and other programs" },
              { term: "std/time", text: "dates and times, the clock, and sleeping" },
              { term: "std/str", text: "text and bytes: split, replace, find, trim, parse" },
              { term: "std/list", text: "length, contains, get, and sort, for lists of any type" },
              { term: "std/collection", text: "map, filter, reduce, sort_by, and more, as a chain" },
              { term: "std/collections/map", text: "hash maps that keep their order" },
              { term: "std/math", text: "math functions" },
              { term: "std/random", text: "random numbers, choices, and secrets" },
              { term: "std/hash", text: "checksums, signatures, and passwords" },
              { term: "std/encode", text: "base64, hex, and parts of URLs" },
              { term: "std/json", text: "reading and writing JSON" },
              { term: "std/regex", text: "regular expressions, in the syntax of Perl" },
              { term: "std/net", text: "TCP connections" },
              { term: "std/http", text: "asking web servers, and being one, with routes, cookies, and files" },
              { term: "std/html", text: "text in HTML pages, and pages with places to fill" },
              { term: "std/sync", text: "what several tasks change" },
              { term: "std/c", text: "helpers for C libraries" },
            ],
          },
        ],
      },
      {
        title: "Chained lists",
        blocks: [
          {
            kind: "code",
            code: `/ std/io
/ std/collection

$ tags = collection.from([5, 3, 8]).filter((x) {
  ^ x > 4
}).sort_by((a, b) {
  ^ a > b
}).map((x) {
  ^ "#{x}"
})
io.print(tags.items)`,
            output: '["#8", "#5"]',
          },
        ],
      },
      {
        title: "JSON",
        blocks: [
          {
            kind: "p",
            text: "Any value of plain data can be written. When reading, a missing field is an error with its name in it.",
          },
          {
            kind: "code",
            code: `/ std/io
/ std/json

io.print(json.write({ name: "Ann", tags: ["a", "b"] }))
& {
  $ v = json.parse('{"user": {"name": "Ann"}}')
  $ name = v.get("user").get("name").str()
  io.print(name)
}`,
            output: '{"name":"Ann","tags":["a","b"]}\nAnn',
          },
        ],
      },
      {
        title: "A web server",
        blocks: [
          {
            kind: "p",
            text: "`http.serve` calls a function for each request, in a task of its own. It speaks HTTP/1.1 without encryption, so put a server such as Caddy in front of it.",
          },
          {
            kind: "code",
            code: `/ std/http

& {
  http.serve("localhost:8080", (req) {
    ? req.path == "/hello" {
      ^ http.json({ hello: "world" })
    }
    ^ http.not_found()
  })
}`,
          },
          {
            kind: "p",
            text: "For a website, `http.routes` makes that function from a line for each page. It also serves the files of a folder, and never what lies outside of it.",
          },
          {
            kind: "code",
            code: `/ std/html
/ std/http

& {
  http.serve("localhost:8080", http.routes((r) {
    r.get("/users/:id", (req) {
      ^ http.html("<h1>User {html.escape(req.part('id'))}</h1>")
    })
    r.post("/login", (req) {
      | req.form("name") {
        $ name {
          ^ http.redirect("/").cookie("name", name, 720h)
        }
        : {
          ^ http.text("no name").status(400)
        }
      }
    })
    r.files("/", "public")
  }))
}`,
          },
        ],
      },
    ],
  },
  {
    path: "/docs/c",
    category: "Libraries",
    title: "C libraries",
    summary: "Import a C header and call it. There are no bindings to write.",
    sections: [
      {
        title: "Using a header",
        blocks: [
          {
            kind: "p",
            text: "`/ c/sqlite3` reads `sqlite3.h` with libclang, so types, constants, and the layout of structs are those a C program gets. `pkg-config` finds the header and the library.",
          },
          {
            kind: "code",
            code: `/ std/io
/ c/sqlite3

~ db
? sqlite3.open(':memory:', &db) != sqlite3.OK {
  ! 'cannot open the database'
}
~ stmt
? sqlite3.prepare_v2(db, "select 'pear', 3", -1, &stmt, 0) != sqlite3.OK {
  ! 'bad query'
}
* sqlite3.step(stmt) == sqlite3.ROW {
  $ count = sqlite3.column_int(stmt, 1)
  | sqlite3.column_text(stmt, 0) {
    $ name {
      io.print("{name}: {count}")
    }
    : {}
  }
}
sqlite3.finalize(stmt)
sqlite3.close(db)`,
            output: "pear: 3",
          },
          {
            kind: "list",
            items: [
              { term: "Names", text: "`sqlite3.close` is `sqlite3_close`, and `sqlite3.OK` is `SQLITE_OK`. The full names work too." },
              { term: "Results", text: "`&db` passes a variable for C to write to. Reading it before that is a compile error." },
              { term: "NULL", text: "A pointer or text that a function returns is an option, and `none` for NULL." },
              { term: "Structs", text: "They work as shapes do: `SDL.FRect{ x: 10, w: 50 }`." },
            ],
          },
        ],
      },
      {
        title: "Functions that C calls",
        blocks: [
          {
            kind: "p",
            text: "Where C wants a function, pass one of yours. It gets and returns what the header says, and it uses the names around it as any other function does.",
          },
          {
            kind: "code",
            code: `/ std/c
/ std/io
/ c/sqlite3

~ db
? sqlite3.open(':memory:', &db) != sqlite3.OK {
  ! 'cannot open the database'
}
$ make = "create table fruit (name); insert into fruit values ('pear'), ('fig')"
sqlite3.exec(db, make, 0, 0, 0)

~ found = ['']
sqlite3.exec(db, 'select name from fruit', (user, n, values, names) {
  | c.text(values[0]) {
    $ name {
      ~ found[] = name
    }
    : {}
  }
  ^ 0
}, 0, 0)
io.print(found)
sqlite3.close(db)`,
            output: '["", "pear", "fig"]',
          },
          {
            kind: "p",
            text: "C can keep the function and call it later: Axon never frees one that C got. A library that calls it from a thread of its own stops the program with a message.",
          },
        ],
      },
      {
        title: "Limits",
        blocks: [
          {
            kind: "p",
            text: "Axon cannot see what C does with memory. Using a pointer after the library freed it, or an index that is too large, crashes the program as it would in C.",
          },
          {
            kind: "p",
            text: "Functions with any number of arguments do not work yet. Calling one is a compile error.",
          },
        ],
      },
    ],
  },
  {
    path: "/docs/toolchain",
    category: "Tools",
    title: "Commands",
    summary: "One program compiles, runs, formats, measures, and proves your code.",
    sections: [
      {
        title: "All commands",
        blocks: [
          {
            kind: "list",
            items: [
              { term: "xo run", text: "compiles a program in memory and runs it" },
              { term: "xo build", text: "makes an executable" },
              { term: "xo check", text: "looks for errors, and prints the types it found" },
              { term: "xo verify", text: "tries to prove contracts, indexes, and divisions" },
              { term: "xo fmt", text: "lays out source files, with no settings" },
              { term: "xo bench", text: "runs a program many times and reports how long it takes" },
              { term: "xo cache", text: "shows or empties the cache of compiled functions" },
              { term: "xo lsp", text: "is what an editor starts to show errors and types while you type" },
              { term: "xo syntax", text: "prints a TextMate grammar for editors" },
              { term: "xo version", text: "prints the versions of Axon and LLVM" },
            ],
          },
          {
            kind: "p",
            text: "`xo lex`, `parse`, `ir`, `llvm`, and `hash` print what each stage of the compiler made of a program.",
          },
        ],
      },
      {
        title: "Editors",
        blocks: [
          {
            kind: "p",
            text: "There is an extension for Grok Build, Cursor, and VS Code. It shows colors, errors while you type, and types, goes to where a name is made, and formats. You build it from the source of Axon, with Node:",
          },
          {
            kind: "code",
            language: "shell",
            code: `cd editors/vscode
npm install && npm run package
grok-build --install-extension axon.vsix    # or cursor, or code`,
          },
          {
            kind: "p",
            text: "If `xo` is not on your `PATH`, set `axon.path` in the editor to where it is. Other editors can start `xo lsp` themselves.",
          },
          {
            kind: "p",
            text: "Grok Build in the terminal can see the errors in what it writes, too:",
          },
          {
            kind: "code",
            language: "shell",
            code: "grok plugin install csfh/axon#editors/grok --trust",
          },
        ],
      },
      {
        title: "Changing a program while it runs",
        blocks: [
          {
            kind: "p",
            text: "`xo run --watch` compiles the functions you changed when you save, and puts them in the place of the old ones. Variables keep their values. If the new code has an error, that is printed and the old code goes on.",
          },
          {
            kind: "code",
            language: "text",
            code: `$ xo run --watch examples/hotswap.xo
[watch] gen 0: watching 1 file(s), 4 function(s) (cache 0 hit / 4 miss, 13.3 ms)
v1 tick=0
v1 tick=1
[watch] gen 1: swapped 1 (step), added 0, unchanged 3, cache 0 hit / 1 miss (8.6 ms)
v2 tick=2`,
          },
        ],
      },
      {
        title: "Only what changed is compiled",
        blocks: [
          {
            kind: "p",
            text: "Each compiled function is kept, and known by a hash of what it does. Comments, formatting, and new names make no difference to it. So a second run of the same program compiles nothing.",
          },
          {
            kind: "p",
            text: "The cache is in `~/.cache/axon`, or where `AXON_CACHE_DIR` says. `--no-cache` leaves it out.",
          },
        ],
      },
      {
        title: "Memory limit",
        blocks: [
          {
            kind: "p",
            text: "`xo run` stops a program that uses more than half of the memory that is free. `--mem-limit 2G` sets another limit, and `--mem-limit off` none. Executables have no limit.",
          },
        ],
      },
    ],
  },
];

/* The pages by category, in the order they are in above. */
export const docsNavigation: DocsNavGroup[] = [];
for (const page of docsPages) {
  let group = docsNavigation.find((g) => g.title === page.category);
  if (!group) {
    group = { title: page.category, links: [] };
    docsNavigation.push(group);
  }
  group.links.push({ label: page.title, to: page.path });
}

export const docsPageByPath = new Map(docsPages.map((page) => [page.path, page]));
