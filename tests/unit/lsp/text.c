/*
 * tests/unit/lsp/text.c - Unit tests for src/lsp/text.c.
 */

#include "lsp/text.h"

#include <string.h>

#include "test.h"

/* "é" has 2 bytes and 1 unit, the smile 4 and 2. */
#define WIDE "a\xC3\xA9\xF0\x9F\x98\x80" "b\r\nc\rd\n"

static void test_places(void) {
    str_t text = STR(WIDE);
    text_pos_t pos = text_pos_of(text, 7, false);
    CHECK(pos.line == 0 && pos.column == 4);
    CHECK(text_pos_of(text, 7, true).column == 7);
    CHECK(text_offset_of(text, (text_pos_t){.line = 0, .column = 4}, false) == 7);
    CHECK(text_offset_of(text, (text_pos_t){.line = 0, .column = 3}, false) == 3);
    CHECK(text_offset_of(text, (text_pos_t){.line = 0, .column = 99}, false) == 8);
    CHECK(text_offset_of(text, (text_pos_t){.line = 1, .column = 0}, false) == 10);
    CHECK(text_offset_of(text, (text_pos_t){.line = 2, .column = 1}, false) == 13);
    CHECK(text_offset_of(text, (text_pos_t){.line = 9, .column = 0}, false) == text.len);
    pos = text_pos_of(text, 99, false);
    CHECK(pos.line == 3 && pos.column == 0);
    CHECK(text_line_start(text, 11) == 10 && text_line_end(text, 11) == 11);
    CHECK(text_pos_of((str_t){}, 0, false).line == 0);
}

/* Whether the edits make `to` of `from`; puts how many there are in `count`. */
static bool makes(const char *from, const char *to, size_t *count) {
    arena_t *arena = arena_create(4096);
    text_edit_array_t edits = {};
    str_t text = str_from_cstr(from);
    char made[256] = "";
    size_t at = 0;
    bool ok = arena != nullptr && text_edits(arena, text, str_from_cstr(to), &edits);
    for (size_t i = 0; i < edits.len && ok; i++) {
        text_edit_t edit = edits.items[i];
        ok = edit.start >= at && edit.end >= edit.start && edit.end <= text.len;
        strncat(made, from + at, edit.start - at);
        strncat(made, edit.text.ptr, edit.text.len);
        at = edit.end;
    }
    strcat(made, from + at);
    *count = edits.len;
    ok = ok && strcmp(made, to) == 0;
    arena_destroy(arena);
    return ok;
}

static void test_edits(void) {
    size_t count = 0;
    CHECK(makes("a\nb\n", "a\nb\n", &count) && count == 0);
    CHECK(makes("a=1\n\n\n\nb=2\n", "a = 1\n\nb = 2\n", &count) && count == 4);
    CHECK(makes("a", "a\n", &count) && count == 1);
    CHECK(makes("a\n\n\n", "a\n", &count) && count == 2);
    CHECK(makes("", "a\n", &count) && count == 1);
    CHECK(makes("a\n", "", &count) && count == 1);
    CHECK(makes("x\r\ny\r\n", "x\ny\n", &count) && count == 2);
    CHECK(makes("'\xC3\xA9'\n", "'\xC3\xA8'\n", &count) && count == 1);
}

int main(void) {
    RUN(test_places);
    RUN(test_edits);
    return test_failures != 0;
}
