/*
 * tests/unit/cheader/read.c - Reads tests/c/things.h as an Axon program would.
 *
 * PKG_CONFIG_PATH has to have the directory of things.pc, which `make test` sees to.
 */

#include "cheader/cheader.h"

#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "types/types.h"

static arena_t *arena;
static c_table_t *table;

static uint32_t read_names(const char *path, const char *const *names, size_t n) {
    map_t used;
    map_init(&used, arena);
    for (size_t i = 0; i < n; i++) {
        if (!map_put(&used, str_from_cstr(names[i]), nullptr)) {
            return UINT32_MAX;
        }
    }
    return c_read_header(table, path, &used);
}

#define READ(path, ...)                                                                          \
    read_names((path), (const char *const[]){__VA_ARGS__},                                       \
               sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))

static void begin(void) {
    arena_reset(arena);
    table = c_table_new(arena);
}

static const c_const_t *constant(uint32_t header, const char *name) {
    const c_name_t *is = c_find_name(table, header, str_from_cstr(name));
    return is == nullptr || is->kind != C_NAME_CONST ? nullptr : &table->consts.items[is->index];
}

static const c_fn_t *function(uint32_t header, const char *name) {
    const c_name_t *is = c_find_name(table, header, str_from_cstr(name));
    return is == nullptr || is->kind != C_NAME_FN ? nullptr : &table->fns.items[is->index];
}

static const c_record_t *record(uint32_t header, const char *name) {
    const c_name_t *is = c_find_name(table, header, str_from_cstr(name));
    return is == nullptr || is->kind != C_NAME_RECORD ? nullptr
                                                      : &table->records.items[is->index];
}

static bool is_int(uint32_t header, const char *name, int64_t value, type_id_t type) {
    const c_const_t *c = constant(header, name);
    return c != nullptr && c->kind == C_CONST_INT && (int64_t)c->bits == value &&
           table->types.items[c->type].kind == C_NUM && table->types.items[c->type].num == type;
}

static const char *type_text(c_use_t use) {
    return table->types.items[use.type].name;
}

static bool says(uint32_t header, const char *name, const char *part) {
    const c_name_t *is = c_find_name(table, header, str_from_cstr(name));
    bool found = is != nullptr && is->kind == C_NAME_BAD && strstr(is->why_not, part) != nullptr;
    if (!found) {
        fprintf(stderr, "%s: %s\n", name,
                is == nullptr                ? "not there"
                : is->kind == C_NAME_BAD ? is->why_not
                                             : "can be used");
    }
    return found;
}

static void test_constants(void) {
    begin();
    uint32_t h = READ("things", "OK", "THINGS_OK", "NEGATIVE", "BIG", "FLAG_A", "HALF", "THIRD",
                      "VERSION", "YES", "RED", "GREEN", "BLUE", "PINK", "KEEP", "COPY");
    REQUIRE(h != UINT32_MAX && table->headers.items[h].error == nullptr);
    CHECK(is_int(h, "OK", 0, TYPE_I32));
    CHECK(is_int(h, "THINGS_OK", 0, TYPE_I32));
    CHECK(is_int(h, "NEGATIVE", -5, TYPE_I32));
    CHECK(is_int(h, "BIG", -1, TYPE_UI64));
    CHECK(is_int(h, "FLAG_A", 1, TYPE_UI32));
    CHECK(is_int(h, "YES", 1, TYPE_BOOL));
    CHECK(is_int(h, "RED", 3, TYPE_I32));
    CHECK(is_int(h, "GREEN", 4, TYPE_I32));
    CHECK(is_int(h, "BLUE", -1, TYPE_I32));
    CHECK(is_int(h, "PINK", 9, TYPE_UI32));
    const c_const_t *half = constant(h, "HALF");
    CHECK(half != nullptr && half->kind == C_CONST_FLOAT && half->number == 0.5);
    const c_const_t *third = constant(h, "THIRD");
    CHECK(third != nullptr && third->kind == C_CONST_FLOAT &&
          (float)third->number == 1.0f / 3.0f && table->types.items[third->type].num == TYPE_F32);
    const c_const_t *version = constant(h, "VERSION");
    CHECK(version != nullptr && version->kind == C_CONST_TEXT &&
          str_eq_cstr(version->text, "1.2.3"));
    const c_const_t *keep = constant(h, "KEEP");
    const c_const_t *copy = constant(h, "COPY");
    REQUIRE(keep != nullptr && copy != nullptr);
    CHECK(keep->bits == 0 && copy->bits == UINT64_MAX && keep->type == copy->type);
    CHECK(table->types.items[copy->type].kind == C_PTR);
}

static void test_functions(void) {
    begin();
    uint32_t h = READ("things", "add", "sum", "open", "name", "uname", "data", "make_text", "all",
                      "next_color", "done", "sum_uchars", "things_add", "nothing");
    REQUIRE(h != UINT32_MAX);
    const c_fn_t *add = function(h, "add");
    REQUIRE(add != nullptr);
    CHECK(strcmp(add->symbol, "things_add") == 0 && add->nparams == 2 && add->header == h);
    CHECK(strcmp(type_text(add->ret), "i32") == 0);
    /* A macro that is another name of it. */
    const c_fn_t *sum = function(h, "sum");
    CHECK(sum != nullptr && strcmp(sum->symbol, "things_add") == 0);
    const c_fn_t *open = function(h, "open");
    REQUIRE(open != nullptr && open->nparams == 3);
    CHECK(open->params[0].is_text && c_is_const(table, open->params[0].type));
    CHECK(strcmp(type_text(open->params[2]), "things_box **") == 0);
    CHECK(!c_is_const(table, open->params[2].type));
    CHECK(function(h, "name")->ret.is_text);
    CHECK(function(h, "uname")->ret.is_text);
    CHECK(!function(h, "data")->ret.is_text);
    CHECK(strcmp(type_text(function(h, "data")->ret), "const ui8 *") == 0);
    CHECK(c_is_const(table, function(h, "data")->ret.type));
    CHECK(!function(h, "make_text")->ret.is_text);
    CHECK(strcmp(type_text(function(h, "make_text")->ret), "char *") == 0);
    CHECK(strcmp(type_text(function(h, "all")->params[5]), "bool *") == 0);
    CHECK(strcmp(type_text(function(h, "next_color")->ret), "ui32") == 0);
    CHECK(table->types.items[function(h, "done")->params[1].type].kind == C_PTR);
    CHECK(function(h, "sum_uchars")->params[0].is_text);
    CHECK(function(h, "nothing")->nparams == 0);
    CHECK(table->types.items[function(h, "nothing")->ret.type].kind == C_VOID);
}

static void test_records(void) {
    begin();
    REQUIRE(map_put(&table->fields, STR("next"), nullptr));
    uint32_t h = READ("things", "point", "rect", "event", "picture_of", "labeled", "tight",
                      "box");
    REQUIRE(h != UINT32_MAX);
    const c_record_t *point = record(h, "point");
    REQUIRE(point != nullptr && point->nfields == 2);
    CHECK(point->why_not == nullptr && point->size == 8 && point->align == 4);
    CHECK(str_eq_cstr(point->fields[1].name, "y") && point->fields[1].offset == 4);
    const c_record_t *rect = record(h, "rect");
    REQUIRE(rect != nullptr && rect->nfields == 6);
    CHECK(rect->why_not == nullptr && rect->size == 48);
    CHECK(rect->fields[2].offset == 16 && rect->fields[4].offset == 32);
    const c_record_t *event = record(h, "event");
    REQUIRE(event != nullptr && event->is_union);
    CHECK(event->why_not == nullptr && event->size == 64 && event->align == 8);
    CHECK(event->fields[3].why_not != nullptr);
    /* An array in it is in the way of only itself. */
    const c_record_t *labeled = record(h, "labeled");
    REQUIRE(labeled != nullptr);
    CHECK(labeled->why_not == nullptr && labeled->fields[1].why_not != nullptr);
    CHECK(labeled->fields[2].offset == 16);
    CHECK(record(h, "tight") != nullptr && record(h, "tight")->why_not != nullptr);
    CHECK(record(h, "box") != nullptr && !record(h, "box")->is_defined);
    /* What a function returns a pointer to. */
    const c_fn_t *picture_of = function(h, "picture_of");
    REQUIRE(picture_of != nullptr);
    c_type_id_t to = table->types.items[picture_of->ret.type].of;
    const c_record_t *picture = &table->records.items[table->types.items[to].of];
    CHECK(picture->is_read && picture->why_not != nullptr);
    CHECK(picture->nfields == 7 && picture->fields[6].offset == 44);
}

static void test_reasons(void) {
    begin();
    uint32_t h = READ("things", "print", "tight_sum", "long_double", "inline", "TWICE",
                      "NOTHING", "ODD", "counter", "text", "done_fn", "missing", "add");
    REQUIRE(h != UINT32_MAX);
    CHECK(says(h, "print", "any number of arguments"));
    CHECK(says(h, "tight_sum", "takes 'things_tight', which cannot be a value"));
    CHECK(says(h, "long_double", "long double"));
    CHECK(says(h, "inline", "only in the header"));
    CHECK(says(h, "TWICE", "macro with arguments"));
    CHECK(says(h, "NOTHING", "value Axon cannot tell"));
    CHECK(says(h, "ODD", "value Axon cannot tell"));
    CHECK(says(h, "counter", "a variable in C"));
    CHECK(says(h, "text", "can be"));
    CHECK(says(h, "done_fn", "a type in C"));
    CHECK(c_find_name(table, h, STR("missing")) == nullptr);
    /* An odd macro does not break the others. */
    CHECK(function(h, "add") != nullptr);
}

/* Whether `record` goes in `n` registers, with `first` and `second` in them. */
static bool passed_in(const c_record_t *record, uint32_t n, c_part_t first, c_part_t second) {
    return record != nullptr && record->why_not_passed == nullptr && record->nparts == n &&
           (n < 1 || record->parts[0] == first) && (n < 2 || record->parts[1] == second);
}

static void test_passing(void) {
#ifdef __x86_64__
    begin();
    uint32_t h = READ("things", "point", "span", "color", "matrix", "shape", "key_event", "rect",
                      "event", "labeled");
    REQUIRE(h != UINT32_MAX);
    CHECK(passed_in(record(h, "point"), 1, C_PART_FLOATS, 0));
    CHECK(passed_in(record(h, "span"), 2, C_PART_DOUBLE, C_PART_INT));
    CHECK(passed_in(record(h, "color"), 1, C_PART_INT, 0));
    CHECK(passed_in(record(h, "matrix"), 2, C_PART_FLOATS, C_PART_FLOATS));
    CHECK(passed_in(record(h, "key_event"), 1, C_PART_INT, 0));
    /* A float next to an integer is not alone. The one after it shares with two small numbers. */
    CHECK(passed_in(record(h, "shape"), 2, C_PART_INT, C_PART_INT));
    CHECK(passed_in(record(h, "rect"), 0, 0, 0));
    CHECK(passed_in(record(h, "event"), 0, 0, 0));
    CHECK(passed_in(record(h, "labeled"), 0, 0, 0));
#endif
}

static void test_places(void) {
    begin();
    uint32_t things = READ("things", "add");
    uint32_t math = READ("math", "cos", "M_PI", "HUGE_VAL");
    uint32_t none = READ("no_such_library", "x");
    uint32_t package = READ("things/stdlib", "getenv");
    REQUIRE(none != UINT32_MAX && package != UINT32_MAX);
    const c_header_t *headers = table->headers.items;
    CHECK(headers[things].error == nullptr && headers[things].nlibs == 2 &&
          strcmp(headers[things].libs[1], "-lthings") == 0);
    CHECK(headers[math].error == nullptr && headers[math].nlibs == 0);
    CHECK(function(math, "cos") != nullptr);
    CHECK(constant(math, "M_PI") != nullptr && constant(math, "M_PI")->number > 3.14159);
    CHECK(headers[none].error != nullptr &&
          strstr(headers[none].error, "cannot find the C header 'no_such_library.h'") != nullptr);
    CHECK(headers[package].error == nullptr);
    CHECK(function(package, "getenv") != nullptr);
}

static bool finds(const c_record_t *in, const char *name, bool sets, const char *says) {
    c_path_t path;
    const char *error = c_find_field(arena, table, (uint32_t)(in - table->records.items),
                                     str_from_cstr(name), sets, &path);
    bool found = says == nullptr ? error == nullptr
                                 : error != nullptr && strstr(error, says) != nullptr;
    if (!found) {
        fprintf(stderr, "%s: %s\n", name, error == nullptr ? "found" : error);
    }
    return found;
}

static void test_fields(void) {
    begin();
    uint32_t h = READ("things", "shape", "picture", "event", "box", "rect");
    REQUIRE(h != UINT32_MAX);
    const c_record_t *shape = record(h, "shape");
    const c_record_t *picture = record(h, "picture");
    const c_record_t *event = record(h, "event");
    const c_record_t *box = record(h, "box");
    const c_record_t *rect = record(h, "rect");
    REQUIRE(shape != nullptr && picture != nullptr && event != nullptr && box != nullptr &&
            rect != nullptr);

    /* Through a union and a struct in it, neither of which has a name. */
    c_path_t path;
    uint32_t index = (uint32_t)(shape - table->records.items);
    CHECK(c_find_field(arena, table, index, STR("h"), false, &path) == nullptr);
    CHECK(path.len == 3 && path.steps[0] == 1 && path.steps[1] == 1 && path.steps[2] == 1);
    CHECK(path.offset == 8 && path.align == 4 && path.in_union);
    /* The search in the union before it leaves nothing behind. */
    CHECK(c_find_field(arena, table, index, STR("green"), false, &path) == nullptr);
    CHECK(path.len == 2 && path.steps[0] == 2 && path.steps[1] == 1);
    CHECK(path.offset == 13 && path.align == 1 && !path.in_union);

    CHECK(finds(shape, "kind", true, nullptr));
    CHECK(finds(shape, "w", true, "cannot write to a C union"));
    CHECK(finds(shape, "red", true, "has no name"));
    CHECK(finds(shape, "blue", false, "has no field 'blue'"));
    CHECK(finds(event, "type", false, nullptr));
    CHECK(finds(event, "type", true, "cannot write to a C union"));
    CHECK(finds(event, "space", false, "unsigned char[64]"));
    CHECK(finds(picture, "w", false, nullptr));
    CHECK(finds(picture, "sizes", false, "int[4]"));
    CHECK(finds(picture, "odd", false, "only some bits"));
    CHECK(finds(box, "value", false, "does not say what is in 'things_box'"));

    /* The name of a part without one says nothing about where the header is. */
    const c_type_t *part = &table->types.items[shape->fields[2].use.type];
    CHECK(strcmp(part->name, "things_shape::(anonymous)") == 0);

    CHECK(c_has_pointer(table, rect->type) && c_has_pointer(table, event->type));
    CHECK(!c_has_pointer(table, shape->type));
    uint32_t size = 0;
    uint32_t align = 0;
    c_layout_of(table, rect->type, &size, &align);
    CHECK(size == rect->size && align == 8);
}

static void test_one_type_for_all(void) {
    begin();
    uint32_t a = READ("stdio", "fopen");
    uint32_t b = READ("stdio", "fclose");
    REQUIRE(a != UINT32_MAX && b != UINT32_MAX);
    REQUIRE(function(a, "fopen") != nullptr && function(b, "fclose") != nullptr);
    CHECK(function(a, "fopen")->ret.type == function(b, "fclose")->params[0].type);
}

int main(void) {
    arena = arena_create(64 * 1024);
    RUN(test_constants);
    RUN(test_functions);
    RUN(test_records);
    RUN(test_reasons);
    RUN(test_passing);
    RUN(test_places);
    RUN(test_fields);
    RUN(test_one_type_for_all);
    arena_destroy(arena);
    return test_failures > 0 ? 1 : 0;
}
