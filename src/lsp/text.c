/*
 * lsp/text.c - Places in a text as an editor counts them, and the edits between two texts.
 */

#include "lsp/text.h"

/* The line end at `at`: 1 byte, 2 for CR LF, or 0 if there is none. */
static size_t line_end_len(str_t text, size_t at) {
    if (at >= text.len || (text.ptr[at] != '\n' && text.ptr[at] != '\r')) {
        return 0;
    }
    return text.ptr[at] == '\r' && at + 1 < text.len && text.ptr[at + 1] == '\n' ? 2 : 1;
}

/* How much the byte `c` adds to a column. A character has the units of its first byte. */
static uint32_t units_of(char c, bool utf8) {
    unsigned char b = (unsigned char)c;
    return utf8 ? 1 : (b & 0xC0) == 0x80 ? 0 : b >= 0xF0 ? 2 : 1;
}

text_pos_t text_pos_of(str_t text, size_t offset, bool utf8) {
    text_pos_t pos = {};
    offset = offset < text.len ? offset : text.len;
    for (size_t i = 0; i < offset;) {
        size_t skip = line_end_len(text, i);
        if (skip > 0 && i + skip <= offset) {
            pos.line++;
            pos.column = 0;
            i += skip;
        } else {
            pos.column += units_of(text.ptr[i], utf8);
            i++;
        }
    }
    return pos;
}

size_t text_offset_of(str_t text, text_pos_t pos, bool utf8) {
    size_t at = 0;
    for (uint32_t line = 0; line < pos.line; line++) {
        at = text_line_end(text, at);
        size_t skip = line_end_len(text, at);
        if (skip == 0) {
            return at;
        }
        at += skip;
    }
    uint32_t column = 0;
    while (at < text.len && line_end_len(text, at) == 0) {
        uint32_t units = units_of(text.ptr[at], utf8);
        if (column + units > pos.column) {
            break;
        }
        column += units;
        at++;
    }
    return at;
}

size_t text_line_start(str_t text, size_t offset) {
    size_t at = offset < text.len ? offset : text.len;
    while (at > 0 && text.ptr[at - 1] != '\n' && text.ptr[at - 1] != '\r') {
        at--;
    }
    return at;
}

size_t text_line_end(str_t text, size_t offset) {
    size_t at = offset < text.len ? offset : text.len;
    while (at < text.len && line_end_len(text, at) == 0) {
        at++;
    }
    return at;
}

/* The line at the start of `text` with its line end. */
static str_t first_line(str_t text) {
    size_t end = text_line_end(text, 0);
    return str_slice(text, 0, end + line_end_len(text, end));
}

static bool is_blank(str_t line) {
    for (size_t i = 0; i < line.len; i++) {
        if (line.ptr[i] != ' ' && line.ptr[i] != '\t' && line_end_len(line, i) == 0) {
            return false;
        }
    }
    return true;
}

/* The edit that makes the line `to` of the line `from`, which is at `at`: only what differs. */
static text_edit_t line_edit(str_t from, str_t to, size_t at) {
    size_t before = 0;
    while (before < from.len && before < to.len && from.ptr[before] == to.ptr[before]) {
        before++;
    }
    /* An edit cannot begin or end within a character. */
    while (before > 0 && ((before < from.len && ((unsigned char)from.ptr[before] & 0xC0) == 0x80) ||
                          (before < to.len && ((unsigned char)to.ptr[before] & 0xC0) == 0x80))) {
        before--;
    }
    size_t after = 0;
    while (after < from.len - before && after < to.len - before &&
           from.ptr[from.len - after - 1] == to.ptr[to.len - after - 1]) {
        after++;
    }
    while (after > 0 && ((unsigned char)from.ptr[from.len - after] & 0xC0) == 0x80) {
        after--;
    }
    return (text_edit_t){
        .start = at + before,
        .end = at + from.len - after,
        .text = str_slice(to, before, to.len - after),
    };
}

bool text_edits(arena_t *arena, str_t from, str_t to, text_edit_array_t *out) {
    size_t at = 0;
    size_t made = 0;
    while (at < from.len || made < to.len) {
        str_t old = first_line(str_slice(from, at, from.len));
        str_t new = first_line(str_slice(to, made, to.len));
        if (made < to.len && old.len > 0 && is_blank(old) && !is_blank(new)) {
            new.len = 0; /* the empty line goes, and `new` is made of a later one */
        }
        if (!str_eq(old, new) && !array_push(arena, out, line_edit(old, new, at))) {
            return false;
        }
        at += old.len;
        made += new.len;
    }
    return true;
}
