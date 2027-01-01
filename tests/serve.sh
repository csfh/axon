#!/bin/sh
# http.serve in whole programs: many clients at once, new code while it runs, its end, and
# routes.

set -u

BIN="${1:-./build/debug/xo}"
failures=0
passed=0

tmp_dir=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null; rm -rf "$tmp_dir"' EXIT
export AXON_CACHE_DIR="$tmp_dir/cache"

# check NAME GOT WANT
check() {
    if [ "$2" = "$3" ]; then
        printf '  ok   %s\n' "$1"
        passed=$((passed + 1))
    else
        printf 'FAIL %s: got "%s", want "%s"\n' "$1" "$2" "$3" >&2
        failures=$((failures + 1))
    fi
}

# until_true COMMAND..: tries it for a minute at most
until_true() {
    tries=0
    while ! "$@" >/dev/null 2>&1; do
        tries=$((tries + 1))
        [ "$tries" -lt 1200 ] || return 1
        sleep 0.05
    done
}

# A port that is free now. Nobody else gets it that soon.
cat >"$tmp_dir/port.xo" <<'EOF'
/ std/io
/ std/net
& {
  $ server = net.listen("127.0.0.1:0")
  io.print(server.address())
}
EOF

cat >"$tmp_dir/server.xo" <<'EOF'
/ std/collections/map
/ std/fs
/ std/http
/ std/os
/ std/sync
/ std/time

; What all requests share.
$ hits = sync.from(map.make())
$ hit = (path) {
  ^ hits.use((m) {
    ~ n = 1
    | m.get(path) {
      $ before {
        ~ n = before + 1
      }
      : {
      }
    }
    m.put(path, n)
    ^ n
  })
}

; Waits for the other part, which only comes if both run at once.
$ parts = sync.from(0)
$ part = (n) {
  parts.change((count) {
    ^ count + 1
  })
  * _: 1..3000 {
    ? parts.get() == 2 {
      ^ n
    }
    time.sleep_ms(10)
  }
  ^ 100
}

; Goes on after the answer, as nobody waits for it.
$ note = (path) {
  $ _ = fs.write(path, "noted")
}

$ answer = (req) {
  ? req.path == "/parts" {
    + a = part(1)
    + b = part(2)
    - x = a
    - y = b
    ^ http.text("{x + y}")
  }
  ? req.path == "/note" {
    + note(req.body)
    ^ http.text("soon")
  }
  ? req.path == "/slow" {
    time.sleep_ms(200)
    ^ http.text("slow")
  }
  ? req.path == "/hit" {
    ^ http.text("{hit(req.path)}")
  }
  ? req.path == "/json" {
    ^ http.json({ name: req.query("name"), tag: req.header("x-tag"), body: req.body })
  }
  ? req.path == "/page" {
    ^ http.html("<p>").header("X-A", "b")
  }
  ? req.path == "/broken" {
    ^ http.text("x").header("X-A", "b\nEvil: c").header("X-B", "d")
  }
  ^ http.text("{req.method} {req.path}: version 1").status(404)
}

& {
  http.serve(os.args()[0], (req) {
    ^ answer(req)
  })
}
EOF

cat >"$tmp_dir/client.xo" <<'EOF'
/ std/http
/ std/io
/ std/net
/ std/os
/ std/time

$ show = (r) {
  | r {
    $ reply {
      io.print("{reply.status} {reply.header('content-type')} {reply.body}")
    }
    ! e {
      io.print(e)
    }
  }
}

$ address = os.args()[0]
$ base = "http://{address}"
$ json = http.request("POST", "{base}/json").query("name", "Ann & Bob").header("X-Tag", "t")
show(json.body("text").send())
show(http.get("{base}/page"))
show(http.get("{base}/broken"))
show(http.get("{base}/a/../b%20c?d"))

; Tasks that a request starts have threads, though those of the server wait for requests.
show(http.get("{base}/parts"))
show(http.request("POST", "{base}/note").body(os.args()[1]).send())

; Connections that say nothing take no thread from those that do.
~ quiet = [net.connect(address)]
* _: 1..99 {
  ~ quiet[] = net.connect(address)
}
$ start = time.now_ms()
- {
  * _: 1..32 {
    + http.get("{base}/slow")
  }
}
show(http.get("{base}/slow"))
$ took = time.now_ms() - start
io.print("{quiet.len} quiet, soon {took < 30000}")
EOF

address=$("$BIN" run "$tmp_dir/port.xo")
"$BIN" run --watch "$tmp_dir/server.xo" -- "$address" >"$tmp_dir/out" 2>"$tmp_dir/err" &
pid=$!
cat >"$tmp_dir/ask.xo" <<'EOF'
/ std/http
/ std/io
/ std/os
& {
  $ r = http.get("http://{os.args()[0]}/{os.args()[1]}")
  io.print(r.body)
}
EOF
until_true "$BIN" run "$tmp_dir/ask.xo" -- "$address" up
"$BIN" run "$tmp_dir/client.xo" -- "$address" "$tmp_dir/note" >"$tmp_dir/got" 2>&1
check clients "$(cat "$tmp_dir/got")" '200 some("application/json") {"body":"text","name":"Ann & Bob","tag":"t"}
200 some("text/html; charset=utf-8") <p>
500 none 
404 some("text/plain; charset=utf-8") GET /b c: version 1
200 some("text/plain; charset=utf-8") 3
200 some("text/plain; charset=utf-8") soon
200 some("text/plain; charset=utf-8") slow
100 quiet, soon |'
until_true test -s "$tmp_dir/note"
check note "$(cat "$tmp_dir/note")" noted
check wrong_header "$(grep -c '^http.serve: X-A: a header cannot have line breaks in it$' "$tmp_dir/err")" 1

got=$("$BIN" run "$tmp_dir/server.xo" -- "$address" 2>&1)
check port_taken "$got" "axon runtime: unhandled error: $address: Address already in use (os error 98)"

sed -i 's/version 1/version 2/' "$tmp_dir/server.xo"
is_new() {
    "$BIN" run "$tmp_dir/ask.xo" -- "$address" x | grep 'version 2'
}
until_true is_new
check new_code "$("$BIN" run "$tmp_dir/ask.xo" -- "$address" x)" "GET /x: version 2"

# Many requests at once count in one map.
cat >"$tmp_dir/hits.xo" <<'EOF'
/ std/http
/ std/os

$ url = "http://{os.args()[0]}/hit"
- {
  * _: 1..20 {
    + {
      * _: 1..100 {
        | http.get(url) {
          $ _ {
          }
          ! e {
            ! e
          }
        }
      }
    }
  }
}
EOF
"$BIN" run "$tmp_dir/hits.xo" -- "$address" >"$tmp_dir/got" 2>&1
check hits "$(cat "$tmp_dir/got")$("$BIN" run "$tmp_dir/ask.xo" -- "$address" hit)" 2001

kill -INT "$pid"
is_gone() {
    ! kill -0 "$pid"
}
until_true is_gone
check ends "$(kill -0 "$pid" 2>/dev/null && echo runs)" ""
pid=

# Routes: paths with parts, forms, cookies, and files.
mkdir -p "$tmp_dir/public/docs"
echo "secret" >"$tmp_dir/secret"
echo "start" >"$tmp_dir/public/index.html"
echo "docs" >"$tmp_dir/public/docs/index.html"
echo "a{}" >"$tmp_dir/public/a.css"
ln -s ../secret "$tmp_dir/public/out"
cat >"$tmp_dir/site.xo" <<'EOF'
/ std/html
/ std/http
/ std/os

$ log_in = (req) {
  | req.form("name") {
    $ name {
      ^ http.redirect("/me").cookie("name", name, 720h).drop_cookie("old")
    }
    : {
      ^ http.text("no name").status(400)
    }
  }
}

$ page = "<b>\{\{name}}</b>"

& {
  http.serve(os.args()[0], http.routes((r) {
    r.files("/", os.args()[1])
    r.files("/more/", os.args()[1])
    r.get("/users/:id", (req) {
      ^ http.html(html.escape(req.part('id')))
    })
    r.get("/users/new", (req) {
      ^ http.text("new user")
    })
    r.post("/login", log_in)
    r.delete("/users/:id", (req) {
      ^ http.json({ deleted: req.part('id') })
    })
    r.get("/me", (req) {
      ^ http.html(html.fill(page, { name: req.cookie("name") }))
    })
    r.get("/gone/*", (req) {
      ^ http.text("no {req.part('*')}").status(410)
    })
  }))
}
EOF
cat >"$tmp_dir/visit.xo" <<'EOF'
/ std/http
/ std/io
/ std/os

$ base = "http://{os.args()[0]}"
$ show = (r) {
  | r.send() {
    $ reply {
      $ type = reply.header('content-type')
      io.print("{reply.status} {type} {reply.header('allow')} {reply.body}|")
    }
    ! e {
      io.print(e)
    }
  }
}
$ visit = (method, path) {
  ^ http.request(method, base + path)
}
* path: ["/", "/docs", "/a.css", "/more/a.css", "/out", "/none", "/users/new", "/users/%3Cb%3E", "/users/", "/gone/a/b"] {
  show(visit("GET", path))
}
show(visit("DELETE", "/users/7"))
show(visit("PUT", "/users/7"))
show(visit("HEAD", "/users/new"))
show(visit("GET", "/me").header("Cookie", "a=b; name=A%26B"))
show(visit("POST", "/login").body("name=x"))
$ form = visit("POST", "/login").header("Content-Type", "application/x-www-form-urlencoded")
| form.body("a=b&name=Ann+%26%3B").send() {
  $ reply {
    io.print("{reply.status} {reply.header('location')} {reply.header('set-cookie')}")
  }
  ! e {
    io.print(e)
  }
}
| visit("GET", "/a.css").send() {
  $ reply {
    | reply.header("ETag") {
      $ tag {
        show(visit("GET", "/a.css").header("If-None-Match", tag))
      }
      : {
        io.print("no tag")
      }
    }
  }
  ! e {
    io.print(e)
  }
}
EOF
address=$("$BIN" run "$tmp_dir/port.xo")
"$BIN" run "$tmp_dir/site.xo" -- "$address" "$tmp_dir/public" >"$tmp_dir/out" 2>"$tmp_dir/err" &
pid=$!
until_true "$BIN" run "$tmp_dir/ask.xo" -- "$address" up
"$BIN" run "$tmp_dir/visit.xo" -- "$address" >"$tmp_dir/got" 2>&1
check routes "$(cat "$tmp_dir/got")" '200 some("text/html; charset=utf-8") none start
|
200 some("text/html; charset=utf-8") none docs
|
200 some("text/css; charset=utf-8") none a{}
|
200 some("text/css; charset=utf-8") none a{}
|
404 some("text/plain; charset=utf-8") none not found|
404 some("text/plain; charset=utf-8") none not found|
200 some("text/plain; charset=utf-8") none new user|
200 some("text/html; charset=utf-8") none &lt;b&gt;|
404 some("text/plain; charset=utf-8") none not found|
410 some("text/plain; charset=utf-8") none no a/b|
200 some("application/json") none {"deleted":"7"}|
405 some("text/plain; charset=utf-8") some("GET, DELETE") method not allowed|
200 some("text/plain; charset=utf-8") none |
200 some("text/html; charset=utf-8") none <b>A&amp;B</b>|
400 some("text/plain; charset=utf-8") none no name|
303 some("/me") some("name=Ann%20%26%3B; Path=/; HttpOnly; SameSite=Lax; Max-Age=2592000, old=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0")
304 some("text/css; charset=utf-8") none |'
kill "$pid"
until_true is_gone
pid=
got=$("$BIN" run "$tmp_dir/site.xo" -- "$address" "$tmp_dir/none" 2>&1)
check no_folder "$got" "http.routes: '$tmp_dir/none' is no folder"

if [ "$failures" -ne 0 ]; then
    echo "$failures serve tests failed"
    exit 1
fi
echo "$passed serve tests passed"
