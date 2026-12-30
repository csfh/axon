# xo

xo is a small programming language with a compiler written in C23 that uses
LLVM as its backend. The grammar has significant newlines and statements that
start with a sigil: `$`, `#`, and `~` bindings/assignments, `?` conditionals,
`*` loops, `|` matches, `&` effect blocks, and `+` / `-` to spawn and join
tasks. The full grammar is in [`NORTHSTAR.md`](NORTHSTAR.md#grammar).

The compiler is written in clean-room C23 with arena allocation and LLVM-C as
the backend. The base library, lexer, parser, checker (`xo check`: name
resolution and per-specialization type inference into side tables keyed by AST
node id), typed CFG IR (`xo ir`), and LLVM code generator/ORC LLJIT runner
(`xo run`, `xo llvm`, `xo build`) are in place.

## Architecture

- **Dynamic feel:** no type annotations required everywhere; return types and
  untagged integer literals are inferred.
- **Julia-style specialization:** each function is checked and compiled on
  first call for the concrete argument types it receives.
- **Single LLVM-C backend:** powers both `xo run` (in-process ORC LLJIT) and
  `xo build` (ahead-of-time object emission linked with `cc`/`lld`).
- **Pipeline:**
  - **Current:** `lex` → `parse` → `check` → `ir` → `region` → `verify` →
    `cache` (per-function BLAKE3 content-addressed PIC `.o` cache with
    `xo.h.<hex>` symbols and a tiny per-invocation glue object) → `llvmgen`
    straight to LLVM-C (typed non-SSA CFG with lexical scope markers, region
    inference/escape analysis, per-scope bump arenas, refcount fallback with
    explicit `retain`/`release`, lists, ranges, `for-in`, interpolated
    strings, pre-sizing of lists filled in loops, IR leaf inlining, and elimination of
    bounds checks, also for rows and for indexes like `i - 1` or `(i + k) % n`, and of
    the checks for room when appending, in range loops and in `while` loops that count
    by one). Loops that walk down the columns of a list of lists (`m[k][j]` with `k`
    in the inner loop) first note where the elements of each row are, if there are at
    least 64 rows and 16 columns. That takes 8 bytes per row until the function
    returns. Functions are compiled on all processors at once.
  - **Later:** Erlang-style live hot swap through a function-pointer table
    (the `xo.h.<64-hex>` symbols give each specialized function a stable
    per-function identity to slot into that table).

## Usage

```sh
xo run [-p|--profile] [--json] [--no-cache] [--watch] [--mem-limit <limit>] <file> [-- <args>]
xo bench [-n <N>|--iters <N>] [--warmup <W>] [--json] [--no-cache] [--mem-limit <limit>] <file>
xo llvm <file>                                               # print verified LLVM IR for a program
xo build [-o <out>] [-p|--profile] [--json] [--no-cache] <file> # compile a program to a native executable
xo hash <file>                                               # print per-function BLAKE3 content hashes
xo cache stats|clear                                         # inspect or empty the BLAKE3 object cache
xo verify [--emit-smt] [--no-cache] [--timeout <ms>] <file> # prove contracts and runtime safety
xo ir <file>                                                 # lower, verify, and dump typed xo IR
xo lex <file>                                                # print tokens for a source file
xo parse <file>                                              # print the syntax tree of a source file
xo check <file>                                              # resolve names, infer types, and print each function instance
xo fmt [--check] [<file or folder>...]                       # format source files, by default all in this folder and below
xo syntax [-o <file>]                                        # emit a TextMate grammar (.tmLanguage.json)
xo version                                                   # print the xo and LLVM versions
```

Passing `-p` / `--profile` to `xo run` or `xo build` writes a stage-by-stage
timing breakdown (and single-run region/RC allocation counters for `xo run`) to
`stderr` while keeping program output on `stdout`. `xo bench` compiles once,
runs one normal unmuted execution (muted under `--json`), warms up, and runs
auto-calibrated (or `-n <N>`) batched iterations to report `min`, `median`,
`mean`, `p95`, `max`, `runs/s`, compile total, and per-run allocation counters.
`--json` emits single-line JSON (`stderr` for `-p`, `stdout` for `xo bench`).
`xo run`, `xo bench`, and `xo build` share a Unison-style per-function compile
cache of relocatable PIC `.o` files keyed by a canonical 32-byte BLAKE3 hash of
each verified function's normalized `xo IR` (signature without function name,
structural types including shape names and field names/types/order, canonical
slots/values/blocks/scopes, region/RC placement, instruction flags, float bit
patterns preserving NaN payloads, string literal bytes, and callee hashes) plus
the compiler/target salt (schema version, object format version, `xo` and LLVM
versions, target triple, CPU, features, `default<O2>`, pointer width, and
endianness — intentionally excluding JIT/AOT mode). Source paths, comments,
formatting, local/parameter/function names, import aliases, and unrelated
functions are ignored.

Direct and mutual recursion are handled by decomposing the call graph into
Tarjan SCCs in reverse topological order. Multi-function SCCs order their
members deterministically by preliminary digest with bounded neighbor-rank
refinement; every member hash includes the SCC-wide sorted external callee
hashes and a shared SCC digest over all ordered member signatures, so editing
any member (or an external callee of any member) invalidates the entire SCC and
its transitive callers while unrelated and unchanged imported `std/` functions
remain cache hits.

Each cached object defines `xo.h.<64-hex>` with external linkage, calls other
xo functions as `xo.h.<callee_hex>`, and keeps printers, formatters,
list drop/eq helpers, and string globals internal/private so objects never
collide at link or JIT time. A small uncached per-invocation glue object emits
`xo.main_print`/`xo.main_bench` (JIT, only when `<main>` returns `str`, `[T]`,
or a shape) or C `main()` (AOT).

So that `default<O2>` can inline small functions, an object is compiled with the
bodies of those that it calls (up to 60 instructions each and 300 in all) as
`available_externally`: they are never emitted into it. Its hash covers theirs, so
a change to one of them compiles its callers again, as any change to a callee does.
Hot swap (`--watch`) leaves this out, since it can replace each function by itself.

Entries live at `$XO_CACHE_DIR/v23/fn/<hh>/<64-hex>.o` (default
`$XDG_CACHE_HOME/xo` or `$HOME/.cache/xo`). Pass `--no-cache` or set
`XO_NO_CACHE=1` to bypass the cache. `xo cache stats` reports both new `.o`
entries and any leftover legacy `v1/*.xoc` files; `xo cache clear` deletes
both. `xo hash <file>` prints `fn <id> <name> <64-hex>` for every specialized
function (`<main>` for fn 0). `xo run -p` / `xo build -p` report
`cache <H> hit, <M> miss`, and `--json` includes `"hash"` (`<main>` digest),
`"cache_hits"`, `"cache_misses"`, and `"cache_hit"` (true when every needed
object was a hit). Use the release binary (`build/xo`, `-O2`) rather than the
sanitized debug binary (`build/debug/xo`) for realistic timings.

`xo fmt` lays out `.xo` files the one way there is (`src/fmt/fmt.h` has the
rules), and prints the names of those it changed. There are no settings. It
keeps your line breaks: it never splits a long line and never joins short ones.
Without arguments it formats every `.xo` file in the current folder and below,
except in folders whose names start with `.` and behind links. `--check` changes
nothing, prints the files that are not formatted, and exits 1 if there are any.
A file with a syntax error is left alone, and so is one where the result would
not be the same program, which `xo fmt` checks before it writes.

`xo syntax [-o <file>]` prints a TextMate JSON grammar (`source.xo`,
`.tmLanguage.json`) generated directly from the compiler's lexical tables
(`src/syntax/spec.h`) for use in VS Code, Cursor, Shiki, JetBrains TextMate
Bundles, Sublime Text, and GitHub Linguist. Pass `-o xo.tmLanguage.json` to
write it to a file instead of `stdout`.

`xo ir` runs `lex` -> `parse` -> `check` -> `ir_lower` -> `ir_infer_regions` ->
`ir_verify` and
prints a deterministic text dump of the typed CFG (deduplicated string pool
entries with unambiguous `\xHH` escapes including NUL, function headers, typed
frame slots with owning `scope` ids and optional `region`/`rc` placement, basic
blocks with `scope.enter` / `scope.exit` and optional `region.enter` /
`region.exit` markers, block-local `%val` instructions, and terminators; the
format is documented in `src/ir/ir.h`).

`xo run` runs the full pipeline (`lex` -> `parse` -> `check` -> `ir` -> `region` -> `verify` -> `llvmgen`
-> `LLVMVerifyModule` -> `default<O2>` -> ORC LLJIT). There is no global scope
and no free `print`; output goes through `/ std/io` and `io.print(x)` (which
uses `std/io.xo` embedded via C23 `#embed` and calls the privileged
`runtime.print_value(x)` intrinsic). Top-level `^` never auto-prints; it infers
the process exit code: `unit` (no `^` or bare `^`) exits `0`, signed/unsigned
integers exit with their value (low 8 bits for POSIX status), and any other
type exits `1` (after releasing any RC-owned return value). `xo llvm` prints
the verified LLVM IR module before optimization. `xo build` emits a C `main()`
wrapper calling `xo.0` and returning the same inferred exit code, optimizes with
`default<O2>`, emits a PIC native object file, and links it with `CC` (default
`cc`) and `build/runtime/xo_rt.o` into `./<stem>` (or `-o <out>`).

`xo run`, `xo run --watch`, and `xo bench` track live and peak heap bytes across
regions, RC objects, list buffers, and scratch string builders, defaulting to a
memory cap of 50% of available Linux/cgroup v2 RAM (floored at 256 MiB when at
least 256 MiB is available). Pass `--mem-limit <limit>` or set `XO_MEM_LIMIT`
(`512M`, `2G`, `50%`, or `0` / `off` / `unlimited` to disable; `--mem-limit`
overrides `XO_MEM_LIMIT`). Executables produced by `xo build` run uncapped by
default and honor `XO_MEM_LIMIT` when set. With glibc, a program keeps memory it
has freed for its next large lists: up to 256 MiB in the main thread, and about
64 MiB in each worker thread that had some. The cap counts only what is in use.
Non-ASan builds also install a `sigaltstack` guard that reports
`xo runtime: stack overflow` and exits `1` on runaway recursion.
All three print diagnostics with notes exactly as `xo check` does and exit 1
on any error. Integer division and remainder trap on zero (and signed
`INT_MIN / -1`, `INT_MIN % -1`); shift counts are masked to `bit_width - 1`;
float-to-int casts saturate (`llvm.fptosi.sat` / `llvm.fptoui.sat`); float
`!=` and `!==` are unordered (`fcmp une`); out-of-bounds or negative list
indexing (`list.get` / `list.set`) traps with `llvm.trap`.

`xo check` treats the file's top-level statements as an implicit `<main>`
function and checks each function when it is first called, once per
distinct tuple of argument types (a *specialization*). It prints every
instance with the type of each expression it checked; the format is
documented at the top of `src/types/check.c`. Today the checker covers
integers (`i8`..`i64`, `ui8`..`ui64`, `byte`), floats (`f32`, `f64`), `bool`,
literal and interpolated strings (`str`), tuples (`(T0, T1, ...)`, `.0`/`.1`
projection, destructuring), lists (`[T]`, indexing, `[]` append, `.len`,
structural equality), hash maps (`/ std/collections/map`), inclusive integer
ranges (`a..b` as `for-in` iterables), `for-in` loops, `/ std/io`
(`io.print(x)`), named shapes (`%`, `@`, `name{ ... }`, field access/assignment, methods, `.`,
structural equality, match arms, `#` constants), anonymous `{ k: v }` objects,
`bytes` (`b'...'`/`b"..."`), `duration` (`5s`, `10ms`, `100us`, `2m`, `1h`),
`locator` (`p'...'`/`p"..."`), indexed-element assignment paths
(`~ pts[i].x = v`, `~ xss[i][j] = v`, `~ pts[i].tags[] = v`), bindings,
conditionals, loops, value/option/result/union matches, `option(T)` functions,
`&` effect blocks (`& { ... }` and `& name = { ... }`), `+` spawn and `-` join
tasks, and direct/method calls, with no implicit conversions. First-class `..`
range values and list arithmetic/ordering operators are still reported as not
supported yet.

The rules it enforces:

- `^ value` returns. In a function, mixing valued `^ expr` with a bare `^` or
  falling off the end produces `option(T)` (or `result(option(T), Err)` when
  combined with `!`); values print as `some(v)` or `none`, match via `|` with
  both `$ v { ... }` and `: { ... }` arms, and support structural `==`/`!=`.
  Top-level scripts remain non-option (`^` sets the process exit code: `unit`
  -> `0`, integers -> value, anything else -> `1`, without printing).
- A return type is inferred from the `^` values using a simple fixpoint
  pass. The first concrete `^` sets the type and every other `^` must
  match it; untagged literals adopt that type (integers defaulting to
  `i64` if no concrete `^` decides it). If a function's return type
  still cannot be determined after the fixpoint settles (for example
  `^ f()`), it is reported once as "cannot infer" and gets an error type
  so callers do not cascade.
- Nested functions and lambdas capture outer `$`, `~`, and parameter
  bindings by value at closure creation time, including transitive
  captures through enclosing functions. Later `~` reassignments outside
  the closure do not change the captured copy, and a function cannot
  assign to an outer binding. Top-level `$` functions and `#` constants
  remain direct references.
- A function is a value, with all that it captured: it can be returned, kept
  in a field, list, map or tuple, and captured by another function. It can be
  called with arguments of several types, unless different functions share its
  place, as in `[f, g]`: these take arguments of one type, which is found from
  their calls, and return one type. So do the functions that a recursion wraps
  turn by turn.
- A name is bound before it is used. Function bodies may call each other
  in any order, so recursion and mutual recursion work, but the code
  around a function sees it only from its binding on: `$ a = b()` before
  `$ b = ...` is "used before its definition", and an inner block that
  ends before the binding may use the name for its own.
- Nothing is shadowed. Within one function, parameters included, `$` or
  `#` on a name already bound there is an error, in an inner block too,
  and `~` on it reassigns it (only a `~` binding or a parameter, and only
  with a value of the same type). A local may reuse the name of an outer
  `$` or `~`, which the body cannot see; `$` or `#` on an outer function or
  constant is an error. A parameter may reuse any name.
- `#` binds a compile-time constant: a `SCREAMING_SNAKE_CASE` name and a
  value made of literals, other constants, function literals, operators,
  and casts.
- An untagged literal adopts the type of the other operand, the matched
  value, the `~` target, or the return type, and must fit it: with `n` an
  `i8`, `n + 1` is fine and `n + 200` is not. A minus directly on the literal
  is part of its value (`n + -128` fits); one further out negates at run time
  (`-(128)` does not). Next to a float, every literal becomes one: with `x` an
  `f32`, `x * 2` and `x * 0.1` are fine, and so is `2.5 + 1`. An integer that
  the float has no exact value for is an error (`x + 16777217`). A literal with
  a decimal point never becomes an integer. Variables adopt nothing, two
  explicit widths never mix, and a width tag carries the sign (`<i32> -32`,
  not `-<i32> 32`).
- A value of type unit cannot be bound or passed.
- Named shapes (`% name { ... }`) are file-scope stack value types (copied on
  binding, assignment, argument passing, and return; no heap allocation). `@`
  blocks add members in any order relative to `%`. A shape body holds
  single-item `$`/`~`/`#` bindings; function-literal members are methods and
  all other members are fields. Field defaults must be compile-time constants.
  Fields with no default are required in `name{ ... }` literals, and their
  types are fixed for the whole program (from default, first literal/use, or
  settled to `i64` for untagged integer literals). Methods are closed, take the
  receiver `.` as an implicit first argument (specialized as
  `shape.method(shape, args)`), and a plain method that falls off the end
  returns `.`. Field writes (`~ x.f = v`, `~ .a.b = v`, `~ pts[i].x = v`,
  `~ xss[i][j] = v`, `~ pts[i].tags[] = v`) require a `~` binding or parameter
  root and `~` fields along the entire path. Direct or indirect
  value-containment cycles are rejected. Shapes support structural
  `==`/`!=`/`===`/`!==` (including lists of shapes, rejecting shapes that hold
  functions, closures, or task handles), `match` by `%` and value arms, and `#`
  constants (including field defaults and field reads on constant shapes).
  Ordering and arithmetic on shapes are not supported.
- Open shapes (`% name(a, b) { ... }`) list the fields that have no one type.
  Each combination of types that literals give them makes a version of the
  shape, named after them (`box(i64)`, `box([str])`), whose methods and
  invariants are specialized and checked on their own; the fields that are not
  listed keep one type for the whole program. Versions are different types: they
  cannot be mixed in a list, a variable, or a return, and a `% name` match arm
  matches the one that the value can be. An open field left to its default has
  the type of the default.

  ```
  % box(v) {
    $ v
  }
  @ box {
    $ then = (f) {
      ^ box{ v: f(.v) }
    }
  }
  box{ v: 2 }.then((x) {
    ^ "{x}"
  })                             ; box{ v: "2" }
  ```
- A shape can always be printed. What is in it and has no text of its own is
  named: `button{ label: "ok", press: function }`. Alone, a function cannot be
  printed.
- Anonymous `{ k: v }` objects are structural stack value types with the same
  copy semantics as named shapes. Field order does not affect the type: fields
  are sorted byte-wise for layout and printing (`{ a: 1, b: "x" }`, `{}` for
  empty), and every field is mutable (`~`). They support field access/writes,
  structural equality, match value arms, and `#` constants, and have no methods
  or invariants.
- `bytes` (`b'...'` pure, `b"..."` rich with escapes and `{expr}`
  interpolation) and `locator` (`p'...'` pure, `p"..."` rich) share the
  `{ ptr, i64 len, ptr owner }` fat-slice representation and region/RC rules of
  `str`. Both support `.len`, byte-wise `==`/`!=`/`===`/`!==`, unsigned
  byte-wise `<`/`<=`/`>`/`>=`, `match`, `#` constants, map keys, and shape
  fields, printing as `b"..."` and `p"..."` with `"`, `\`, and non-printable
  bytes escaped as `\xHH`. `bytes` additionally supports `+` concatenation,
  bounds-checked byte indexing `b[i] -> ui8` (immutable), and `* x: b` byte
  iteration. Neither converts implicitly to or from `str`.
- `duration` (`us`, `ms`, `s`, `m`, `h`, e.g. `100us`, `5010ms`, `5s`, `2m`,
  `1h`, `0x10s`) is an `i64` nanosecond count supporting `+`, `-`, unary `-`,
  equality, ordering, `match`, `#` constants, map keys, and shape fields,
  printing with the largest exact unit (`0s`, `5010ms`, `5s`, `2m`, `1h`, or
  `ns` with a leading `-` when negative). Durations never mix with integers.
- Strings (`str`) are immutable `{ ptr, i64 len, ptr owner }` UTF-8 fat slices,
  where `len` is the byte length. `owner` is `NULL` for static constant-pool
  literals and region-allocated strings, and points to an `xo_rc_alloc` payload
  for RC-allocated strings (and slices sharing an RC source), so
  `xo_rc_retain`/`xo_rc_release` are no-ops on `NULL`. Pure `'...'` strings
  keep raw bytes and never interpolate; rich `"..."` strings decode `\n`, `\t`,
  `\r`, `\\`, `\"`, `\{`, `\}`, and `\xHH`/`\XHH`, and split unescaped `{expr}`
  holes in a later pass. Hole expressions may be any printable type (integers,
  floats, `bool`, `str`, shapes, lists, tuples, maps) and format identically to
  `io.print(x)`. A float is written with the fewest digits that read back as the same float
  (`0.1`, `0.3333333333333333`, `1e+23`), a whole one in full up to 17 digits, or 9 for `f32`.
  Strings support `==`, `!=`, `===`, `!==` (byte-wise via
  `xo_str_eq`), unsigned byte-wise lexicographic `<`, `<=`, `>`, `>=` (via
  `xo_str_cmp`), `+` concatenation on two `str` values (no implicit
  conversion; a sum of several, also with interpolated ones, is built as one
  string, and one that grows as in `~ s = s + x` is continued in place, so that
  takes time for `x` only), `s.len` (`i64`), bounds-checked byte indexing `s[i]` (`ui8` /
  `byte`, trapping on negative or out-of-range indices; `~ s[i] = v` is
  rejected because strings are immutable), `* b: s { ... }` byte iteration,
  `match` with `:` default, `#` constants (literals only), and shape fields.
- Lists (`[T]`) are primitive reference-semantic heap objects (`xo_list_t`:
  `{ data, len, cap, owner, region }`). Binding, assignment, passing,
  returning, and storing in a shape field copy the reference; copying a shape
  that holds a list shares that list. Because lists are primitive, binding a
  list with `$` makes both the binding and its elements immutable (`~ xs[i] = v`
  and `~ xs[] = v` require `~` or a parameter). Empty `[]` adopts its element
  type from context (other operand, `~` target, return type, shape field, or
  outer list literal), and `~ xs = []` from the value that is appended to it
  first (`~ xs[] = v`). `xs.len` returns `i64`. `xs[i]` and `~ xs[i] = v` check
  bounds as unsigned against `len` and trap on negative or out-of-range
  indices; `~ xs[] = v` appends, growing capacity `0 -> 4 -> x2` from the
  list's owning region (or `realloc`/aligned alloc for RC lists).
  `~ obj.f[] = v` and `~ .f[i] = v` follow the normal field-write mutability
  rules. Lists support structural `==`/`!=`/`===`/`!==`, including lists of
  comparable shapes.
- Tuples (`(T0, T1, ...)`) are immutable stack value types of two or more
  elements (no trailing comma; single `(expr)` remains grouping). Elements are
  projected by 0-based index (`t.0`, `t.1`, nested `t.0.1`) or destructured via
  `$ (a, b) = expr`, `~ (a, b) = expr` (declaring new mutable bindings or
  reassigning existing `~`/parameter bindings), and `* (k, v): xs { ... }`,
  with `_` discard and nested patterns (`#` constant destructuring is rejected).
  Tuples print/interpolate as `(e0, e1)` (with strings quoted), support
  element-wise structural `==`/`!=`/`===`/`!==`, and may be used as map keys
  when all element types are valid map keys.
- Hash maps (`/ std/collections/map`) are standard-library reference-semantic
  heap objects (`xo_map_t`: compact insertion-ordered entry table plus a
  power-of-two open-addressed index table hashed by kind and value;
  there is no map-literal syntax, keeping `{ k: v }` reserved for objects). The
  compiler makes the code that finds, puts, and removes entries for each map type
  (`src/llvmgen/emit/map_table.c`); the runtime makes room.
  Because maps are standard-library types rather than primitive types, `$ m`
  only prevents reassigning `m` itself (`~ m = other` requires `~ m`), and
  mutating methods (`put`, `remove`, `seed`) are allowed through `$`.
  `$ m = map.make()` specializes per call site from key/value operations in the checker's fixpoint
  pass (an untouched empty map settles to `map(i64, i64)`), and
  `map.from_indexed(xs)` keys a list by `i64` index. Valid keys are integers,
  `bool`, `str`, tuples of valid keys, and unions of valid keys (mixed keys such
  as `1` and `'1'` on one map widen `K` automatically and stay distinct).
  Methods: `m.put(k, v)` (fluent, returns `m`), `m.get(k)` -> `option(V)`,
  `m.remove(k)` -> `option(V)`, `m.has(k)` -> `bool`, `m.len()` -> `i64`,
  `m.is_empty()` -> `bool`, `m.seed(k0, k1)` -> `result(map(K, V), str)`
  (`ok(m)` when empty, `err("cannot reseed non-empty map")` otherwise; see below),
  `m.keys()` -> `[K]`, `m.values()` -> `[V]`, `m.entries()` / `m.to_list()` ->
  `[(K, V)]`, `m.hash_key(k)` -> `ui64`, and `m.bucket_index(k)` -> `i64`.
  Maps allocate in the enclosing region when non-escaping without RC elements
  and promote to RC otherwise, print/interpolate in deterministic insertion
  order (`map{}` / `map{ "a": 1, "b": 2 }`), and support order-independent
  structural `==`/`!=`/`===`/`!==` when `V` is comparable.
  Keys are hashed with a few multiplications (after wyhash), which is fast, but
  lets anyone who picks the keys pick ones that collide and make the map slow. A
  map that stores keys from strangers should call `m.seed(k0, k1)` first, in a `&` block, with
  secret random numbers: from then on it uses SipHash-2-4 with those, which is
  slower. Only `hash_key` and `bucket_index` give other values for it.
- Inclusive integer ranges (`a..b`) are valid only as `for-in` iterables;
  descending ranges iterate zero times, and iteration guards against overflow
  at the integer type's maximum (`cur < end` before incrementing).
- `for-in` (`* x: iterable { ... }`) binds `x` immutably in the loop body
  scope (no shadowing). Over a list, length is re-read on each check so appends
  during the loop are visible. `<`, `>`, and `^` exit the body scope (and its
  per-iteration region) cleanly.
- Heap lifetime and RC ownership: non-escaping lists and interpolated strings
  live in the innermost enclosing scope's `xo_region_t` bump arena and are
  freed in bulk on `region.exit`. Values that escape (returned, stored into
  an outer scope or across a loop, passed to an escaping parameter, or
  containers receiving RC-capable elements) promote to `xo_rc_alloc`. For
  values that may be RC-owned, the compiler inserts explicit `retain`,
  `release`, `release.slot`, and `clear.slot` IR instructions
  (`src/ir/rc/rc.c`): producers yield 1 owned ref, and what is read from a
  slot, field, or list is only borrowed until something keeps it. The last read
  of a slot moves its ref out and clears the slot, returns transfer ownership to
  the caller, overwrites release the old value, and scope exits release owned
  RC slots (zeroed on entry and on release to prevent double-frees). Counts are
  updated atomically only while threads of tasks run (`xo_rt_rc_mode`), so a program
  without tasks does not pay for them. Memory for
  these values comes from `runtime/xo_heap.c`, where each thread keeps what it
  frees, since tasks often free what another thread allocated.
- Modules (`/` import, `\` export): each import binds its last path segment
  (`/ std/io` binds `io`, `/ ./math` binds `math`). Relative imports resolve to
  `<path>.xo` or a directory module (sorted `*.xo` files with unioned exports).
  Private names stay module-local; only `\ name` / `\ a, b` exports are visible
  via `mod.name` (or `mod.shape{ ... }`). Standard library modules (`std/io`,
  `std/str`, `std/list`, `std/collection`, `std/os`, `std/fs`, `std/time`, `std/math`, `std/json`, `std/net`, `std/http`, `std/sync`, `std/c`, `std/regex`, `std/collections/map`) are versioned with the compiler
  and embedded via C23 `#embed` (override with `XO_STD_DIR`). `std/str` exports
  `from`, `len`, `is_empty`, `cat`, `contains`, `starts_with`, `ends_with`,
  `get`, `slice`, `trim`, `to_lower`, `to_upper`, `split`, `replace`, `join`,
  `repeat`, `parse_int`, `parse_float`, `find`, `find_byte`, `find_last_byte`, `count_byte`, `cut`,
  `of_byte`, and `decode`. All but `from` take text only, no lists.
  What searches, cuts, or joins (`len`, `is_empty`, `cat`, `contains`, `starts_with`,
  `ends_with`, `get`, `slice`, `trim`, `split`, `replace`, `join`, `find`, `find_byte`,
  `find_last_byte`, `count_byte`, `cut`) takes `str` or `bytes`, but not both at once, and
  gives what it got. The others are for `str`. A byte (for `find_byte`, `find_last_byte`,
  `count_byte`, and `of_byte`) is a `ui8`, as `s[i]` gives it, or a plain number up to 255.
  A `slice` of a `str` may not cut a character in
  two, one of `bytes` may start and end anywhere. Contracts may call `contains`,
  `starts_with`, `ends_with`, `find`, `cut`, and `trim`.
  `std/list` exports `len`, `is_empty`, `get`, `contains`, and `sort` for lists
  of any element type. They leave the list they are given as it is.
  `std/collection` has the rest, as methods that can be chained:
  `collection.from(xs)` wraps a list in a collection with `len`, `is_empty`,
  `get`, `first`, `last`, `contains`, `map`, `filter`, `reduce`, `sort`,
  `sort_by`, and `reverse`, and `.items` is the list
  inside. `sort` orders everything that `==` compares: tuples and shapes by the
  first field that differs, lists by the first element that does, `_` before `|`,
  `none` before any value, and NaN last (`src/llvmgen/order.c`). It sorts numbers
  and durations with a radix sort in the runtime (`runtime/xo_sort.c`), and
  everything else, like `sort_by`, with a merge sort. Both sorts are
  stable, and `get` returns an option instead of trapping. An argument that does
  not fit is reported at the call (`src/types/check/stdlist.c`):

  ```
  $ pairs = [(2, 'b'), (1, 'a')]
  list.sort(pairs)               ; [(1, "a"), (2, "b")]
  collection.from([5, 3, 8]).filter((x) {
    ^ x > 4
  }).sort_by((a, b) {
    ^ a > b                      ; whether a must come before b
  }).map((x) {
    ^ "#{x}"
  }).items                       ; ["#8", "#5"]
  collection.from([1, 2, 3]).reduce(0, (acc, x) {   ; 6
    ^ acc + x
  })
  ```

  `std/io` also writes without a newline (`write`, `write_range`), writes to
  stderr (`eprint`), reads stdin (`read`, `read_lines`), and collects what a task
  writes (`hold`, `held`); `std/os` has `args`,
  `env`, `run`, and `limit_threads`; `std/fs` has `read`, `read_upto`, `map`, `list`, `kind`,
  `stat`, and `real`, and changes files with `write`, `append`, `make_dir`, `rename`,
  `copy`, `remove`, and `remove_all`; failures are `result` errors.
  `std/json` has `parse`, `write`, and `pretty`. What `parse` returns is read with
  `get`, `at`, `str`, `int`, `float`, `bool`, `items`, `fields`, `has`, `len`, and
  `kind`; `get` and `at` never fail, and a field that is missing is an error where
  a value is taken out. `write` takes any value without functions, tasks, results,
  and `bytes` in it: shapes, objects, and maps with `str` keys become objects, `none`
  becomes `null`, and a duration becomes a string:

  ```
  & user = {
    $ v = json.parse(text)
    $ name = v.get("name").str()
    $ city = v.get("address").get("city").str()   ; err("'address' is missing")
    ^ { name: name, city: city }
  }
  json.write({ name: "Ann", tags: ["a", "b"] })   ; {"name":"Ann","tags":["a","b"]}
  ```

  The compiler makes the code that writes a type, as it does for `io.print`
  (`src/llvmgen/print/fmt.c`), and the parser is in `runtime/json/`.
  `std/net` has TCP connections: `connect` gives one, and `listen` a server whose
  `accept` waits for the next. A connection has `read`, `read_line`, `write`,
  `timeout`, `address`, and `close`, and closes by itself when nothing uses it
  anymore. Reading gives an option that is `none` when the other side has finished,
  which ends an `&` block:

  ```
  $ echo = (conn) {
    & {
      * {
        $ line = conn.read_line()
        conn.write("you said {line}\n")
      }
    }
  }
  & {
    $ server = net.listen("localhost:9000")
    * {
      $ conn = server.accept()
      + echo(conn)
    }
  }
  ```

  Waiting blocks a thread, so at most as many tasks as there are threads can wait
  for connections at once (`runtime/net/`).
  `std/http` asks web servers. `get` and `post` give a reply with `status`, `body`,
  and `header(name)`; `request` makes one step by step, with `header`, `query`,
  `body`, `timeout`, and `send`:

  ```
  & name = {
    $ r = http.get("https://api.example.com/users/1")
    $ v = json.parse(r.body)
    $ name = v.get("name").str()
    ^ name
  }
  $ asking = http.request("POST", "https://api.example.com/users").timeout(5s)
  $ typed = asking.header("Content-Type", "application/json")
  io.print(typed.body(json.write({ name: "Ann" })).send())
  ```

  A status such as 404 is a normal reply, and an `err` means that there was none. A
  request gives up after 30 seconds unless it says otherwise. GET and HEAD go where a
  page was moved to, up to 10 times, and leave `Authorization` and `Cookie` out when
  that is another server. Connections are kept for the next request
  (`runtime/http/client.c`). For `https` the runtime loads the OpenSSL of the computer
  (version 3 or 4) when a program first needs it, and always checks the certificate;
  `SSL_CERT_FILE` names other authorities to trust (`runtime/http/tls.c`).

  `http.serve` answers requests with what a function returns for each. A request has
  `method`, `path`, `query(name)`, `header(name)`, and `body`:

  ```
  & {
    http.serve("localhost:8080", (req) {
      ? req.path == "/hello" {
        ^ http.json({ hello: "world" })
      }
      ? req.path == "/" {
        ^ http.reply(200, "<h1>Hello</h1>").header("Content-Type", "text/html")
      }
      ^ http.reply(404, "not found")
    })
  }
  ```

  It only returns when it cannot listen, and the `&` block then ends the program with the
  reason. Each request runs in a task, which starts when all of it has arrived: some threads
  watch all connections together, and the one that gets a request answers it
  (`runtime/http/server.c`), so clients that are slow or silent take none from the others.
  There are as many of these as other tasks have (up to 16), and so many requests are
  answered at once; more wait. `path` has `%20` and the like replaced, and never has `..` in
  it. A body can have 10 MB and all headers 64 KB; connections are closed after 60 seconds
  without a request. `xo run --watch` swaps the code of a server while it runs. It speaks
  HTTP/1.1 without encryption, for which it needs a server such as Caddy in front.
  `std/sync` holds what several tasks change, such as what a server counts. `sync.from(value)`
  makes a sync value from a list, map, number, text, or shape. `use(f)` runs `f` on what is
  inside while other tasks wait for their turn, and returns what `f` returns; `change(f)`
  puts what `f` returns inside; and `get()` returns a copy:

  ```
  $ visits = sync.from(0)
  $ paths = sync.from([""])
  & {
    http.serve("localhost:8080", (req) {
      $ visit = visits.change((n) {
        ^ n + 1
      })
      paths.use((xs) {
        ~ xs[] = req.path
      })
      ^ http.reply(200, "visit {visit}, paths: {paths.get()}")
    })
  }
  ```

  Lists and maps are copied on their way in and out, so nothing outside can still change
  what is inside (`src/ir/tasks/sync.c`). A turn cannot start a task, wait for one, or use a
  sync value, because tasks could then wait for each other forever: that is a compile error,
  or ends the program where the compiler cannot see it (`runtime/xo_sync.c`).
  `std/regex` has
  `compile`, `has`, `find`, `find_all`, `lines`, `replace`, and more on top of
  the engine in `runtime/regex/`, in the syntax of Perl. These are rows of one
  table of runtime calls
  (`src/types/rtcall.c`) that share one IR instruction. `std/math` has `min`,
  `max`, `clamp`, `abs`, and `sign` for numbers of any type, and for floats rounding,
  roots, powers, logarithms, and angles; those are another instruction, with the
  table in `src/types/mathfn.c`. `/ runtime` is restricted to
  embedded `std/` sources. There is no free `print`; import `/ std/io` and call
  `io.print(x)`.
- `&` effect blocks (`& { ... }` and `& name = { ... }`) create a nested scope
  that auto-unwraps calls and method calls of type `result(Ok, Err)`,
  `option(T)`, and `result(option(T), Err)` in `$` bindings, `~` assignments,
  expression statements, and `^` operands, stopping at the first error or
  `none` (producing `none` for option-only blocks or `ok(none)` when combined
  with `result`). Inside an effect block, `^` and `!` end the block rather
  than the enclosing function (falling off the end succeeds with unit). A bound
  block binds `name` immutably after the block: to the success type if it cannot
  fail, to the error type if it has no success exit, to `option(T)` when only
  `option` short-circuits occur, or to `result(Ok, Err)` whenever both success
  and error exits exist (even when `Ok` and `Err` are the same type, with union
  `Ok` or `Err` when multiple types occur). An unbound block propagates failure
  to the nearest enclosing effect block, as a `!` (or bare `^` for `option`) of
  the enclosing function, or to stderr with exit status 1 at the top level.
  It has nobody to give a value to, so `^ x` in it is a compile error, and `^`
  alone ends it.
- A name that nothing uses is a compile error: a value, a function, a constant, a
  module, a loop variable, and what a match or a tuple gives. So is a value that is
  only ever replaced (`src/types/scope/unused.c`). Parameters may stay unused, since
  callers decide how many there are, and what a module exports counts as used. `_`
  stands where a name must be and nobody needs it:

  ```
  * _: 1..3 { ... }              ; three times
  * (name, _): pairs { ... }
  | find(x) {
    $ _ { ... }                  ; there is one, whichever it is
    : { ... }
  }
  & _ = { ... }                  ; stops at an error, and the program goes on
  - _ = task                     ; waits, and ignores what it gives
  ```
- An error that nothing looks at is a compile error: a call that can fail cannot
  be a statement on its own outside an effect block. `$ _ = f()` ignores what
  `f` gives, whatever it is. In an effect block it still stops at an error, as
  every `$` does. A `none` may always be ignored, and a spawned task that nobody
  joins still reports its error when the program ends.

  ```
  fs.remove("old.tmp")          ; error: this can fail, and nothing looks at the error
  & { fs.remove("old.tmp") }    ; an error ends the program, or the function around it
  $ _ = fs.remove("old.tmp")    ; fine if it was not there
  ```
- `+` spawn and `-` join tasks run concurrently on a lazy pthread worker pool
  (`min(online CPUs, 16)`, bounded queue with inline helping to avoid deadlock):
  - Spawn forms: `+ name = { ... }`, `+ name = () { ... }`,
    `+ name = () [caps] { ... }`, `+ name = f(args)` / `+ name = obj.m(args)`,
    and their unbound forms (`+ { ... }`, `+ f(args)`, etc.). Call-body
    arguments are evaluated in order in the spawner before spawning. Captures
    follow closure by-value semantics; optional `[caps]` validates visible names
    without restricting automatic capture; all task captures and call arguments
    are placed on the RC heap. `^` and `!` inside a task body end that task.
  - Lists and maps: a task cannot change those it gets from outside, directly or through
    what it calls, because others may use them at the same time. That is a compile error;
    `std/sync` holds what tasks change together. A task may change what it makes itself, and
    what is made in the call that starts it (`+ f([1, 2])`). It keeps lists and maps as they
    were when it started, as it does with numbers: where they may change while it can still
    run, it gets a copy (`src/ir/tasks/`).

    ```
    $ add = (xs, x) {
      ~ xs[] = x
    }
    ~ xs = [1, 2]
    + h = first(xs)
    ~ xs[0] = 5     ; the task still has the 1
    + add(xs, 3)    ; error: a task cannot change 'xs', because others may use it ...
    ```
  - Handle type: `task(Ok, Err)` (`task(T, never)` when the body cannot fail).
    Handles are first-class values (bind, pass, return, store in lists/shapes,
    capture), cannot be printed, interpolated, compared with `==`/`!=`, or used
    in contracts, and are never auto-unwrapped by name.
  - Join forms: `- h`, `- r = h`, `- { ... }`, `- r = { ... }`. Joining a handle
    waits for completion; `- r = h` binds plain `Ok` if `Err` is `never`, `Err`
    if `Ok` is `never`, or `result(Ok, Err)` otherwise. Inside `&`, `- v = h` on
    a fallible handle auto-unwraps `v : Ok` and stops `&` on error (infallible
    `task(result(...), never)` is not double-unwrapped); unbound `- h` and
    `- { ... }` propagate failure like unbound `&`, while bound `- r = { ... }`
    is always an error boundary. As in an unbound `&`, `^ x` in `- { ... }` is a
    compile error. Joining the same handle twice is a static error
    on a straight-line path and a runtime fatal (`xo runtime: task joined twice`)
    otherwise.
  - Join blocks (`- { ... }`, `- r = { ... }`) track ownership dynamically on a
    per-thread frame stack (including tasks spawned by called helpers) and wait
    for unjoined owned tasks in spawn order on any exit; the first failed task
    in spawn order fails the block.
  - Detaching, nested spawns, and process exit: dropping a handle detaches the
    task (which keeps running). A task waits for its own unjoined child tasks
    before finishing, failing with `"task failed: <child error>"` if any child
    failed. Before process exit, the runtime waits for all remaining tasks; if
    any detached task failed and the exit code would otherwise be 0, each
    failure is printed to stderr in completion order and the process exits 1.
- Code that can never run is an error: anything after a `^`, a `!`, a `<`
  or a `>` in the same block, after an if / else chain or a match none of
  whose branches reaches its end, or after a `*` loop with no condition
  and no `<` that can run. Conditions are not evaluated, so `? _ { ... }` can run. The
  unreachable code is reported once and not checked further.

An error the type check finds inside a function is followed by one note
per call that led to it, innermost first, back to the call in the
script:

```
add.xo:2:5: error: mismatched operand types for '+': i64 and f64 (no implicit conversion)
add.xo:5:9: note: in add(i64, f64), called here
```

Calls with the same argument types share one instance, so the note names
the first of them. A chain of more than 8 calls shows the first 7 and the
outermost, and says how many it leaves out. Errors reported by the resolve
pass (such as unreachable code) have no notes.

## C libraries

A program can call any installed C library that has a header. `/ c/sqlite3` reads
`sqlite3.h` with libclang, so the types, the constants and the layout of the structs are
those that a C program would get. `examples/c/` has a list of notes in SQLite and a small
game with SDL.

```
/ std/io
/ c/sqlite3

~ db
? sqlite3.open('shop.db', &db) != sqlite3.OK {
  ! 'cannot open shop.db'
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
sqlite3.close(db)
```

- **Header and library.** `/ c/SDL3/SDL` is the header `SDL3/SDL.h`. `pkg-config` tells
  where it is and which library goes with it, by the name of one of the parts; where a
  package has another name, put it first: `/ c/libjpeg/jpeglib`. `xo run` opens the library,
  and `xo build` links the program to it.
- **Names.** `sqlite3.close` is `sqlite3_close`, and `sqlite3.OK` is `SQLITE_OK`. The full
  name works too, and an exact name wins over a short one. Names that start with something
  else than the header does have no short one: `jpeglib.jpeg_std_error`.
- **Numbers** have the width they have in C: `int` is `i32`, `float` is `f32`. A written
  number and a constant of a header take the type that C wants, so `10` is fine for a
  `float`. Variables need a cast.
- **Text.** C gets a copy, which is gone after the call. In C a text ends at its first zero
  byte, so a text with one in it cannot be passed: the call can fail, as those of `std/fs`
  can. That is not so where the program shows that there is none: in a text written in the
  program, in one made of such texts and numbers, and in a name for one of them. So
  `sqlite3.open('shop.db', &db)` gives a status, and `sqlite3.open(path, &db)` a status or an
  error:

  ```
  & {
    $ status = sqlite3.open(path, &db)
    ? status != sqlite3.OK {
      ! "cannot open {path}"
    }
  }
  ```

  A `const char *` that a function returns is an option of a text: `none` for NULL.
- **Results that C writes.** `&db` passes a variable, as in C. `~ db` without a value makes
  one whose type the header tells. Reading it before a call has written it is a compile
  error. A name bound with `$` can be passed where the header says `const`.
- **Pointers** have the type of the header, so `stmt` in place of `db` is a compile error.
  `0` is NULL, also in `window == 0`. They can be kept, passed and compared, but not printed.
  One that a function returns is an option, `none` for NULL, so an effect block or a match
  takes it out: `$ keys = SDL.GetKeyboardState(0)`. Those that C writes with `&` or that are
  in a struct are not.
- **Behind a pointer.** `frame.width` reads a field and `keys[3]` an element. What can be read
  can also be written, unless the header says `const`. As with a list, the name then has to be
  bound with `~`: `~ frame.width = 640`, `~ pixels[i] = 0`. NULL stops the program with a
  message. A `void *` has no elements, because the header does not say what is there.
- **`const`** is part of the type of a pointer, and it stays: a `const Frame *` cannot be
  passed or stored where C may change what is there. The other way round is fine.
- **Structs** work as shapes do: `SDL.FRect{ x: 10, w: 50 }`, `~ box.x = box.x + step`,
  lists of them. What a literal leaves out is zero. Of a union such as `SDL_Event`, every
  member can be read: `event.key.scancode`. Printed, a pointer in a struct is `pointer` or
  `NULL`, and arrays and unions are just `array` and `union`.
- **Lists and `bytes`** give C their elements. If C may change them, that counts as changing
  the list.
- **`std/c`** has what headers do not tell. `c.text(p)` is the text at a `char *`, which some
  functions return for you to free, and which structs have. `c.bytes(p, n)` is a copy of `n`
  bytes at a pointer. `c.using(p, free, use)` calls `use` with `p`, then `free`, and gives
  what `use` gave.

xo never frees what a library made. With `c.using` that happens also when something fails in
between, where a `!` or an effect block would leave the function before it gets to the end:

```
$ finalize = (stmt) {
  sqlite3.finalize(stmt)
}

$ price = c.using(stmt, finalize, (stmt) {
  ? sqlite3.step(stmt) != sqlite3.ROW {
    ! 'not found'
  }
  ^ sqlite3.column_int(stmt, 0)
})
```

**What can go wrong.** xo cannot see what C does with memory. These crash a program, or give
it wrong values, and nothing warns you:

- using a pointer after the library freed it, such as `db` after `sqlite3.close(db)`
- an index or a length that is too large: `keys[i]`, `c.bytes(p, n)`, or the length that
  goes with a list. A write with such an index, `~ pixels[i] = 0`, changes memory that
  belongs to something else, so the crash can come much later.
- a function that keeps a text or a `&x` after it returned. For `sqlite3.bind_text`, pass
  `sqlite3.TRANSIENT`, which makes SQLite copy the text.

**Tasks** cannot use a C pointer from outside, nor a struct with one in it. That is a compile
error. Keep it in `sync.from(db)`, and only use it inside `use` and `change`. xo sees
pointers, but not what a library shares behind them: SDL, for one, wants most of its calls
from the main program.

**What does not work yet**, each a compile error where a program uses it:

- callbacks, functions with any number of arguments such as `curl_easy_setopt`, structs
  passed or returned by value, functions that are only in the header, and macros that take
  arguments
- fields that are arrays or bit fields, and as a value a struct that is packed or has bit
  fields
- in a variable or a list, writing to a union or to a field in a part that has no name
- writing a struct as JSON that has a pointer, an array or a union in it

`xo verify` knows nothing of what C returns or changes, nor of what is behind a pointer or
in a union. A contract cannot call C.

## Contracts

Functions, loops and shapes can say what must hold. The clauses sit in a
comma-separated `[ ... ]` list between the header and `{`, and add no keywords:

```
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

% Range [? .lo <= .hi] {
  ~ lo
  ~ hi
}

* i: 0..xs.len - 1 [? best >= 0 && best < xs.len] {
```

| Clause | On | Holds |
| --- | --- | --- |
| `?` | function | when it is called |
| `^` | function | of the value `^` returns, which is `.` |
| `!` | function | of the value `!` returns, which is `.` |
| `?` | `%` shape | of every value built, and after every field write; `.` is the value |
| `?` | loop | on entry and after every iteration |

Each clause must be `bool` and pure: no printing, sleeping, clock, list
writes, tasks (`+`/`-`), function values or captured variables. Several clauses are checked
separately and must all hold. A loop invariant cannot use the loop variable. A
shape invariant is checked after each field write, so two fields that must
change together cannot be updated one at a time: build a new value instead.

`xo run` and `xo build` check every clause as the program runs. One that fails
ends the program with status 1. For example, `half.xo` breaks its own promise
at zero:

```
$ half = (n) [
  ? n >= 0,
  ^ . < n
] {
  ^ n / 2
}

half(0)
```

```
xo runtime: half.xo:3: postcondition of 'half' failed: ^ . < n
```

Clauses inside `[ ... ]` are always comma-separated; newlines are up to the
user, both inside and around `[ ... ]`, and `[]` is allowed.

### `xo verify`

`xo verify` tries to prove, for every input, that no contract fails, no list
index is out of bounds and no division traps: the divisor is never zero, and a
signed `/` or `%` never takes the type's minimum by `-1`. A precondition such
as `? b > 0` rules out both. It needs
[`z3`](https://github.com/Z3Prover/z3) on `PATH`, and starts it once per run.
`--emit-smt` prints the SMT-LIB2 instead and needs no `z3`.

For `half.xo` it says:

```
ok      main: 1 obligation
FAIL    half(i64)
  half.xo:3: postcondition of 'half' failed: ^ . < n, at half.xo:5
    counterexample: n = 0
1 ok, 1 failed, 0 unknown
```

It exits 0 only when everything is proven. `unknown` means it could not decide:
floats, comparing lists by content, calls of function values, values a closure
captured, the clock, recursion without a contract, what a loop changes and no
invariant describes, what a call changes or returns and no contract states, what
is in a sync value, or a solver timeout (`--timeout`, 2000 ms by default). A task
body is proved with what the task got when it started, and joining it gives what
it returned: no other task can change that. A contract that is never
reached is `unknown` too: that of a function nothing calls (functions are only
type-checked when called), or the invariant of a shape nothing builds. Proofs
are cached under `v<schema>/verify/`, so unchanged functions verify at once.

Verification is modular. A caller sees only a callee's contract, and a loop
only its invariants (a function with no contract and no loop is evaluated in
place). When the solver finds a counterexample, `xo verify` first rules out a
call returning a list the caller kept to itself (one it made, received as an
unaliased parameter, or got from an earlier call that took no list), and then
runs the function on the solver's inputs with printing and sleeping muted.
`FAIL` is reported only when that run breaks the obligation; if the run passes
or cannot finish (for example because a callee's postcondition or a loop
invariant said too little), the obligation is `unknown`. What it assumes:

- Termination is not proven: a postcondition is shown to hold if the function
  returns.
- What a function calls does not trap. The callee is reported on its own, so
  a caller can read `ok` while its callee reads `FAIL`; the exit status covers
  both. A standard library function is reported, as `unknown`, only when it calls
  a function of yours whose contract is not proven for every value
  (`collection.from(xs).map(half)` with a precondition on `half`).
- A list holds at most 2^62 elements.
- Printing and sleeping change no value.

## Requirements

- A C23 compiler (GCC or Clang)
- LLVM, with `llvm-config` on your `PATH` (developed against LLVM 23)
- GNU Make
- For programs that import `c/..`: libclang (package `clang`, or `libclang-dev` on Debian and
  Ubuntu) and `pkg-config`. Nothing else needs them.
- [`just`](https://github.com/casey/just) (optional)

If `llvm-config` isn't on your `PATH`, point the build at it:
`make LLVM_CONFIG=/path/to/llvm-config`.

## Building

```sh
make             # release build: build/xo and build/runtime/xo_rt.o
make debug       # -g -O0 with ASan and UBSan: build/debug/xo and build/runtime/xo_rt.o
make test        # unit tests, CLI smoke tests, and lexer, parser, checker, IR, run/llvm, build and verify golden tests
make bench       # cross-language benchmark suite (xo vs C/Rust/Go/JS/Python)
make bench-check # build all benchmarks and verify byte-for-byte stdout parity
make bench-http  # compare http.serve with the web servers of other languages
make clean       # remove build/
```

Release and debug builds use separate object trees (`build/obj` and
`build/debug/obj`), so you can switch between them without a clean.

With `just`:

```sh
just build         # make
just debug         # make debug
just test          # make test
just bench         # make bench (forwards extra args to benchmarks/run.py)
just bench-check   # make bench-check
just bench-http    # make bench-http (forwards extra args to benchmarks/run_http.py)
just clean         # make clean
just run version   # build, then run build/xo with the given arguments
```

## Layout

```
src/main.c     thin CLI entry point and command dispatch
src/cli/       subcommand implementations (`io`, `cmds`, `pipeline`, `run`, `build`, `watch`, `verify`, `syntax`, `fmt`)
src/report.c   human-readable and JSON printers for profiling and `xo bench`
src/base/      arena allocator, string slices, growable arrays, hash map, BLAKE3 (`blake3`), monotonic timer (`time.h`)
src/cache/     per-function content-addressed on-disk `.o` cache, and proven verdicts (`cache`)
src/smt/       SMT-LIB2 verifier behind `xo verify`: `sorts`, `effects`, `encode`, `inst`, `calls`, `run`, `solver`
src/modules/   module loader (`loader/{io,resolve,loader}`), and C23 `#embed` stdlib (`std_embed`)
src/cheader/   headers of C libraries: `find` (pkg-config), `clang` (opens libclang), `read` (names, types, constants), `record` (where fields are), and `load` (opens the library)
std/           versioned xo standard library (`std/io.xo`, `std/str.xo`, `std/list.xo`, `std/collection.xo`, `std/os.xo`, `std/fs.xo`, `std/time.xo`, `std/math.xo`, `std/json.xo`, `std/net.xo`, `std/http.xo`, `std/http/as_json.xo`, `std/sync.xo`, `std/c.xo`, `std/regex.xo`, `std/collections/map.xo`)
examples/      small programs, `c/`, two that use C libraries, `radix/`, a radix sort, and `ripgrep/`, a port of ripgrep in several modules
src/syntax/    `spec`, `lexer/{lexer,scan}`, `parser/{parser,nodes,expr,stmt,contracts}`, `ast`, and `textmate`
src/fmt/       `xo fmt`: `tokens` (spaces) and `fmt` (lines and comments)
src/types/     `types/{types,literal,string}`, `rtcall`, `mathfn`, `scope/{table,expr,const,stmt,scope,interp,reach,shapes}`, `check/{sym,expr,expr_list,stmt,stdlist,specialize,diag,interp,print,shapes,methods,check}` (umbrella headers stay at `src/types/{types,scope,check}.h`)
src/ir/        `ir/{types,inst,module}.h` (re-exported by `ir.h`), `lower/`, `tasks/` (what tasks may change, and the copies they get), `joins`, `region/`, `rc/`, `borrow`, `presize`, `inline/`, `bounds/`, `hash/`, `verify/`, and `print`
src/llvmgen/   `emit/{types,inst,inst_heap,inst_map,map_table,fn,object}`, `ops`, `order`, `print/fmt`, `inline_list`, `inline_rc`, `jit/{jit,exec}`, `hotswap/{slots,reload,hotswap}`, `parallel`, and `aot`
runtime/       standalone C23 runtime (`xo_print`, `xo_alloc`, `xo_heap`, `xo_list`, `xo_rows`, `xo_sort`, `xo_map`, `xo_strbuf`, `xo_num` (numbers from and to text), `xo_mem`, `xo_rt_hotswap`, `xo_task`, `xo_copy`, `xo_sync`, `xo_sys`, `xo_fs`, `xo_c` (text for C, and what is at its pointers), public `xo_rt.h`), `json/`: `read` and `write` (the calls of `std/json`), `net/`: `dial` (waiting, names, connecting) and `net` (the calls of `std/net`), `http/`: `url`, `message`, `tls`, `client`, and `server` (the calls of `std/http`), and `regex/`: `parse`, `compile`, `finder` (prefilters), `dfa`, `vm`, `unicode` with `tables.h` (written by `tables.pl`), and `regex` (the calls of `std/regex`)
tests/unit/    unit tests mirroring every `.c` file under `src/` and `runtime/` (`tests/unit/<dir>/<name>.c`)
tests/golden/  golden test suites and fixtures (`lex`, `parse`, `fmt`, `check`, `ir`, `emit`, `run`, `verify`, `*.sh`)
tests/         shared harness (`test.h`, `run_suites.sh`) and CLI/cache/watch/mem_limit/verify integration tests (`{cli,cache,watch,mem_limit,verify,ripgrep}.sh`); the verify ones that need a solver are skipped without `z3`
benchmarks/    scaled cross-language benchmarks modeled on `examples/` and the `run.py` comparison harness, and `run_http.py` for web servers
NORTHSTAR.md   design direction and language grammar
```

All compiler data is allocated from arenas (`src/base/arena.h`) and released
together, so there are no per-object frees. The exceptions are scratch
buffers that grow with `realloc()`: the driver's source read, the lexer's
tokens, and the parser's nodes and child lists. Each is copied into the
arena once, at its exact size, and freed before returning.

## License

Licensed under the [MIT License](LICENSE).
