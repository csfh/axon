/*
 * ir/bounds.h - Sound bounds-check elimination and loop versioning on Axon IR.
 *
 * Runs inside `ir_infer_regions()` after `ir_insert_rc()` and
 * `ir_presize_lists()`, and before `ir_verify()`. The first three passes here mark
 * provably in-bounds `IR_LIST_GET` and `IR_LIST_SET` operations with
 * `IR_F_UNCHECKED` so `llvmgen` skips the length load, unsigned compare, and
 * `llvm.trap` branch while preserving exact trap and side-effect semantics:
 *
 *   1. `for-in` list reads (`* x: xs { ... }`):
 *      `for.cond` proves `0 <= idx < xs.len` before entering `for.body`, and
 *      Axon lists never shrink. The first matching `list.get` in `for.body`
 *      before any call or slot modification is marked `IR_F_UNCHECKED`.
 *
 *   2. Range `for-in` loop versioning (`* i: lo..hi { ... xs[i] ... }`):
 *      Hoists `(ui64)cur < xs.len && (ui64)end < xs.len` (sign-extending
 *      narrow signed types to `i64` first, so negative bounds fail the
 *      unsigned compare) for each list that the loop leaves as it is, be it a
 *      slot, a field or a row (`a[k][i]`), and likewise for indexes at a fixed
 *      distance from `i` (`xs[i - 1]`, `xs[y * w + i]`, `xs[n - i]`), or the
 *      remainder of one (`xs[(i + k) % n]`, `xs[y * w + i % n]`). When
 *      every guard holds, execution takes a cloned fast loop (`ver.*`) whose
 *      matched `list.get`/`list.set` instructions carry `IR_F_UNCHECKED`;
 *      otherwise execution falls into the original checked loop so earlier
 *      side effects and out-of-bounds traps behave identically. The loops
 *      inside a cloned loop are versioned in turn.
 *
 *   3. `i64` counter `while` loop versioning (`* m <= lim { ... xs[m] ... ~ m = m + step }`):
 *      Hoists `m >= 0 && step > 0 && lim <= INT64_MAX - step && (ui64)lim < xs.len`
 *      for each invariant list slot indexed by `m` before the loop increment.
 *      When every guard holds, execution takes a cloned fast loop (`ver.*`)
 *      with matched `list.get`/`list.set` marked `IR_F_UNCHECKED`; otherwise
 *      it falls into the original checked loop.
 *
 *   4. Appends in loops that `ir_presize_lists()` reserved room for
 *      (`* i: lo..hi { ~ out[] = ... }`), which runs before pass 2: marks each
 *      `list.push` with `IR_F_UNCHECKED` in a copy of the loop that is only entered
 *      if the lists appended to, and the one the loop goes over, are different ones.
 */

#ifndef AXON_IR_BOUNDS_H
#define AXON_IR_BOUNDS_H

#include "ir/ir.h"

/*
 * Eliminates redundant list bounds checks and versions eligible range and
 * counter loops. Returns false on arena OOM (setting `mod->oom = true`).
 */
[[nodiscard]] bool ir_elim_bounds_checks(ir_module_t *mod);

/*
 * Turns `while` loops that count by one (`* i < n { ... ~ i = i + 1 }`) into range loops,
 * for `ir_presize_lists()` and the passes above. Runs before both. Returns false on arena
 * OOM (setting `mod->oom = true`).
 */
[[nodiscard]] bool ir_make_range_loops(ir_module_t *mod);

#endif
