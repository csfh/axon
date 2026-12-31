/*
 * tests/unit/syntax/textmate.c - Unit tests for src/syntax/textmate.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/arena.h"
#include "syntax/spec.h"
#include "syntax/textmate.h"
#include "test.h"

static char *emit_to_string(arena_t *arena, size_t *len_out) {
    char *buf = nullptr;
    size_t len = 0;
    FILE *fp = open_memstream(&buf, &len);
    if (fp == nullptr) {
        return nullptr;
    }
    bool ok = textmate_emit(arena, fp);
    int rc = fclose(fp);
    if (!ok || rc != 0) {
        free(buf);
        return nullptr;
    }
    if (len_out != nullptr) {
        *len_out = len;
    }
    return buf;
}

static void test_textmate_emit_invalid_args(void) {
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    CHECK(!textmate_emit(nullptr, stdout));
    CHECK(!textmate_emit(arena, nullptr));
    arena_destroy(arena);
}

static void test_textmate_emit_metadata_and_spec_coverage(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);

    size_t len = 0;
    char *json = emit_to_string(arena, &len);
    CHECK(json != nullptr);
    if (json == nullptr) {
        arena_destroy(arena);
        return;
    }
    CHECK(len > 0);
    CHECK(json[0] == '{');
    CHECK(json[len - 1] == '\n');

    CHECK(strstr(json, "\"$schema\"") != nullptr);
    CHECK(strstr(json, "\"name\": \"axon\"") != nullptr);
    CHECK(strstr(json, "\"scopeName\": \"source.axon\"") != nullptr);
    CHECK(strstr(json, "\"fileTypes\"") != nullptr);
    CHECK(strstr(json, "\"axon\"") != nullptr);
    CHECK(strstr(json, "\"patterns\"") != nullptr);
    CHECK(strstr(json, "\"repository\"") != nullptr);

    /* Every width tag in AXON_WIDTH_TAGS must appear in the emitted grammar. */
    static const char *const widths[] = {
#define AXON_W(name, ty) name,
        AXON_WIDTH_TAGS(AXON_W)
#undef AXON_W
    };
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; i++) {
        CHECK(strstr(json, widths[i]) != nullptr);
    }

    /* Every duration unit in AXON_DURATION_UNITS_* must appear in the emitted grammar. */
    static const char *const units[] = {
#define AXON_U(u) u,
        AXON_DURATION_UNITS_2(AXON_U) AXON_DURATION_UNITS_1(AXON_U)
#undef AXON_U
    };
    for (size_t i = 0; i < sizeof units / sizeof units[0]; i++) {
        CHECK(strstr(json, units[i]) != nullptr);
    }

    /* Every string prefix scope in AXON_STRING_PREFIXES must appear in the emitted grammar. */
    static const char *const prefix_scopes[] = {
#define AXON_P(ch, kind, scope) scope,
        AXON_STRING_PREFIXES(AXON_P)
#undef AXON_P
    };
    for (size_t i = 0; i < sizeof prefix_scopes / sizeof prefix_scopes[0]; i++) {
        CHECK(strstr(json, prefix_scopes[i]) != nullptr);
    }

    /* Every multi-char operator scope and key repositories exist. */
    CHECK(strstr(json, "\"comments\"") != nullptr);
    CHECK(strstr(json, "\"statements\"") != nullptr);
    CHECK(strstr(json, "\"expression\"") != nullptr);
    CHECK(strstr(json, "\"strings-pure\"") != nullptr);
    CHECK(strstr(json, "\"strings-rich\"") != nullptr);
    CHECK(strstr(json, "\"string-interpolation\"") != nullptr);
    CHECK(strstr(json, "\"contracts\"") != nullptr);
    CHECK(strstr(json, "\"width-tags\"") != nullptr);
    CHECK(strstr(json, "\"numbers\"") != nullptr);
    CHECK(strstr(json, "\"booleans\"") != nullptr);
    CHECK(strstr(json, "\"identifiers\"") != nullptr);
    CHECK(strstr(json, "\"operators\"") != nullptr);
    CHECK(strstr(json, "\"punctuation\"") != nullptr);

    free(json);
    arena_destroy(arena);
}

static void test_textmate_emit_oom(void) {
    arena_t *arena = arena_create(256);
    REQUIRE(arena != nullptr);

    char *buf = nullptr;
    size_t len = 0;
    FILE *fp = open_memstream(&buf, &len);
    REQUIRE(fp != nullptr);

    arena_test_fail_after(0);
    CHECK(!textmate_emit(arena, fp));
    arena_test_fail_after(-1);

    fclose(fp);
    free(buf);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_textmate_emit_invalid_args);
    RUN(test_textmate_emit_metadata_and_spec_coverage);
    RUN(test_textmate_emit_oom);
    return test_failures != 0;
}
