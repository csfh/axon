/*
 * tests/c/things.c - See things.h.
 */

#include "things.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct things_box {
    char *name;
    int value;
};

int things_counter = 1;
static int calls = 0;
/* Tasks open boxes at the same time. */
static _Atomic int open_boxes = 0;

int things_add(int a, int b) { return a + b; }
int8_t things_i8(int8_t v) { return v; }
int16_t things_i16(int16_t v) { return v; }
int32_t things_i32(int32_t v) { return v; }
int64_t things_i64(int64_t v) { return v; }
uint8_t things_ui8(uint8_t v) { return v; }
uint16_t things_ui16(uint16_t v) { return v; }
uint32_t things_ui32(uint32_t v) { return v; }
uint64_t things_ui64(uint64_t v) { return v; }
float things_f32(float v) { return v; }
double things_f64(double v) { return v; }
bool things_not(bool v) { return !v; }
char things_char(char v) { return v; }
long things_long(long v) { return v; }

things_color_t things_next_color(things_color_t color) {
    return color == THINGS_CYAN ? THINGS_PINK : THINGS_CYAN;
}

double things_mix(int8_t a, double b, uint16_t c, float d, int64_t e, bool f, uint8_t g, float h,
                  int32_t i, double j, int16_t k, uint64_t l) {
    return a + 2 * b + 3 * c + 4 * d + 5 * (double)e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j +
           11 * k + 12 * (double)l;
}

void things_nothing(void) { calls++; }
int things_calls(void) { return calls; }

size_t things_length(const char *text) { return text == NULL ? 999 : strlen(text); }

const char *things_name(int which) {
    static const char *const NAMES[] = {"zero", "", "größe"};
    return which < 0 || which > 2 ? NULL : NAMES[which];
}

const unsigned char *things_uname(int which) {
    return (const unsigned char *)things_name(which);
}

const uint8_t *things_data(int *len) {
    static const uint8_t DATA[] = {1, 0, 255, 7};
    *len = 4;
    return DATA;
}

char *things_make_text(const char *text, int times) {
    size_t len = strlen(text);
    char *made = malloc(len * (size_t)times + 1);
    for (int i = 0; i < times; i++) {
        memcpy(made + len * (size_t)i, text, len);
    }
    made[len * (size_t)times] = '\0';
    return made;
}

void things_free(void *p) { free(p); }
int things_same_text(const char *a, const char *b) { return strcmp(a, b) == 0; }

int things_sum_bytes(const void *data, size_t len) {
    return things_sum_uchars(data, len);
}

int things_sum_uchars(const unsigned char *data, size_t len) {
    int sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum += data[i];
    }
    return sum;
}

int things_open(const char *name, int value, things_box **out) {
    if (name[0] == '\0') {
        *out = NULL;
        return 1;
    }
    things_box *box = malloc(sizeof *box);
    box->name = things_make_text(name, 1);
    box->value = value;
    *out = box;
    open_boxes++;
    return THINGS_OK;
}

int things_value(const things_box *box) { return box == NULL ? -1 : box->value; }
void things_set(things_box *box, int value) { box->value = value; }
const char *things_box_name(things_box *box) { return box == NULL ? NULL : box->name; }

int things_close(things_box *box) {
    if (box != NULL) {
        free(box->name);
        free(box);
        open_boxes--;
    }
    return THINGS_OK;
}

int things_open_boxes(void) { return open_boxes; }
things_lid *things_find_lid(things_box *box) { return (things_lid *)box; }
void *things_any(things_box *box) { return box; }

int things_done(things_box *box, things_done_fn done) {
    (void)box;
    return done == THINGS_KEEP ? 0 : done == THINGS_COPY ? -1 : 1;
}

bool things_size(int *w, int *h) {
    if (w != NULL) {
        *w = 640;
    }
    if (h != NULL) {
        *h = 480;
    }
    return true;
}

void things_all(int8_t *a, uint16_t *b, int64_t *c, float *d, double *e, bool *f, uint64_t *g) {
    *a = -8;
    *b = 65535;
    *c = INT64_MIN;
    *d = 1.5f;
    *e = 0.1;
    *f = true;
    *g = UINT64_MAX;
}

void things_double(int *v) { *v *= 2; }
void things_tail(const char *text, const char **tail) { *tail = strchr(text, ' '); }

void things_fill(int32_t *list, size_t len) {
    for (size_t i = 0; i < len; i++) {
        list[i] = (int32_t)(i * i);
    }
}

int64_t things_total(const int32_t *list, size_t len) {
    int64_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum += list[i];
    }
    return sum;
}

double things_average(const double *list, int len) {
    double sum = 0;
    for (int i = 0; i < len; i++) {
        sum += list[i];
    }
    return len == 0 ? 0 : sum / len;
}

int things_same_place(int *place) {
    static int *first = NULL;
    first = *place == 0 ? place : first;
    *place += place == first ? 1 : 100;
    return *place;
}

float things_area(const things_point *size) { return size == NULL ? -1 : size->x * size->y; }

void things_move(things_rect *rect, float dx, float dy) {
    rect->at.x += dx;
    rect->at.y += dy;
}

void things_describe(const things_rect *rect, char *to, size_t len) {
    snprintf(to, len, "%g %g %d %g %d %d %d", (double)rect->at.x, (double)rect->at.y, rect->kind,
             rect->weight, rect->on, rect->box != NULL, (int)rect->color);
}

void things_make_rect(things_rect *out) {
    *out = (things_rect){
        .at = {1.5f, -2.5f}, .kind = -3, .weight = 0.25, .on = true, .color = THINGS_PINK};
}

bool things_next_event(things_event *event) {
    static int turn = 0;
    memset(event, 0, sizeof *event);
    switch (turn++ % 3) {
    case 0:
        event->key = (things_key_event){.type = 1, .code = 513, .down = true};
        return true;
    case 1:
        event->move = (things_move_event){.type = 2, .to = {3, 4}, .who = "mouse"};
        return true;
    default:
        return false;
    }
}

const things_picture *things_picture_of(int size) {
    static const uint8_t PIXELS[] = {10, 20, 30, 40, 50, 60};
    static things_picture second = {.w = 1, .h = 1, .pixels = PIXELS + 5};
    static things_picture first = {.w = 3,
                                   .h = 2,
                                   .pixels = PIXELS,
                                   .next = &second,
                                   .sizes = {4, 5, 6, 7},
                                   .odd = 5,
                                   .center = {1.5f, 1}};
    return size == 0 ? NULL : &first;
}

float things_sum_points(const things_point *points, int len) {
    float sum = 0;
    for (int i = 0; i < len; i++) {
        sum += points[i].x + 10 * points[i].y;
    }
    return sum;
}

const bool *things_keys(int *len) {
    static const bool KEYS[THINGS_MANY] = {[3] = true, [99] = true};
    if (len != NULL) {
        *len = THINGS_MANY;
    }
    return KEYS;
}

int things_label(things_labeled *what) {
    strcpy(what->label, "abc");
    what->after = what->id + 1;
    return (int)sizeof *what;
}

void things_tighten(things_tight *t) { t->b = 1; }

void things_make_shape(things_shape *out, int kind) {
    *out = (things_shape){.kind = kind, .w = 2, .h = 3.5f, .red = -1, .green = 9};
}

things_canvas *things_new_canvas(int pixels) {
    things_canvas *both = calloc(2, sizeof *both);
    for (int i = 0; i < 2; i++) {
        both[i].pixels = calloc((size_t)pixels, sizeof *both[i].pixels);
        both[i].corners = calloc(4, sizeof *both[i].corners);
    }
    both[0].next = &both[1];
    return both;
}

void things_free_canvas(things_canvas *canvas) {
    for (int i = 0; i < 2; i++) {
        free(canvas[i].pixels);
        free(canvas[i].corners);
    }
    free(canvas);
}

const char *things_canvas_text(const things_canvas *canvas, int pixels) {
    static char text[1024];
    char *out = text;
    const things_canvas *c = canvas;
    for (int n = 0; n < 2 && c != NULL; n++, c = c->next) {
        out += sprintf(out, "%d %d %d %g |", c->w, c->h, c->dirty, c->scale);
        for (int i = 0; i < pixels; i++) {
            out += sprintf(out, " %d", c->pixels[i]);
        }
        out += sprintf(out, " | %s %s %s | %g %g |", c->palette == NULL ? "-" : "palette",
               c->title == NULL ? "-" : c->title, c->owner == NULL ? "-" : "owner", c->center.x,
               c->center.y);
        for (int i = 0; i < 4; i++) {
            out += sprintf(out, " %g,%g", c->corners[i].x, c->corners[i].y);
        }
        out += sprintf(out, " | %u %d", c->event.key.type, c->event.key.code);
        out += sprintf(out, " | %d %g %g %d %d | %d\n",
               c->shape.kind, c->shape.w, c->shape.h, c->shape.red, c->shape.green, c->sizes[0]);
    }
    return text;
}

int things_print(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vprintf(format, ap);
    va_end(ap);
    return n;
}

int things_tight_sum(things_tight t) { return t.a + t.b; }

things_point things_origin(void) { return (things_point){0.5f, -1}; }
float things_length_of(things_point p) { return p.x + p.y; }
things_point things_scale(things_point p, float by) {
    return (things_point){p.x * by, p.y * by};
}
things_span things_later(things_span span, int64_t steps) {
    return (things_span){span.from + (double)steps, span.steps - steps};
}
things_color things_mix_colors(things_color a, things_color b) {
    return (things_color){(uint8_t)((a.r + b.r) / 2), (uint8_t)((a.g + b.g) / 2),
                          (uint8_t)((a.b + b.b) / 2), a.a};
}
things_matrix things_turn(things_matrix m) {
    return (things_matrix){{m.m[1] + 1, m.m[2] + 2, m.m[3] + 3, m.m[0] + 4}};
}
float things_matrix_sum(things_matrix m) {
    return m.m[0] + 10 * m.m[1] + 100 * m.m[2] + 1000 * m.m[3];
}
things_rect things_grow(things_rect rect, things_point by) {
    rect.at.x += by.x;
    rect.at.y += by.y;
    rect.weight *= 2;
    rect.on = !rect.on;
    rect.color = THINGS_PINK;
    return rect;
}
things_event things_key_of(things_event event, uint16_t code) {
    things_event key = {.key = {.type = event.type + 1, .code = code, .down = true}};
    return key;
}
double things_spill(things_span a, things_span b, things_span c, things_span d, things_span e,
                    things_span f, int g, things_span h, int i, int j, double k, double l,
                    double m, double n) {
    things_span all[] = {a, b, c, d, e, f, h};
    double sum = g + 10.0 * i + 100.0 * j + k + 2 * l + 3 * m + 4 * n;
    for (int at = 0; at < 7; at++) {
        sum = sum * 3 + all[at].from + (double)all[at].steps;
    }
    return sum;
}
things_point things_halve(things_point p, int *times) {
    *times += 1;
    return (things_point){p.x / 2, p.y / 2};
}
long double things_long_double(long double v) { return v; }

int things_each(int times, things_step_fn step, void *user) {
    int stopped = 0;
    for (int i = 0; i < times && stopped == 0; i++) {
        stopped = step(i, user);
    }
    return stopped;
}
void things_sort(int32_t *list, size_t len, int (*order)(const void *a, const void *b)) {
    qsort(list, len, sizeof *list, order);
}
bool things_test(things_test_fn test, things_box *box) {
    return test(-8, 200, -16000, 60000, 4000000000u, 1ull << 63, -5, 0.5f, 0.25, true, box);
}
int things_small(int8_t (*a)(int8_t), uint16_t (*b)(uint16_t), bool (*c)(bool), int8_t v) {
    return a(v) * 1000000 + b((uint16_t)v) * 10 + c(v < 0);
}
double things_apply(double (*f)(double), double v) { return f(v); }
float things_apply_float(float (*f)(float), float v) { return f(v); }
int things_walk(const things_canvas *canvas, void (*visit)(const things_canvas *canvas)) {
    int n = 0;
    for (; canvas != NULL; canvas = canvas->next, n++) {
        visit(canvas);
    }
    return n;
}

bool things_gives_nothing(void *(*f)(int v), int v) { return f(v) == NULL; }
bool things_pick(things_event_fn (*pick)(int v), int v) {
    things_event_fn fn = pick(v);
    if (fn != NULL) {
        fn(v, "picked");
    }
    return fn != NULL;
}

static things_event_fn added[16];
static int nadded = 0;

bool things_on(things_event_fn fn) {
    for (int i = 0; i < nadded; i++) {
        if (added[i] == fn) {
            return false;
        }
    }
    added[nadded++] = fn;
    return true;
}
bool things_off(things_event_fn fn) {
    for (int i = 0; i < nadded; i++) {
        if (added[i] == fn) {
            added[i] = added[--nadded];
            return true;
        }
    }
    return false;
}
int things_fire(int kind, const char *text) {
    for (int i = 0; i < nadded; i++) {
        added[i](kind, text);
    }
    return nadded;
}

int things_handle(const things_handlers *handlers, int id) {
    return things_handle_value(*handlers, id);
}
int things_handle_value(things_handlers handlers, int id) {
    if (handlers.start != NULL) {
        handlers.start(id);
    }
    int value = handlers.value != NULL ? handlers.value(id, handlers.user) : -1;
    if (handlers.stop != NULL) {
        handlers.stop();
    }
    return value;
}
things_handlers *things_new_handlers(void) { return calloc(1, sizeof(things_handlers)); }

static void *run_elsewhere(void *fn) {
    void (*call)(void) = NULL;
    memcpy(&call, fn, sizeof call);
    call();
    return NULL;
}
void things_elsewhere(void (*fn)(void)) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, run_elsewhere, &fn) == 0) {
        pthread_join(thread, NULL);
    }
}
int things_log(int (*print)(const char *format, ...)) { return print("x"); }
int things_points(void (*fn)(things_point p)) {
    fn((things_point){1, 2});
    return 1;
}
