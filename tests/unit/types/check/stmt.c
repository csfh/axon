/*
 * tests/unit/types/check/stmt.c - Unit tests for src/types/check/stmt.c.
 */

#include <string.h>

#include "base/arena.h"
#include "check_fixture.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"
#include "types/check.h"
#include "types/scope.h"
#include "types/types.h"

static void run_case(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ x = 2\n| x {\n  1 {\n    ^ 10\n  }\n  : {\n    ^ 20\n  }\n}\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    REQUIRE(!ast.oom);
    check_t c = check_file(arena, &ast, &diags);
    CHECK(!c.oom && diags.len == 0);
    CHECK(c.instances.items[0]->return_type == TYPE_I64);

    arena_destroy(arena);
}

static void conditional_join_keeps_owned_error(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR(
        "$ boom = () {\n"
        "  ! 'kaboom'\n"
        "}\n"
        "$ run = (flag) {\n"
        "  - r = {\n"
        "    + h = boom()\n"
        "    ? flag {\n"
        "      - h\n"
        "    }\n"
        "    ^ 42\n"
        "  }\n"
        "  ^ r\n"
        "}\n"
        "$ _ = run(_)\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    REQUIRE(!ast.oom);
    check_t c = check_file(arena, &ast, &diags);
    CHECK(!c.oom && diags.len == 0);
    /* Find `run` instance and verify it returns `result(i64, str)` and join block owns `str`. */
    bool found_run = false;
    bool found_join = false;
    for (size_t i = 0; i < c.instances.len; i++) {
        const fn_instance_t *inst = c.instances.items[i];
        const fn_info_t *info = &c.names.fns.items[inst->fn_info];
        if (!str_eq_cstr(info->name, "run")) {
            continue;
        }
        found_run = true;
        CHECK(type_is_result(&c.types, inst->return_type));
        const result_sig_t *rs = type_result_sig(&c.types, inst->return_type);
        REQUIRE(rs != nullptr);
        CHECK(rs->ok == TYPE_I64 && rs->err == TYPE_STR);
        for (uint32_t j = 0; j < inst->count; j++) {
            node_id_t nid = inst->lo + j;
            const ast_node_t *n = ast_get(&ast, nid);
            if (n != nullptr && n->kind == AST_JOIN &&
                ast_get(&ast, n->b) != nullptr && ast_get(&ast, n->b)->kind == AST_BLOCK) {
                found_join = true;
                CHECK(check_join_owned_err(&c, inst->id, nid) == TYPE_STR);
            }
        }
    }
    CHECK(found_run && found_join);
    arena_destroy(arena);
}

static void dynamic_closure_spawns_and_coerces(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR(
        "$ boom = () {\n"
        "  ! 'from dyn'\n"
        "}\n"
        "$ make_cb = (which) {\n"
        "  ? which {\n"
        "    ^ () {\n"
        "      + boom()\n"
        "    }\n"
        "  }\n"
        "  ^ () {\n"
        "    $ _ = 1\n"
        "  }\n"
        "}\n"
        "$ run = (which) {\n"
        "  $ cb = make_cb(which)\n"
        "  - r = {\n"
        "    cb()\n"
        "    ^ 42\n"
        "  }\n"
        "  ^ r\n"
        "}\n"
        "$ _ = run(|)\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    REQUIRE(!ast.oom);
    check_t c = check_file(arena, &ast, &diags);
    CHECK(!c.oom && diags.len == 0);
    bool found_make = false;
    bool found_run = false;
    for (size_t i = 0; i < c.instances.len; i++) {
        const fn_instance_t *inst = c.instances.items[i];
        const fn_info_t *info = &c.names.fns.items[inst->fn_info];
        if (str_eq_cstr(info->name, "make_cb")) {
            found_make = true;
            CHECK(type_is_closure(&c.types, inst->return_type));
            uint32_t ret_count = 0;
            for (uint32_t j = 0; j < inst->count; j++) {
                node_id_t nid = inst->lo + j;
                const ast_node_t *n = ast_get(&ast, nid);
                if (n != nullptr && n->kind == AST_RETURN && n->a != NODE_NONE) {
                    ret_count++;
                    CHECK(check_type_of(&c, inst->id, n->a) == inst->return_type);
                    CHECK(check_call_target(&c, inst->id, n->a) != INSTANCE_NONE);
                }
            }
            CHECK(ret_count == 2);
        } else if (str_eq_cstr(info->name, "run")) {
            found_run = true;
            CHECK(type_is_result(&c.types, inst->return_type));
            const result_sig_t *rs = type_result_sig(&c.types, inst->return_type);
            REQUIRE(rs != nullptr);
            CHECK(rs->ok == TYPE_I64 && rs->err == TYPE_STR);
        }
    }
    CHECK(found_make && found_run);
    arena_destroy(arena);
}

/* `f` can fail, `num` can too and gives text, `find` can give none, and `say` gives nothing. */
#define FNS                                                                                        \
    "$ f = (x) {\n  ? x > 0 {\n    ! 'no'\n  }\n}\n"                                               \
    "$ num = (x) {\n  ? x > 0 {\n    ! 'no'\n  }\n  ^ 'n'\n}\n"                                    \
    "$ find = (x) {\n  ? x > 0 {\n    ^\n  }\n  ^ x\n}\n"                                          \
    "$ say = (x) {\n  $ _ = x\n}\n"                                                               \
    "$ _ = f\n$ _ = num\n$ _ = find\n$ _ = say\n"

static void ignored_errors_are_reported(void) {
    static const char CAN_FAIL[] = "this can fail, and nothing looks at the error";
    static const char CAN_BE[] = "this can be an error, and nothing looks at it";
    static const struct {
        const char *text;
        const char *want; /* or nullptr when nothing is wrong */
    } cases[] = {
        {FNS "f(1)\n", CAN_FAIL},
        {FNS "num(1)\n", CAN_FAIL},
        {FNS "say(1)\n", nullptr},
        {FNS "find(1)\n", nullptr},
        {FNS "$ r = f(1)\nr\n", CAN_BE},
        {FNS "$ r = f(1)\n& {\n  r\n}\n", CAN_BE},
        {FNS "& {\n  f(1)\n  num(1)\n}\n", nullptr},
        {FNS "& _ = {\n  - {\n    f(1)\n  }\n}\n", nullptr},
        {FNS "- {\n  f(1)\n}\n", CAN_FAIL},
        {FNS "- {\n  + f(1)\n}\n", nullptr},
        {FNS "+ f(1)\n", nullptr},
        {FNS "+ {\n  f(1)\n}\n", CAN_FAIL},
        {FNS "| f(1) {\n  $ _ {\n  }\n  ! _ {\n  }\n}\n", nullptr},
        /* In a function, which the caller cannot see. */
        {FNS "$ g = () {\n  f(1)\n}\ng()\n", CAN_FAIL},
        {FNS "$ g = () {\n  ^ f(1)\n}\ng()\n", CAN_FAIL},
        {FNS "$ g = (h) {\n  h(1)\n}\ng(say)\n", nullptr},
        {FNS "$ g = (h) {\n  h(1)\n}\ng(say)\ng(f)\n", CAN_FAIL},
        /* On purpose. */
        {FNS "$ _ = f(1)\n$ _ = num(1), _ = find(1), x = 2\n$ _ = say(x)\n$ _ = 1\n", nullptr},
        {FNS "$ g = (h) {\n  $ _ = h(1)\n}\ng(say)\ng(f)\ng(num)\n", nullptr},
        {FNS "$ _ = wrong(1)\n", "undefined name 'wrong'"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        checked_t c;
        checked_source(&c, cases[i].text);
        REQUIRE(c.arena != nullptr);
        bool ok = cases[i].want == nullptr ? c.diags.len == 0
                                           : c.diags.len == 1 && reported(&c, cases[i].want);
        if (!ok) {
            fprintf(stderr, "case %zu: %zu errors, first '%s'\n", i, c.diags.len,
                    c.diags.len != 0 ? c.diags.items[0].message : "");
        }
        CHECK(ok);
        arena_destroy(c.arena);
    }
}

int main(void) {
    /* statement, match, and branch checking */
    RUN(run_case);
    RUN(conditional_join_keeps_owned_error);
    RUN(dynamic_closure_spawns_and_coerces);
    RUN(ignored_errors_are_reported);
    return test_failures != 0;
}
