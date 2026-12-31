/*
 * lsp/json.h - Reads and writes the JSON that `xo lsp` and an editor send each other.
 */

#ifndef AXON_LSP_JSON_H
#define AXON_LSP_JSON_H

#include <stdint.h>
#include <stdio.h>

#include "base/arena.h"
#include "base/str.h"

typedef enum : uint8_t {
    JSON_NULL, /* also what is not there */
    JSON_BOOL,
    JSON_NUMBER,
    JSON_TEXT,
    JSON_LIST,
    JSON_OBJECT,
} json_kind_t;

/* A value. What a list or an object has in it is a chain from `first` through `next`. */
typedef struct json_t {
    json_kind_t kind;
    bool is_true;       /* JSON_BOOL */
    double number;      /* JSON_NUMBER */
    str_t text;         /* JSON_TEXT, decoded; JSON_NUMBER, as it was written */
    str_t key;          /* its name, if it is in an object */
    struct json_t *first;
    struct json_t *next;
} json_t;

/*
 * Reads the one value in `src`. Returns NULL if that is not valid JSON, is nested too deeply,
 * or memory runs out. The result lives in `arena`, and refers to `src`.
 */
json_t *json_read(arena_t *arena, str_t src);

/*
 * What is at `path`, names with dots between them as in `params.textDocument.uri`. Never NULL:
 * what is not there is a JSON_NULL.
 */
const json_t *json_at(const json_t *value, const char *path);

/* The text at `path`, or an empty one. */
str_t json_text_at(const json_t *value, const char *path);

/* The number at `path` if it is one from 0 to UINT32_MAX, or else `missing`. */
uint32_t json_u32_at(const json_t *value, const char *path, uint32_t missing);

/* Writes `text` in quotes. Bytes that are not UTF-8 become U+FFFD. */
void json_write_text(FILE *out, str_t text);

/* Writes a number, a text or null, as in the id of a request. */
void json_write_id(FILE *out, const json_t *id);

#endif
