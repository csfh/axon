#!/bin/sh
# End-to-end test for `axon run --watch` live code swapping and clean SIGTERM exit.

set -u

BIN="${1:-./build/debug/axon}"
failures=0
passed=0

tmp_dir=$(mktemp -d)
tmp_cache=$(mktemp -d)
tmp_out=$(mktemp)
tmp_err=$(mktemp)
trap 'rm -rf "$tmp_dir" "$tmp_cache" "$tmp_out" "$tmp_err"' EXIT

pass() {
    printf '  ok   %s\n' "$1"
    passed=$((passed + 1))
}

fail() {
    printf 'FAIL %s\n' "$1" >&2
    failures=$((failures + 1))
}

prog="$tmp_dir/live.axon"
cat <<'EOF' >"$prog"
/ std/io
/ std/time

$ step = (i) {
  ^ "v1 i={i}"
}

~ i = 0
* {
  io.print(step(i))
  ~ i = i + 1
  time.sleep_ms(30)
}
EOF

AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$prog" >"$tmp_out" 2>"$tmp_err" &
wpid=$!

# Wait for initial v1 output.
waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^v1 i=' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^v1 i=' "$tmp_out"; then
    pass watch_starts_v1
else
    fail "watch_starts_v1: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

# Atomically replace step() with v2 (matching editor save via rename).
cat <<'EOF' >"$tmp_dir/live.axon.new"
/ std/io
/ std/time

$ step = (i) {
  ^ "v2 i={i}"
}

~ i = 0
* {
  io.print(step(i))
  ~ i = i + 1
  time.sleep_ms(30)
}
EOF
mv "$tmp_dir/live.axon.new" "$prog"

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^v2 i=' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^v2 i=' "$tmp_out" && grep -q '\[watch\] gen 1: swapped 1 (step)' "$tmp_err"; then
    pass watch_swaps_step_only
else
    fail "watch_swaps_step_only: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

# Verify loop counter did NOT reset when transitioning from v1 -> v2.
last_v1=$(grep '^v1 i=' "$tmp_out" | tail -n 1 | sed 's/^v1 i=//')
first_v2=$(grep '^v2 i=' "$tmp_out" | head -n 1 | sed 's/^v2 i=//')
if [ -n "$last_v1" ] && [ -n "$first_v2" ] && [ "$first_v2" -gt "$last_v1" ]; then
    pass watch_preserves_counter
else
    fail "watch_preserves_counter: last_v1=${last_v1:-none} first_v2=${first_v2:-none}"
fi

# Introduce a syntax error; process must log failure and keep running v2.
printf '$ step = (i) { ^ }\n' >"$tmp_dir/live.axon.bad"
mv "$tmp_dir/live.axon.bad" "$prog"
waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '\[watch\] reload failed (keeping gen 1):' "$tmp_err" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '\[watch\] reload failed (keeping gen 1):' "$tmp_err" && kill -0 "$wpid" 2>/dev/null; then
    pass watch_survives_invalid_edit
else
    fail "watch_survives_invalid_edit: err=$(cat "$tmp_err")"
fi

# Clean SIGTERM shutdown under ASan+LSan (no leaks, prompt exit).
kill -TERM "$wpid" 2>/dev/null
wait "$wpid"
rc=$?
if [ "$rc" -eq 0 ] && ! grep -q 'LeakSanitizer\|ERROR: AddressSanitizer' "$tmp_err"; then
    pass watch_clean_sigterm_exit
else
    fail "watch_clean_sigterm_exit: rc=$rc err=$(cat "$tmp_err")"
fi

# Verify v22/hs/ cache entries exist and `axon cache stats` / `clear` account for them.
hs_count=$(find "$tmp_cache" -path '*/v24/hs/*' -name '*.o' | wc -l | tr -d ' ')
AXON_CACHE_DIR="$tmp_cache" "$BIN" cache stats >"$tmp_out" 2>"$tmp_err"
stats_ok=0
if [ "$hs_count" -ge 3 ] && grep -q "entries  $hs_count" "$tmp_out"; then
    stats_ok=1
fi
AXON_CACHE_DIR="$tmp_cache" "$BIN" cache clear >"$tmp_out" 2>"$tmp_err"
rem=$(find "$tmp_cache" -name '*.o' | wc -l | tr -d ' ')
if [ "$stats_ok" -eq 1 ] && [ "$rem" -eq 0 ]; then
    pass watch_hs_cache_stats_and_clear
else
    fail "watch_hs_cache_stats_and_clear: hs_count=$hs_count rem=$rem"
fi

# Tight loop without time.sleep_ms() must still exit promptly on SIGTERM (not hang).
busy="$tmp_dir/busy.axon"
cat <<'EOF' >"$busy"
~ x = 0
* {
  ~ x = x + 1
}
EOF
AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$busy" >"$tmp_out" 2>"$tmp_err" &
bpid=$!
waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '\[watch\] gen 0:' "$tmp_err" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
kill -TERM "$bpid" 2>/dev/null
wait "$bpid"
brc=$?
if [ "$brc" -eq 143 ]; then
    pass watch_busy_loop_sigterm_exits
else
    fail "watch_busy_loop_sigterm_exits: rc=$brc err=$(cat "$tmp_err")"
fi

# Hot-swap a function using `&` effect blocks (bound result + unbound propagation)
# under `axon run --watch` with ASan+LSan, verifying both ok/err paths, preserved
# loop counter, selective swap of only the edited function, and leak-free exit.
eff_prog="$tmp_dir/effects_live.axon"
cat <<'EOF' >"$eff_prog"
/ std/io
/ std/time

$ div = (a, b) {
  ? b == 0 {
    ! 'div by zero'
  }
  ^ a / b
}

$ checked_div = (a, b) {
  ~ res = 0
  & {
    $ q = div(a, b)
    ~ res = q + 1
  }
  ^ res
}

$ step = (i) {
  & out = {
    $ v = checked_div(12, i % 2)
    ^ v
  }
  | out {
    $ v {
      ^ "eff-v1 ok={v} i={i}"
    }
    ! e {
      ^ "eff-v1 err={e} i={i}"
    }
  }
}

~ i = 0
* {
  io.print(step(i))
  ~ i = i + 1
  time.sleep_ms(25)
}
EOF

rm -f "$tmp_out" "$tmp_err"
AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$eff_prog" >"$tmp_out" 2>"$tmp_err" &
epid=$!

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^eff-v1 ok=' "$tmp_out" 2>/dev/null &&
       grep -q '^eff-v1 err=div by zero' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^eff-v1 ok=' "$tmp_out" && grep -q '^eff-v1 err=div by zero' "$tmp_out"; then
    pass watch_effects_starts_v1
else
    fail "watch_effects_starts_v1: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

# Atomically replace step() with v2 while leaving div() and checked_div() unchanged.
cat <<'EOF' >"$tmp_dir/effects_live.axon.new"
/ std/io
/ std/time

$ div = (a, b) {
  ? b == 0 {
    ! 'div by zero'
  }
  ^ a / b
}

$ checked_div = (a, b) {
  ~ res = 0
  & {
    $ q = div(a, b)
    ~ res = q + 1
  }
  ^ res
}

$ step = (i) {
  & out = {
    $ v = checked_div(12, i % 2)
    ^ v * 10
  }
  | out {
    $ v {
      ^ "eff-v2 ok={v} i={i}"
    }
    ! e {
      ^ "eff-v2 err={e} i={i}"
    }
  }
}

~ i = 0
* {
  io.print(step(i))
  ~ i = i + 1
  time.sleep_ms(25)
}
EOF
mv "$tmp_dir/effects_live.axon.new" "$eff_prog"

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^eff-v2 ok=' "$tmp_out" 2>/dev/null &&
       grep -q '^eff-v2 err=div by zero' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^eff-v2 ok=130 ' "$tmp_out" &&
   grep -q '^eff-v2 err=div by zero' "$tmp_out" &&
   grep -q '\[watch\] gen 1: swapped 1 (step)' "$tmp_err"; then
    pass watch_effects_swaps_step_only
else
    fail "watch_effects_swaps_step_only: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

last_ev1=$(grep '^eff-v1 ' "$tmp_out" | tail -n 1 | sed 's/.* i=//')
first_ev2=$(grep '^eff-v2 ' "$tmp_out" | head -n 1 | sed 's/.* i=//')
if [ -n "$last_ev1" ] && [ -n "$first_ev2" ] && [ "$first_ev2" -gt "$last_ev1" ]; then
    pass watch_effects_preserves_counter
else
    fail "watch_effects_preserves_counter: last_ev1=${last_ev1:-none} first_ev2=${first_ev2:-none}"
fi

kill -TERM "$epid" 2>/dev/null
wait "$epid"
erc=$?
if [ "$erc" -eq 0 ] && ! grep -q 'LeakSanitizer\|ERROR: AddressSanitizer' "$tmp_err"; then
    pass watch_effects_clean_sigterm_exit
else
    fail "watch_effects_clean_sigterm_exit: rc=$erc err=$(cat "$tmp_err")"
fi

# Hot-swap a function called from a long-running spawned task under `axon run --watch`.
# The spawned worker loops calling step(i); editing step() swaps its dispatch slot
# so later calls from the already-running task execute the new code, and SIGTERM
# stops both the main thread and worker cleanly without hanging or leaking.
task_prog="$tmp_dir/task_live.axon"
cat <<'EOF' >"$task_prog"
/ std/io
/ std/time

$ step = (i) {
  ^ "task-v1 i={i}"
}

+ {
  ~ i = 0
  * {
    io.print(step(i))
    ~ i = i + 1
    time.sleep_ms(25)
  }
}

* {
  time.sleep_ms(25)
}
EOF

rm -f "$tmp_out" "$tmp_err"
AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$task_prog" >"$tmp_out" 2>"$tmp_err" &
tpid=$!

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^task-v1 i=' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^task-v1 i=' "$tmp_out"; then
    pass watch_task_starts_v1
else
    fail "watch_task_starts_v1: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

cat <<'EOF' >"$tmp_dir/task_live.axon.new"
/ std/io
/ std/time

$ step = (i) {
  ^ "task-v2 i={i}"
}

+ {
  ~ i = 0
  * {
    io.print(step(i))
    ~ i = i + 1
    time.sleep_ms(25)
  }
}

* {
  time.sleep_ms(25)
}
EOF
mv "$tmp_dir/task_live.axon.new" "$task_prog"

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^task-v2 i=' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^task-v2 i=' "$tmp_out" && grep -q '\[watch\] gen 1: swapped 1 (step)' "$tmp_err"; then
    pass watch_task_swaps_step_only
else
    fail "watch_task_swaps_step_only: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

last_tv1=$(grep '^task-v1 i=' "$tmp_out" | tail -n 1 | sed 's/^task-v1 i=//')
first_tv2=$(grep '^task-v2 i=' "$tmp_out" | head -n 1 | sed 's/^task-v2 i=//')
if [ -n "$last_tv1" ] && [ -n "$first_tv2" ] && [ "$first_tv2" -gt "$last_tv1" ]; then
    pass watch_task_preserves_counter
else
    fail "watch_task_preserves_counter: last_tv1=${last_tv1:-none} first_tv2=${first_tv2:-none}"
fi

kill -TERM "$tpid" 2>/dev/null
wait "$tpid"
trc=$?
if [ "$trc" -eq 0 ] || [ "$trc" -eq 143 ]; then
    if ! grep -q 'LeakSanitizer\|ERROR: AddressSanitizer' "$tmp_err"; then
        pass watch_task_clean_sigterm_exit
    else
        fail "watch_task_clean_sigterm_exit: sanitizer err=$(cat "$tmp_err")"
    fi
else
    fail "watch_task_clean_sigterm_exit: rc=$trc err=$(cat "$tmp_err")"
fi

# Hot-swap a helper mutating and querying a map(str, i64) parameter under ASan+LSan.
map_prog="$tmp_dir/map_live.axon"
cat <<'EOF' >"$map_prog"
/ std/io
/ std/time
/ std/collections/map

$ step = (m, i) {
  m.put('ticks', i)
  | m.get('ticks') {
    $ v {
      ^ "map-v1 len={m.len()} ticks={v}"
    }
    : {
      ^ 'map-v1 miss'
    }
  }
}

$ run_tick = (i) {
  $ store = map.make()
  store.put('boot', 1)
  ^ step(store, i)
}

~ i = 0
* {
  io.print(run_tick(i))
  ~ i = i + 1
  time.sleep_ms(25)
}
EOF

rm -f "$tmp_out" "$tmp_err"
AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$map_prog" >"$tmp_out" 2>"$tmp_err" &
mpid=$!

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^map-v1 len=2 ticks=' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^map-v1 len=2 ticks=' "$tmp_out"; then
    pass watch_map_starts_v1
else
    fail "watch_map_starts_v1: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

cat <<'EOF' >"$tmp_dir/map_live.axon.new"
/ std/io
/ std/time
/ std/collections/map

$ step = (m, i) {
  m.put('ticks', i)
  m.put('swapped', 1)
  | m.get('ticks') {
    $ v {
      ^ "map-v2 len={m.len()} ticks={v}"
    }
    : {
      ^ 'map-v2 miss'
    }
  }
}

$ run_tick = (i) {
  $ store = map.make()
  store.put('boot', 1)
  ^ step(store, i)
}

~ i = 0
* {
  io.print(run_tick(i))
  ~ i = i + 1
  time.sleep_ms(25)
}
EOF
mv "$tmp_dir/map_live.axon.new" "$map_prog"

waited=0
while [ "$waited" -lt 100 ]; do
    if grep -q '^map-v2 len=3 ticks=' "$tmp_out" 2>/dev/null; then
        break
    fi
    sleep 0.05
    waited=$((waited + 1))
done
if grep -q '^map-v2 len=3 ticks=' "$tmp_out" &&
   grep -q '\[watch\] gen 1: swapped 1 (step)' "$tmp_err"; then
    pass watch_map_swaps_and_preserves_state
else
    fail "watch_map_swaps_and_preserves_state: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

kill -TERM "$mpid" 2>/dev/null
wait "$mpid"
mrc=$?
if [ "$mrc" -eq 0 ] && ! grep -q 'LeakSanitizer\|ERROR: AddressSanitizer' "$tmp_err"; then
    pass watch_map_clean_sigterm_exit
else
    fail "watch_map_clean_sigterm_exit: rc=$mrc err=$(cat "$tmp_err")"
fi

# One function for several function arguments: each version goes on with its own code.
fn_prog="$tmp_dir/fn_live.axon"
write_fn_prog() {
    cat <<EOF >"$fn_prog.new"
/ std/io
/ std/time

\$ apply = (f, x) {
  ^ f(x) + $1
}
\$ inc = (x) {
  ^ x + 1
}
\$ dbl = (x) {
  ^ x * 2
}
\$ n = 5
~ i = 0
* {
  \$ k = i
  \$ a = apply(inc, 10)
  \$ b = apply(dbl, 10)
  \$ c = apply((x) {
    ^ x * n + k - k
  }, 10)
  io.print("fn {a} {b} {c}")
  ~ i = i + 1
  time.sleep_ms(25)
}
EOF
    mv "$fn_prog.new" "$fn_prog"
}
write_fn_prog 0
AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$fn_prog" >"$tmp_out" 2>"$tmp_err" &
fpid=$!
waited=0
while [ "$waited" -lt 100 ] && ! grep -q '^fn ' "$tmp_out" 2>/dev/null; do
    sleep 0.05
    waited=$((waited + 1))
done
write_fn_prog 1000
waited=0
while [ "$waited" -lt 100 ] && ! grep -q '^fn 1011 1020 1050$' "$tmp_out" 2>/dev/null; do
    sleep 0.05
    waited=$((waited + 1))
done
kill -TERM "$fpid" 2>/dev/null
wait "$fpid"
# A swap can come in the middle of a line's three calls.
if grep -q '^fn 11 20 50$' "$tmp_out" && grep -q '^fn 1011 1020 1050$' "$tmp_out" &&
    ! grep -v '^fn 1*0*11 \(10\)*20 \(10\)*50$' "$tmp_out"; then
    pass watch_versions_keep_their_code
else
    fail "watch_versions_keep_their_code: out=$(sort -u "$tmp_out") err=$(cat "$tmp_err")"
fi

# ---- An edit after which a task changes a list from outside ----

change_prog="$tmp_dir/change_live.axon"
write_change_prog() {
    cat <<EOF >"$change_prog.new"
/ std/io
/ std/time

\$ look = (xs) {
  $1
}
\$ xs = [1, 2]
* {
  + task = look(xs)
  - n = task
  io.print("change {n}")
  time.sleep_ms(20)
}
EOF
    mv "$change_prog.new" "$change_prog"
}
write_change_prog '^ xs.len'
AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$change_prog" >"$tmp_out" 2>"$tmp_err" &
cpid=$!
waited=0
while [ "$waited" -lt 100 ] && ! grep -q '^change 2$' "$tmp_out" 2>/dev/null; do
    sleep 0.05
    waited=$((waited + 1))
done
write_change_prog '~ xs[] = 3
  ^ xs.len'
waited=0
while [ "$waited" -lt 100 ] && ! grep -q "change_live.axon:5:3: a task cannot change 'xs'" "$tmp_err"; do
    sleep 0.05
    waited=$((waited + 1))
done
kill -TERM "$cpid" 2>/dev/null
wait "$cpid"
if grep -q "change_live.axon:5:3: a task cannot change 'xs'" "$tmp_err" &&
    ! grep -qv '^change 2$' "$tmp_out"; then
    pass watch_refuses_task_changes
else
    fail "watch_refuses_task_changes: out=$(sort -u "$tmp_out") err=$(cat "$tmp_err")"
fi

# ---- An end in the middle of a turn with a sync value, while a task waits for one ----

cat <<'EOF' >"$tmp_dir/turn.axon"
/ std/io
/ std/sync
/ std/time

$ s = sync.from(1)
$ wait = () {
  time.sleep_ms(100)
  io.print("waits")
  ^ s.get()
}
+ t = wait()
s.use((n) {
  io.print("turn {n}")
  time.sleep_ms(60000)
})
- n = t
io.print("{n}")
EOF
# Nothing releases what the program has when it is left in the middle, so no leak check here.
ASAN_OPTIONS=detect_leaks=0 \
    AXON_CACHE_DIR="$tmp_cache" "$BIN" run --watch "$tmp_dir/turn.axon" >"$tmp_out" 2>"$tmp_err" &
tpid=$!
waited=0
while [ "$waited" -lt 100 ] && ! grep -q '^waits$' "$tmp_out" 2>/dev/null; do
    sleep 0.05
    waited=$((waited + 1))
done
kill -TERM "$tpid" 2>/dev/null
waited=0
while [ "$waited" -lt 100 ] && kill -0 "$tpid" 2>/dev/null; do
    sleep 0.05
    waited=$((waited + 1))
done
if [ "$waited" -lt 100 ] && grep -q '^turn 1$' "$tmp_out" && wait "$tpid" &&
    ! grep -q 'Sanitizer' "$tmp_err"; then
    pass watch_ends_in_a_turn
else
    kill -KILL "$tpid" 2>/dev/null
    fail "watch_ends_in_a_turn: out=$(cat "$tmp_out") err=$(cat "$tmp_err")"
fi

if [ "$failures" -ne 0 ]; then
    printf '%d watch test(s) failed\n' "$failures" >&2
    exit 1
fi
printf '%d watch tests passed\n' "$passed"
