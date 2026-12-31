/*
 * types/check/internal.h - Private state and helpers shared by checker modules.
 */

#ifndef AXON_TYPES_CHECK_INTERNAL_H
#define AXON_TYPES_CHECK_INTERNAL_H

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "base/map.h"
#include "types/check.h"
#include "types/types.h"

/* One function/closure instance contributing to a pending callable group. */
typedef struct fn_group_member_t {
    node_id_t fn_node;
    const type_id_t *cap_types;
    uint32_t ncaps;
    instance_id_t resolved_inst;
} fn_group_member_t;

typedef array_t(node_id_t) node_id_array_t;

/*
 * Where functions become kept ones: the part `part` (from left to right) of the
 * value of `node` in `ast`, the file's tree or that of a piece of a string, as
 * the instance `inst` has it.
 */
typedef struct fn_site_t {
    instance_id_t inst;
    const ast_t *ast;
    node_id_t node;
    uint32_t part;
} fn_site_t;

/*
 * Checker-internal group of `TYPE_KIND_FN` values that must unify into a
 * single concrete `TYPE_KIND_CLOSURE` (e.g., list elements, `if`/`match`
 * branches, `~ f` reassignments, shape fields, or escaped capturing closures).
 */
typedef struct fn_group_t {
    type_id_t self_type;
    uint32_t nparams;
    bool has_args;
    bool has_error;
    bool arity_mismatch;
    /* Members whose return type is not known do not count: they wait for this group. */
    bool settle;
    /* It is called with several types of arguments, or never; see fn_uses_t. */
    bool no_type;
    type_id_t *args;
    type_id_t resolved_closure;
    uint32_t merged_into;
    fn_site_t site;
    /* The node for messages about it, in the file's tree. */
    node_id_t at;
    array_t(fn_group_member_t) members;
} fn_group_t;

typedef array_t(fn_group_t) fn_group_array_t;

/* A fn_site_t in all instances, as any check of the file has it: `at` is `fn_group_t.at`. */
typedef struct fn_place_t {
    node_id_t at;
    node_id_t node;
    uint32_t part;
} fn_place_t;

typedef array_t(fn_place_t) fn_place_array_t;

/*
 * The function `type` stays what it is at `place`, as the instance `inst` has
 * it. `holder` when it is put into something that others put functions in, too:
 * the declaration of a field, or map_group_t.call_at.
 */
typedef struct direct_fn_t {
    fn_place_t place;
    instance_id_t inst;
    node_id_t holder;
    type_id_t type;
} direct_fn_t;

typedef array_t(direct_fn_t) direct_fn_array_t;

/* The type of the variable `symbol` in the check `from`, which has its own ids of types. */
typedef struct known_var_t {
    symbol_id_t symbol;
    type_id_t type;
    const check_t *from;
    /* The numbers of parameters of its groups of kept functions. */
    const uint32_t *nparams;
} known_var_t;

/*
 * Where functions cannot be kept ones like all others: a kept one has one
 * type, with one type for each argument.
 */
typedef struct fn_uses_t {
    /*
     * What is kept there is called with several types of arguments, or never.
     * It stays what it is.
     */
    fn_place_array_t direct;

    /* Different functions are kept there, so they cannot stay what they are. */
    fn_place_array_t mixed;

    /* Several functions are passed to a kept one: they are kept ones, too. */
    node_id_array_t takes_kept;

    /* What functions gave variables from outside of them; see learn.c. */
    array_t(known_var_t) vars;
} fn_uses_t;

/* Per `closure_id` tracking of coerced instances and their unjoined spawned errors. */
typedef struct closure_spawn_info_t {
    instance_id_array_t members;
    type_id_array_t err_types;
    bool saw_unknown;
    instance_id_array_t callers;
} closure_spawn_info_t;

typedef array_t(closure_spawn_info_t) closure_spawn_array_t;

/* Temporary identifier narrowing inside a `% ShapeName { ... }` match arm. */
typedef struct narrow_entry_t {
    symbol_id_t sym;
    type_id_t type;
} narrow_entry_t;

typedef array_t(narrow_entry_t) narrow_array_t;

/* One recorded success or failure exit of an active bound `&` effect block. */
typedef struct effect_exit_t {
    type_id_t type;
    node_id_t expr;
} effect_exit_t;

typedef array_t(effect_exit_t) effect_exit_array_t;

/* One spawned task tracked in an active join block or function/task frame. */
typedef struct spawned_handle_t {
    symbol_id_t sym; /* SYMBOL_NONE for unbound spawns or transitive callee spawns */
    type_id_t err_ty;
    uint32_t branch_depth;
    size_t effect_depth;
    bool maybe_bypassed;
    bool joined;
} spawned_handle_t;

typedef array_t(spawned_handle_t) spawned_handle_array_t;

/* Active `&` effect block or `- { ... }` join block state during statement checking. */
typedef struct effect_ctx_t {
    node_id_t node;
    bool bound;
    bool is_join;
    effect_exit_array_t ok_exits;
    effect_exit_array_t err_exits;
    spawned_handle_array_t spawned;
    bool saw_none;
    bool saw_spawn_unknown;
    bool saw_unknown;
    bool saw_error;
} effect_ctx_t;

typedef array_t(effect_ctx_t) effect_array_t;
typedef array_t(symbol_id_t) symbol_id_array_t;

typedef struct checker_t {
    /* The result being built. */
    check_t *c;

    /*
     * Diagnostics that belong to no single check of one instance: an
     * uninferable return type, and the depth and specialization limits.
     * They survive re-checks.
     */
    diag_array_t persist;

    /*
     * Per entry of `persist`: the instance it is about, whose call chain
     * its notes show, or INSTANCE_NONE.
     */
    instance_id_array_t persist_from;

    /* The instance whose body is being checked. */
    fn_instance_t *inst;

    /* `<main>`. */
    fn_instance_t *main;

    /* Scratch bytes for an instance key. */
    array_t(uint32_t) key;
    /*
     * The argument types of the calls being checked, innermost last: each
     * check_call() takes its slice on top and gives it back as it returns,
     * so this holds the deepest nest of calls, not every call of every
     * check; new_instance() copies what an instance keeps.
     */
    array_t(uint32_t) arg_types;

    /*
     * Per symbol: the type of a `#` constant once constant_type() computed
     * it, TYPE_UNKNOWN while it does, else TYPE_NONE. Allocated on first use.
     */
    type_id_t *const_types;

    /*
     * The instance constant_type() checks constant values in: it covers
     * every node, and its diagnostics are dropped. Not in check_t.instances.
     */
    fn_instance_t *scratch;

    /*
     * Per shape, per field_index: true when a literal or assignment passed an
     * untagged integer literal while the field's type was still TYPE_UNKNOWN.
     */
    bool **field_saw_literal;

    /* Set whenever a shape field type changes from TYPE_UNKNOWN during a pass. */
    bool field_progress;

    /* Pending callable unification groups (resolved to TYPE_KIND_CLOSURE before return). */
    fn_group_array_t fn_groups;

    /* What an earlier check of the whole file found out; added to for the next one. */
    fn_uses_t *uses;

    /* Functions are checked before what they capture has a type; see learn.c. */
    bool learning;

    /* The functions that are not kept ones because of `uses->direct`. */
    direct_fn_array_t directs;

    /* The types of kept functions that would need other types of arguments, too. */
    type_id_array_t other_args;

    /* Pending map specialization groups (resolved to TYPE_KIND_MAP before return). */
    struct map_group_t *map_groups_items;
    size_t map_groups_len;
    size_t map_groups_cap;

    /* Per-`closure_id` spawned-error summary for indirect calls through erased closures. */
    closure_spawn_array_t closure_spawns;

    /* Set once nothing else is left to find out: see ck_settle_closures(). */
    bool spawns_settled;

    /* Per-symbol callable/union type hint (for `~` promotion across re-checks). */
    /* Structural canonicalization map for anonymous `{ k: v }` objects -> shape_id_t. */
    map_t anon_shapes;

    /* Versions of open shapes: the declaration's id and the open types -> shape_id_t. */
    map_t shape_versions;

    /* The closure types that C calls: see ck_specialize_kept(). */
    array_t(type_id_t) for_c;

    /* Shapes whose invariants ck_specialize_invariants() has specialized. */
    size_t invariants_done;

    /* The types that the enclosing `%` match arms matched, innermost last. */
    type_id_array_t arm_shapes;

    /* Allocated capacity of `c->shape_field_types`, `field_saw_literal`, and `shape_names`. */
    size_t shape_cap;

    /* Per-symbol widened type hints now live per-instance on `fn_instance_t.slot_hints`. */

    /* Active `% Shape` match-arm subject narrowings (innermost last). */
    narrow_array_t narrow_stack;

    /* Active `&` effect blocks and `- { ... }` join blocks for the current function. */
    effect_array_t effects;
    size_t effect_base;

    /* For task bodies: accumulated ok and err exits during check_pass(). */
    effect_exit_array_t task_ok_exits;
    effect_exit_array_t task_err_exits;

    /* Unjoined tasks spawned in the current function outside any active join block. */
    spawned_handle_array_t fn_spawned;
    bool fn_spawn_unknown;

    /* Handle symbols joined on the current straight-line path (for static double-join). */
    symbol_id_array_t joined_syms;

    /* Nesting depth of conditional/match/loop branches in the current function. */
    uint32_t branch_depth;

    /* `effects.len` when entering the innermost enclosing loop (for `<` / `>` bypass checks). */
    size_t loop_effect_depth;

    /* True while type-checking the call expression of `+ f(...)` (callee spawns belong to the task). */
    bool in_spawn_call;

    /*
     * In a `^` or `!` clause, the type of `.` there, which is the returned
     * value rather than a receiver; TYPE_NONE everywhere else.
     */
    type_id_t result_type;

    /* Current recursion depth. */
    uint32_t depth;

    /* True once the depth limit was reported. */
    bool depth_reported;

    /* True once CHECK_MAX_INSTANCES was reported. */
    bool limit_reported;

    /* Saved main-AST pointers while type-checking an interpolation hole. */
    const ast_t *main_ast;
    symbol_id_t *main_symbol_of;
    shape_id_t *main_shape_of;
    uint32_t *main_member_of;
    uint32_t *main_scope_of;
    interp_info_t **main_interp_of;
    uint32_t *main_flags;
    bool in_hole;
    /* The string node of `main_ast` that the hole is in, when `in_hole`. */
    node_id_t hole_at;
} checker_t;

/* Marks the result unusable after an allocation failure. */

void ck_set_oom(checker_t *k);

/* Reports into the current instance's diagnostics. */
#define REPORT(k, id, ...)                                                             \
    do {                                                                               \
        (k)->c->has_errors = true;                                                     \
        if (!types_report((k)->c->arena, &(k)->inst->diags, (k)->c->ast, (id),         \
                          __VA_ARGS__)) {                                              \
            ck_set_oom(k);                                                                \
        }                                                                              \
    } while (0)

/*
 * Reports at `node` into the diagnostics that survive re-checks, about
 * instance `from` (NULL for none), whose call chain the notes show. For a node
 * of a string's piece that is the string.
 */
#define REPORT_PERSIST(k, from, node, ...)                                             \
    do {                                                                               \
        const fn_instance_t *from_ = (from);                                           \
        instance_id_t from_id_ = from_ == nullptr ? INSTANCE_NONE : from_->id;         \
        (k)->c->has_errors = true;                                                     \
        if (!types_report((k)->c->arena, &(k)->persist,                                \
                          (k)->in_hole ? (k)->main_ast : (k)->c->ast,                  \
                          (k)->in_hole ? (k)->hole_at : (node), __VA_ARGS__) ||        \
            !array_push((k)->c->arena, &(k)->persist_from, from_id_)) {                \
            ck_set_oom(k);                                                                \
        }                                                                              \
    } while (0)


const char *ck_tname(const checker_t *k, type_id_t type, char buf[32]);
const fn_info_t *ck_inst_info(const checker_t *k, const fn_instance_t *inst);
bool ck_is_main(const fn_instance_t *inst);
uint32_t *ck_alloc_u32(arena_t *arena, size_t count);
void ck_fill_u32(uint32_t *items, size_t count, uint32_t value);
void ck_saw_unknown(checker_t *k);
void ck_set_type(checker_t *k, node_id_t node, type_id_t type);
bool ck_enter(checker_t *k, node_id_t id);
void ck_leave(checker_t *k);
const char *ck_fn_label(checker_t *k, const fn_instance_t *inst);
type_id_t ck_check_expr(checker_t *k, node_id_t id);
type_id_t ck_check_expr_hint(checker_t *k, node_id_t id, type_id_t hint);
bool ck_ensure_scratch(checker_t *k);
type_id_t ck_constant_type(checker_t *k, symbol_id_t symbol);
node_id_t ck_non_constant(const checker_t *k, node_id_t id);
void ck_check_constant(checker_t *k, node_id_t item);
type_id_t ck_symbol_type(checker_t *k, symbol_id_t symbol);
/* The type of the values that can be assigned to `symbol`, also where a match says what it is. */
type_id_t ck_target_type(checker_t *k, symbol_id_t symbol);
void ck_check_stmts(checker_t *k, node_id_t block);
/* The instance of the function with the type `fn_type` for `args`; see specialize.c. */
fn_instance_t *ck_specialize(checker_t *k, node_id_t at, type_id_t fn_type, const type_id_t *args,
                             uint32_t nargs);
/* The instance of the function `fn_type` that is kept as a `closure`. */
fn_instance_t *ck_specialize_kept(checker_t *k, node_id_t at, type_id_t fn_type,
                                  type_id_t closure);
fn_instance_t *ck_specialize_caps(checker_t *k, node_id_t at, node_id_t fn,
                                  const type_id_t *args, uint32_t nargs,
                                  const type_id_t *cap_types, uint32_t ncaps);
bool ck_is_callable_type(const type_table_t *types, type_id_t ty);
type_id_t ck_collect_cap_types(checker_t *k, node_id_t fn_node,
                               const type_id_t **out_caps, uint32_t *out_ncaps);
/* The type of the function `fn_node` as `k->inst` sees it, or TYPE_UNKNOWN or TYPE_ERROR. */
type_id_t ck_fn_type(checker_t *k, node_id_t fn_node);
bool ck_fn_has_captures(const checker_t *k, node_id_t fn_node);
bool ck_type_has_pending(const type_table_t *types, type_id_t ty);
type_id_t ck_unwrap_pending(checker_t *k, type_id_t ty);
type_id_t ck_unify_callable(checker_t *k, node_id_t at, type_id_t a, type_id_t b);
/* For the next check: a kept function of the type `closure` takes a `want`, but gets a `type`. */
void ck_note_other_arg(checker_t *k, type_id_t closure, type_id_t want, type_id_t type);
/* The type for argument `index` of the kept functions `callee`: what they had, or TYPE_NONE. */
type_id_t ck_pending_arg(const checker_t *k, type_id_t callee, uint32_t index);
/* Whether the functions that are passed to the kept functions `callee` are kept ones, too. */
bool ck_takes_kept(const checker_t *k, type_id_t callee);
/*
 * The type that the call `id` of a value of the type `callee` gives. Messages
 * call it `name`. The types of the arguments are in k->arg_types from `base`
 * on, for a method after that of the receiver.
 */
type_id_t ck_call_value(checker_t *k, node_id_t id, str_t name, type_id_t callee, size_t base,
                        type_id_t hint);
/* Whether `type` says which function a value is, or one in the value, when it is a tuple. */
bool ck_has_known_fn(const type_table_t *types, type_id_t type);
/*
 * The type of `expr`, which is `type`, with kept functions in place of those
 * that it names, so that other functions can take their place: the ones in
 * `want`, if that is a type with such. The value is converted where `expr` is
 * evaluated. The type has pending parts while it is not known what is called.
 */
type_id_t ck_keep_fns(checker_t *k, node_id_t expr, type_id_t type, type_id_t want);
/* The type of kept functions with `nparams` parameters that come later; the `part`th at `node`. */
type_id_t ck_open_kept_type(checker_t *k, node_id_t node, uint32_t part, uint32_t nparams);
/* The same for the type of a value that is not at hand at `at`: nothing is converted. */
type_id_t ck_kept_type(checker_t *k, node_id_t at, type_id_t type, type_id_t want);
/* ck_keep_fns() for a value that is put into `holder`; see direct_fn_t. */
type_id_t ck_keep_fns_in(checker_t *k, node_id_t holder, node_id_t expr, type_id_t type,
                         type_id_t want);
/*
 * Whether a value of `type`, for the `holder` of a value of the type `held`,
 * takes the place of a function that stayed what it is: an error, and not so in
 * the next check. What is there already, in any instance, was not converted.
 */
bool ck_replaces_fn(checker_t *k, node_id_t at, node_id_t holder, type_id_t held, type_id_t type);
/*
 * Checks `arg` of a call. In a recursion, a function that captured an earlier
 * version of itself, as when each turn wraps the one that it was given, is
 * passed as a closure: else each turn would have a type of its own.
 */
type_id_t ck_check_arg(checker_t *k, node_id_t arg);

type_id_t ck_call_pending_group(checker_t *k, node_id_t at, type_id_t callee,
                                const type_id_t *args, uint32_t nargs);
void ck_register_closure_member(checker_t *k, type_id_t closure_ty, instance_id_t member_id);
void ck_sync_closure_spawns(checker_t *k);
void ck_propagate_closure_spawns(checker_t *k, type_id_t closure_ty);
void ck_closure_spawn_status(checker_t *k, type_id_t closure_ty, bool *out_err, bool *out_unk);
/*
 * For when no check finds out more. A function can wait for itself, as when a
 * closure in a list calls another from the same list: what it starts and
 * returns is then what is known without it. True if that settled something.
 */
bool ck_settle_closures(checker_t *k);
void ck_finalize_fn_groups(checker_t *k);
bool ck_is_map_like(const type_table_t *types, type_id_t ty);
bool ck_is_valid_map_key(const type_table_t *types, type_id_t ty, uint32_t depth);
type_id_t ck_map_make_pending(checker_t *k, node_id_t call_at, type_id_t hint);
bool ck_map_query_kv(const checker_t *k, type_id_t mty, type_id_t *out_k, type_id_t *out_v);
type_id_t ck_map_constrain_put(checker_t *k, node_id_t call_at, node_id_t key_node,
                               node_id_t val_node, type_id_t mty, type_id_t kty, type_id_t vty);
bool ck_map_constrain_lookup_key(checker_t *k, node_id_t key_node, type_id_t mty, type_id_t *io_kty);
void ck_map_mark_needed(checker_t *k, type_id_t mty, node_id_t at, bool need_k, bool need_v);
type_id_t ck_unify_map_types(checker_t *k, node_id_t at, type_id_t a, type_id_t b);
bool ck_is_sync_value(const type_table_t *types, type_id_t ty);
bool ck_is_printable_type(const type_table_t *types, type_id_t ty);
bool ck_sum_supports_eq(const checker_t *k, type_id_t ty);
type_id_t ck_unify_shape_types(checker_t *k, node_id_t at, type_id_t a, type_id_t b);
bool ck_is_empty_list(const checker_t *k, node_id_t id);
type_id_t ck_check_literal_as(checker_t *k, node_id_t id, type_id_t type);
node_id_t ck_int_literal(const checker_t *k, node_id_t id);
/* The same for any untagged number, such as `1.5` too, or a constant of a C header. */
node_id_t ck_number_literal(const checker_t *k, node_id_t id);
/* Whether `id` is a number that takes the type `type` when that is what stands next to it. */
bool ck_adopts(const checker_t *k, node_id_t id, type_id_t type);
type_id_t ck_literal_pending(checker_t *k, node_id_t id);
type_id_t ck_check_assigned(checker_t *k, node_id_t value, type_id_t target);
type_id_t ck_check_effect_rhs(checker_t *k, node_id_t expr_id, type_id_t hint);
/*
 * Checks an expression that is a statement. An error that it can give would be lost without
 * a word. `none` may be ignored, as with `m.remove(k)`.
 */
void ck_check_expr_stmt(checker_t *k, node_id_t expr_id);
type_id_t ck_check_effect_assigned(checker_t *k, node_id_t value, type_id_t target);
/*
 * Checks `value`, appended to `symbol`, when that holds a list that starts as `~ xs = []` and has
 * no type yet: what is appended first gives it one. That is a hint for the next check, as other
 * parts of the function may have used the list before. False when the list has a type, and
 * nothing was checked then; `*first` says whether this is the append that decides.
 */
bool ck_append_type(checker_t *k, symbol_id_t symbol, node_id_t value, bool *first);
/*
 * Gives the list of `symbol` elements of the type `type` instead, which the value of its first
 * append turned out to have since an earlier check. False when that is not possible.
 */
bool ck_append_retype(checker_t *k, symbol_id_t symbol, type_id_t type);
/*
 * For when no check finds out more. The first append can wait for the list itself, as in
 * `~ xs[] = xs.len`: another one decides then, and without one it is an error. True if that
 * settled something.
 */
bool ck_settle_empty_lists(checker_t *k);
void ck_record_spawned_task(checker_t *k, symbol_id_t sym, type_id_t err_ty);
void ck_propagate_callee_spawns(checker_t *k, const fn_instance_t *callee);
void ck_clear_joined_sym(checker_t *k, symbol_id_t sym);
void ck_set_join_owned_err(checker_t *k, node_id_t node, type_id_t err_ty);
void ck_task_add_exit(checker_t *k, node_id_t at_id, node_id_t expr_id, type_id_t ty, bool is_err);
type_id_t ck_join_exit_types(checker_t *k, const effect_exit_array_t *list, bool *saw_pending);
void ck_check_assign_types(checker_t *k, node_id_t at, symbol_id_t symbol, type_id_t target,
                           type_id_t value);
void ck_check_block(checker_t *k, node_id_t id);

/* learn.c */
/* Notes for the next check that `symbol`, bound with `~`, has the type `type`. */
void ck_learn(checker_t *k, symbol_id_t symbol, type_id_t type);
/* What an earlier check noted for `symbol`, or TYPE_NONE. */
type_id_t ck_learned_type(checker_t *k, symbol_id_t symbol);
/* What the capture `symbol` of the function being checked is about. */
symbol_id_t ck_captured_symbol(const checker_t *k, symbol_id_t symbol);
/*
 * For when no check finds out more: whether functions append to a list from outside of them that
 * has no type. They are then checked without it.
 */
bool ck_start_learning(checker_t *k);
/* Reports the lists for which that was done, for when there is nothing else to report. */
void ck_report_unlearned(checker_t *k);

/* check_shapes.c */
type_id_t ck_check_field_value(checker_t *k, shape_id_t sid, const shape_member_t *mem,
                               node_id_t val_id, bool is_default);
type_id_t ck_check_named_struct(checker_t *k, node_id_t id, const ast_node_t *node,
                                type_id_t hint);
/* The type of field `field` of shape `sid`; a version reads its other fields' from the declaration. */
type_id_t ck_field_type(const checker_t *k, shape_id_t sid, uint32_t field);
/* The version of open shape `decl` whose open fields have the types in `open_types`, by field. */
type_id_t ck_shape_version(checker_t *k, shape_id_t decl, const type_id_t *open_types);
/* A field of a shape without a name. */
typedef struct anon_field_t {
    str_t name;
    type_id_t ty;
} anon_field_t;
/* The type of a shape without a name with these fields, which it puts in order. */
type_id_t ck_unnamed_shape(checker_t *k, anon_field_t *fields, uint32_t nfields);
/* The open shape that `sid` is a version of, or `sid` itself. */
shape_id_t ck_decl_shape(const checker_t *k, shape_id_t sid);
/* The type of `.` at node `id` when it is a receiver, or TYPE_ERROR outside a method. */
type_id_t ck_receiver_type(checker_t *k, node_id_t id);
type_id_t ck_check_object(checker_t *k, node_id_t id, const ast_node_t *node, type_id_t hint);
type_id_t ck_check_field_or_receiver(checker_t *k, node_id_t id, const ast_node_t *node);
type_id_t ck_check_method_call_at(checker_t *k, node_id_t id, const ast_node_t *node,
                                  size_t base);
void ck_check_field_assign(checker_t *k, const ast_node_t *node);
void ck_check_shape_methods(checker_t *k, node_id_t stmt_id);

/* check_interp.c */
type_id_t ck_check_interp_string(checker_t *k, node_id_t id);

/* stdlist.c */
bool ck_check_std_call(checker_t *k, node_id_t at, node_id_t fn, const type_id_t *args,
                       uint32_t nargs);

/* check_contracts.c */
bool ck_is_invariant(const checker_t *k, node_id_t fn);
void ck_check_shape_invariant(checker_t *k, node_id_t clause);
void ck_check_preconditions(checker_t *k);
void ck_check_postconditions(checker_t *k);
void ck_check_loop_invariants(checker_t *k, node_id_t loop);
void ck_specialize_invariants(checker_t *k);
void ck_check_purity(checker_t *k);
type_id_t ck_result_value(checker_t *k, node_id_t id);


constexpr uint32_t CHECK_MAX_DEPTH = 6000;
constexpr uint32_t CHECK_MAX_INSTANCES = 10000;

typedef enum : uint8_t {
    OPS_ARITH,
    OPS_INT,
    OPS_ORDER,
    OPS_EQUALITY,
    OPS_LOGIC,
} op_class_t;

op_class_t ck_binary_class(token_kind_t op);

/* check/c.c */

/*
 * What decides the type of a number next to another one. Each takes the type of those before it:
 * a value, which has a type, a constant of a C header with a decimal point, a literal with one
 * (`1.5`), an integer constant of a C header, and an integer literal. Only integers take the type
 * of an integer.
 */
typedef enum : uint8_t {
    RANK_VALUE,
    RANK_C_FLOAT,
    RANK_DECIMAL,
    RANK_C_CONST,
    RANK_LITERAL,
} literal_rank_t;

literal_rank_t ck_literal_rank(const checker_t *k, node_id_t id);
/* The type for `a` and `b`, which are both of RANK_C_CONST, next to each other. */
type_id_t ck_c_const_pair(checker_t *k, node_id_t a, node_id_t b);
/* The constant of a C header that node `id` names, or NULL. */
const struct c_const_t *ck_c_const(const checker_t *k, node_id_t id);
/* Whether it is an integer, which takes the type of what is around it like a literal. */
bool ck_c_const_is_int(const checker_t *k, node_id_t id);
bool ck_c_const_is_number(const checker_t *k, node_id_t id);
bool ck_c_const_fits(const checker_t *k, const struct c_const_t *value, type_id_t type);
/* The type it has in the header. */
type_id_t ck_c_const_type(checker_t *k, const struct c_const_t *value);
/* Checks the literal `id` as the pointer type `type`: 0 is the pointer to nothing. */
type_id_t ck_check_null(checker_t *k, node_id_t id, type_id_t type);
/*
 * Checks `value`, which an assignment writes behind the C pointer of type `ptr`. The way there are
 * the `nsteps` nodes at `path`, fields and indexes, from the last one to the first.
 */
void ck_check_c_store(checker_t *k, const node_id_t *path, size_t nsteps, type_id_t ptr,
                      node_id_t value);
/* Checks `value`, which a function returns to C as a `want`. */
type_id_t ck_check_c_return(checker_t *k, type_id_t want, node_id_t value);
/* Whether `type` is a pointer of C, or an option of one, as C functions return it. */
bool ck_may_be_null(const checker_t *k, type_id_t type);
/* Whether `id` is made of integer literals and constants of C headers only. */
bool ck_is_written_int(const checker_t *k, node_id_t id);
/* Checks `id` where C wants the number type `want`, which a written number takes. */
type_id_t ck_check_c_number(checker_t *k, node_id_t id, type_id_t want);
type_id_t ck_check_c_call(checker_t *k, node_id_t id, const ast_node_t *node);
/* Reports the call `id` of a C function if it can fail, so that its `type` is a result, where a
 * plain value has to be. Returns whether it did. */
bool ck_reports_c_failure(checker_t *k, node_id_t id, type_id_t type);
/* Puts the type of each field of `shape`, a struct or union of C, in `out`. */
[[nodiscard]] bool ck_set_c_field_types(checker_t *k, const shape_info_t *shape, type_id_t *out);
/* The struct or union of C that `type` is, or points to, or UINT32_MAX. */
uint32_t ck_c_record(const checker_t *k, type_id_t type);
/* The type of the field `name` of `record`, which `at` reads. */
type_id_t ck_check_c_field(checker_t *k, node_id_t at, uint32_t record, str_t name);
/* Why a program cannot write to that field of a value, or NULL. */
const char *ck_c_field_not_set(checker_t *k, uint32_t record, str_t name);
/* Checks `value` for the field `mem` of the C struct `shape`, which has the type `want`. */
type_id_t ck_check_c_field_value(checker_t *k, const shape_info_t *shape,
                                 const shape_member_t *mem, type_id_t want, node_id_t value,
                                 bool is_assign);
/* The type of what `id` reads with an index at the C pointer of the type `base`. */
type_id_t ck_check_c_index(checker_t *k, node_id_t id, type_id_t base);
/* True if a value of `type` has a pointer of C in it, outside of sync values. */
bool ck_has_c_ptr(const checker_t *k, type_id_t type);

bool ck_list_supports_eq(const type_table_t *types, type_id_t ty);
bool ck_class_accepts(const type_table_t *types, op_class_t cls, type_id_t type);
const char *ck_class_needs(op_class_t cls);
str_t ck_op_text(const checker_t *k, const ast_node_t *node);

bool ck_check_operand(checker_t *k, node_id_t at, str_t op, op_class_t cls, type_id_t type);
bool ck_check_comparable(checker_t *k, node_id_t at, str_t op, type_id_t type);
bool ck_check_pair(checker_t *k, node_id_t a, node_id_t b, bool equality, type_id_t *left,
                   type_id_t *right);
type_id_t ck_check_binary(checker_t *k, node_id_t id, const ast_node_t *node);
type_id_t ck_check_unary(checker_t *k, node_id_t id, const ast_node_t *node);
type_id_t ck_check_cast(checker_t *k, node_id_t id, const ast_node_t *node);
type_id_t ck_check_call(checker_t *k, node_id_t id, const ast_node_t *node, type_id_t hint);
void ck_check_block(checker_t *k, node_id_t id);
void ck_fail_return(checker_t *k, fn_instance_t *inst);
void ck_run_passes(checker_t *k, fn_instance_t *inst);
void ck_check_new_instance(checker_t *k, fn_instance_t *inst, node_id_t at);
bool ck_build_key(checker_t *k, const inst_key_t *key, str_t *out);
fn_instance_t *ck_new_instance(checker_t *k, const inst_key_t *key, str_t text);
void ck_add_notes(checker_t *k, const fn_instance_t *inst, size_t diag);
void ck_merge_diags(checker_t *k, map_t *seen, const diag_array_t *list,
                    const instance_id_array_t *from_each, const fn_instance_t *origin,
                    diag_array_t *out);
void ck_check_shape_methods(checker_t *k, node_id_t stmt_id);
bool ck_init_shape_fields(checker_t *k);
void ck_check_shape_cycles(checker_t *k);
void ck_resolve_unknown_returns(checker_t *k);

#endif

