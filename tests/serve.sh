#!/bin/sh
# http.serve in whole programs: many clients at once, new code while it runs, and its end.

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
cat >"$tmp_dir/port.axon" <<'EOF'
/ std/io
/ std/net
& {
  $ server = net.listen("127.0.0.1:0")
  io.print(server.address())
}
EOF

cat >"$tmp_dir/server.axon" <<'EOF'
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
    ^ http.reply(200, "{x + y}")
  }
  ? req.path == "/note" {
    + note(req.body)
    ^ http.reply(200, "soon")
  }
  ? req.path == "/slow" {
    time.sleep_ms(200)
    ^ http.reply(200, "slow")
  }
  ? req.path == "/hit" {
    ^ http.reply(200, "{hit(req.path)}")
  }
  ? req.path == "/json" {
    ^ http.json({ name: req.query("name"), tag: req.header("x-tag"), body: req.body })
  }
  ? req.path == "/page" {
    ^ http.reply(200, "<p>").header("Content-Type", "text/html").header("X-A", "b")
  }
  ? req.path == "/broken" {
    ^ http.reply(200, "x").header("X-A", "b\nEvil: c").header("X-B", "d")
  }
  ^ http.reply(404, "{req.method} {req.path}: version 1")
}

& {
  http.serve(os.args()[0], (req) {
    ^ answer(req)
  })
}
EOF

cat >"$tmp_dir/client.axon" <<'EOF'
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

address=$("$BIN" run "$tmp_dir/port.axon")
"$BIN" run --watch "$tmp_dir/server.axon" -- "$address" >"$tmp_dir/out" 2>"$tmp_dir/err" &
pid=$!
cat >"$tmp_dir/ask.axon" <<'EOF'
/ std/http
/ std/io
/ std/os
& {
  $ r = http.get("http://{os.args()[0]}/{os.args()[1]}")
  io.print(r.body)
}
EOF
until_true "$BIN" run "$tmp_dir/ask.axon" -- "$address" up
"$BIN" run "$tmp_dir/client.axon" -- "$address" "$tmp_dir/note" >"$tmp_dir/got" 2>&1
check clients "$(cat "$tmp_dir/got")" '200 some("application/json") {"body":"text","name":"Ann & Bob","tag":"t"}
200 some("text/html") <p>
500 none 
404 some("text/plain; charset=utf-8") GET /b c: version 1
200 some("text/plain; charset=utf-8") 3
200 some("text/plain; charset=utf-8") soon
200 some("text/plain; charset=utf-8") slow
100 quiet, soon |'
until_true test -s "$tmp_dir/note"
check note "$(cat "$tmp_dir/note")" noted
check wrong_header "$(grep -c '^http.serve: X-A: a header cannot have line breaks in it$' "$tmp_dir/err")" 1

got=$("$BIN" run "$tmp_dir/server.axon" -- "$address" 2>&1)
check port_taken "$got" "axon runtime: unhandled error: $address: Address already in use (os error 98)"

sed -i 's/version 1/version 2/' "$tmp_dir/server.axon"
is_new() {
    "$BIN" run "$tmp_dir/ask.axon" -- "$address" x | grep 'version 2'
}
until_true is_new
check new_code "$("$BIN" run "$tmp_dir/ask.axon" -- "$address" x)" "GET /x: version 2"

# Many requests at once count in one map.
cat >"$tmp_dir/hits.axon" <<'EOF'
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
"$BIN" run "$tmp_dir/hits.axon" -- "$address" >"$tmp_dir/got" 2>&1
check hits "$(cat "$tmp_dir/got")$("$BIN" run "$tmp_dir/ask.axon" -- "$address" hit)" 2001

kill -INT "$pid"
is_gone() {
    ! kill -0 "$pid"
}
until_true is_gone
check ends "$(kill -0 "$pid" 2>/dev/null && echo runs)" ""
pid=

if [ "$failures" -ne 0 ]; then
    echo "$failures serve tests failed"
    exit 1
fi
echo "$passed serve tests passed"
