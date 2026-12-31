/*
 * tests/c/things.h - A small C library that has one of everything that Axon can use, and of what it
 * cannot. `c/things` in the tests is this; the Makefile builds it.
 */

#ifndef THINGS_H
#define THINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Constants ---- */

#define THINGS_OK 0
#define THINGS_MANY 100
#define THINGS_NEGATIVE (-5)
#define THINGS_BIG 0xFFFFFFFFFFFFFFFFull
#define THINGS_FLAG_A 0x1u
#define THINGS_FLAG_B 0x4u
#define THINGS_HALF 0.5
#define THINGS_THIRD (1.0f / 3.0f)
#define THINGS_VERSION "1.2.3"
#define THINGS_YES true
#define THINGS_KEEP ((things_done_fn)0)
#define THINGS_COPY ((things_done_fn)-1)
#define THINGS_TWICE(x) ((x) * 2)
#define THINGS_NOTHING
#define THINGS_ODD } while (0
#define things_sum things_add
#define things_text 1
#define THINGS_text 2

enum { THINGS_RED = 3, THINGS_GREEN, THINGS_BLUE = -1 };

typedef enum things_color_t { THINGS_CYAN = 7, THINGS_PINK = 9 } things_color_t;

extern int things_counter;

/* ---- Numbers ---- */

int things_add(int a, int b);
int8_t things_i8(int8_t v);
int16_t things_i16(int16_t v);
int32_t things_i32(int32_t v);
int64_t things_i64(int64_t v);
uint8_t things_ui8(uint8_t v);
uint16_t things_ui16(uint16_t v);
uint32_t things_ui32(uint32_t v);
uint64_t things_ui64(uint64_t v);
float things_f32(float v);
double things_f64(double v);
bool things_not(bool v);
char things_char(char v);
long things_long(long v);
things_color_t things_next_color(things_color_t color);
double things_mix(int8_t a, double b, uint16_t c, float d, int64_t e, bool f, uint8_t g, float h,
                  int32_t i, double j, int16_t k, uint64_t l);
void things_nothing(void);
int things_calls(void);

/* ---- Text ---- */

size_t things_length(const char *text);
/* The text that was passed, which is right only while the call runs. */
const char *things_name(int which);
const unsigned char *things_uname(int which);
const uint8_t *things_data(int *len);
char *things_make_text(const char *text, int times);
void things_free(void *p);
int things_same_text(const char *a, const char *b);
int things_sum_bytes(const void *data, size_t len);
int things_sum_uchars(const unsigned char *data, size_t len);

/* ---- Pointers ---- */

typedef struct things_box things_box;
typedef struct things_lid things_lid;
typedef void (*things_done_fn)(void *);

int things_open(const char *name, int value, things_box **out);
int things_value(const things_box *box);
void things_set(things_box *box, int value);
const char *things_box_name(things_box *box);
int things_close(things_box *box);
int things_open_boxes(void);
things_lid *things_find_lid(things_box *box);
void *things_any(things_box *box);
int things_done(things_box *box, things_done_fn done);

/* ---- Results through a pointer ---- */

bool things_size(int *w, int *h);
void things_all(int8_t *a, uint16_t *b, int64_t *c, float *d, double *e, bool *f, uint64_t *g);
void things_double(int *v);
void things_tail(const char *text, const char **tail);
void things_fill(int32_t *list, size_t len);
int64_t things_total(const int32_t *list, size_t len);
double things_average(const double *list, int len);
/* Counts with the address that it got first, as zlib does. */
int things_same_place(int *place);

/* ---- Structs ---- */

typedef struct things_point {
    float x;
    float y;
} things_point;

typedef struct things_rect {
    things_point at;
    int8_t kind;
    double weight;
    bool on;
    things_box *box;
    things_color_t color;
} things_rect;

typedef struct things_key_event {
    uint32_t type;
    uint16_t code;
    bool down;
} things_key_event;

typedef struct things_move_event {
    uint32_t type;
    things_point to;
    const char *who;
} things_move_event;

typedef union things_event {
    uint32_t type;
    things_key_event key;
    things_move_event move;
    uint8_t space[64];
} things_event;

typedef struct things_picture {
    int w;
    int h;
    const uint8_t *pixels;
    struct things_picture *next;
    int sizes[4];
    unsigned odd : 3;
    things_point center;
} things_picture;

typedef struct things_labeled {
    int id;
    char label[12];
    int after;
} things_labeled;

typedef struct things_tight {
    char a;
    int b;
} __attribute__((packed)) things_tight;

/* With parts that have no name. */
typedef struct things_shape {
    int kind;
    union {
        float radius;
        struct {
            float w;
            float h;
        };
    };
    struct {
        int8_t red;
        int8_t green;
    };
} things_shape;

/* What a program may write to. */
typedef struct things_canvas {
    int w;
    uint8_t h;
    bool dirty;
    double scale;
    uint16_t *pixels;
    const uint8_t *palette;
    struct things_canvas *next;
    const char *title;
    void *owner;
    things_point center;
    things_point *corners; /* four */
    things_event event;
    things_shape shape;
    int sizes[4];
} things_canvas;

typedef struct things_canvas_link {
    things_canvas *to;
} things_canvas_link;

float things_area(const things_point *size);
void things_move(things_rect *rect, float dx, float dy);
void things_describe(const things_rect *rect, char *to, size_t len);
void things_make_rect(things_rect *out);
bool things_next_event(things_event *event);
const things_picture *things_picture_of(int size);
float things_sum_points(const things_point *points, int len);
const bool *things_keys(int *len);
int things_label(things_labeled *what);
void things_tighten(things_tight *t);
void things_make_shape(things_shape *out, int kind);
/* Two canvases, the second of which is `next` of the first. The numbers in them are all 0. */
things_canvas *things_new_canvas(int pixels);
void things_free_canvas(things_canvas *canvas);
/* What is in it and in `next`, a line for each. */
const char *things_canvas_text(const things_canvas *canvas, int pixels);

/* ---- Structs by value ---- */

typedef struct things_span {
    double from;
    int64_t steps;
} things_span;

typedef struct things_color {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} things_color;

typedef struct things_matrix {
    float m[4];
} things_matrix;

things_point things_origin(void);
float things_length_of(things_point p);
things_point things_scale(things_point p, float by);
things_span things_later(things_span span, int64_t steps);
things_color things_mix_colors(things_color a, things_color b);
things_matrix things_turn(things_matrix m);
float things_matrix_sum(things_matrix m);
/* More than fits in registers. */
things_rect things_grow(things_rect rect, things_point by);
things_event things_key_of(things_event event, uint16_t code);
double things_spill(things_span a, things_span b, things_span c, things_span d, things_span e,
                    things_span f, int g, things_span h, int i, int j, double k, double l,
                    double m, double n);
/* A struct, and a number through a pointer. */
things_point things_halve(things_point p, int *times);

/* ---- Functions that C calls ---- */

typedef int (*things_step_fn)(int i, void *user);
typedef void (*things_event_fn)(int kind, const char *text);
typedef bool (*things_test_fn)(int8_t a, uint8_t b, int16_t c, uint16_t d, uint32_t e, uint64_t f,
                               int64_t g, float h, double i, bool j, things_box *k);

/* Calls `step` until it returns something other than 0, and returns that. */
int things_each(int times, things_step_fn step, void *user);
void things_sort(int32_t *list, size_t len, int (*order)(const void *a, const void *b));
bool things_test(things_test_fn test, things_box *box);
/* What each returns for `v`, as an int. */
int things_small(int8_t (*a)(int8_t), uint16_t (*b)(uint16_t), bool (*c)(bool), int8_t v);
double things_apply(double (*f)(double), double v);
float things_apply_float(float (*f)(float), float v);
int things_walk(const things_canvas *canvas, void (*visit)(const things_canvas *canvas));

/* Whether `f` returns NULL for `v`. */
bool things_gives_nothing(void *(*f)(int v), int v);
/* Calls what `pick` returns, unless that is NULL. */
bool things_pick(things_event_fn (*pick)(int v), int v);

/* Calls all that were added in things_fire(). One is only added once. */
bool things_on(things_event_fn fn);
bool things_off(things_event_fn fn);
int things_fire(int kind, const char *text);

typedef struct things_handlers {
    void (*start)(int id);
    int (*value)(int id, void *user);
    void *user;
    void (*stop)(void);
} things_handlers;

/* NULL for those that are missing. */
int things_handle(const things_handlers *handlers, int id);
int things_handle_value(things_handlers handlers, int id);
things_handlers *things_new_handlers(void);

/* Calls it in a thread that this makes. */
void things_elsewhere(void (*fn)(void));

/* ---- What Axon cannot call ---- */

int things_log(int (*print)(const char *format, ...));
int things_points(void (*fn)(things_point p));

int things_print(const char *format, ...);
int things_tight_sum(things_tight t);
long double things_long_double(long double v);

static inline int things_inline(int v) {
    return v + 1;
}

#endif
