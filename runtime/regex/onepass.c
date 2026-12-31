/*
 * runtime/regex/onepass.c - Matches a program at one position and records groups, where each byte
 * leaves only one way to go on, as in `(\w+)=(\d+)`.
 *
 * Then a table tells for each place in the program and each class of bytes where to go on, and
 * what to do before: which groups start or end here, and what has to hold here. A row is made
 * when a text first gets there. If it shows that there is more than one way, then the program is
 * none for this file, and vm.c matches it.
 */

#include "regex.h"

#include <stdlib.h>
#include <string.h>

/* An entry of the table: where the next row starts, and above that what is to do first, as a place
 * in `steps`, or 0. */
static constexpr int STEPS_SHIFT = 32;
/* The next row is not made yet, or a match can end there. */
static constexpr uint64_t SPECIAL = 1ull << 63;
static constexpr uint64_t DEAD = UINT64_MAX;

static constexpr uint32_t MAX_ENTRIES = 1u << 17;
static constexpr uint32_t END = UINT32_MAX; /* of a list in `steps` */

/* What can come next at an instruction. */
typedef struct row_t {
    uint32_t pc;
    bool made;
    bool matches; /* a match can end here, */
    bool looks;   /* if these hold, */
    uint32_t steps; /* and then this is to do */
} row_t;

struct rx_onepass_t {
    const rx_prog_t *prog;
    bool failed; /* it is not such a program */
    uint64_t *table;
    row_t *rows;
    uint32_t nrows;
    uint32_t rows_cap;
    uint32_t *row_of; /* of each instruction, from 1 on */
    uint32_t *seen;   /* for each instruction, the last row that got there, from 1 on */
    uint32_t *steps;  /* lists of RX_I_SAVE and RX_I_LOOK */
    uint32_t nsteps;
    uint32_t steps_cap;
    size_t *slots;
    size_t *kept; /* what the slots were at the last match */
};

static void *checked(void *ptr) {
    if (ptr == nullptr) {
        axon_rt_fatal("out of memory");
    }
    return ptr;
}

rx_onepass_t *rx_onepass_new(const rx_prog_t *prog) {
    rx_onepass_t *o = checked(calloc(1, sizeof *o));
    o->prog = prog;
    o->row_of = checked(calloc(prog->ninsts, sizeof *o->row_of));
    o->seen = checked(calloc(prog->ninsts, sizeof *o->seen));
    o->slots = checked(malloc((prog->nslots + 1) * sizeof *o->slots));
    o->kept = checked(malloc((prog->nslots + 1) * sizeof *o->kept));
    o->nsteps = 1; /* 0 is for nothing to do */
    return o;
}

void rx_onepass_free(rx_onepass_t *o) {
    if (o != nullptr) {
        free(o->table);
        free(o->rows);
        free(o->row_of);
        free(o->seen);
        free(o->steps);
        free(o->slots);
        free(o->kept);
        free(o);
    }
}

/* ---- Making the table ---- */

static void add_step(rx_onepass_t *o, uint32_t pc) {
    if (o->nsteps >= o->steps_cap) {
        o->steps_cap = o->steps_cap * 2 + 64;
        o->steps = checked(realloc(o->steps, o->steps_cap * sizeof *o->steps));
    }
    o->steps[o->nsteps++] = pc;
}

/* Where the row for `pc` starts in the table, or will. */
static uint32_t row_for(rx_onepass_t *o, uint32_t pc) {
    uint32_t width = o->prog->nclasses;
    if (o->row_of[pc] == 0) {
        if ((o->nrows + 1) * (uint64_t)width > MAX_ENTRIES) {
            o->failed = true;
            return 0;
        }
        if (o->nrows == o->rows_cap) {
            o->rows_cap = o->rows_cap * 2 + 8;
            o->rows = checked(realloc(o->rows, o->rows_cap * sizeof *o->rows));
            o->table = checked(realloc(o->table,
                                       (size_t)o->rows_cap * width * sizeof *o->table));
        }
        o->rows[o->nrows++] = (row_t){.pc = pc};
        o->row_of[pc] = o->nrows;
    }
    return (o->row_of[pc] - 1) * width;
}

/* A way from the start of a row: where it is, and what was to do so far, the last first. */
typedef struct way_t {
    uint32_t pc;
    uint32_t done; /* a place in `links`, or 0 */
} way_t;
typedef struct link_t {
    uint32_t pc;
    uint32_t before;
} link_t;
static constexpr uint32_t MAX_WAYS = 256;

/* Notes what is to do on a way, in order, and gives where. */
static uint32_t steps_of(rx_onepass_t *o, const link_t *links, uint32_t done, bool *looks) {
    *looks = false;
    if (done == 0) {
        return 0;
    }
    uint32_t n = 0;
    for (uint32_t i = done; i != 0; i = links[i].before) {
        *looks = *looks || o->prog->insts[links[i].pc].op == RX_I_LOOK;
        n++;
    }
    uint32_t start = o->nsteps;
    for (uint32_t i = 0; i < n; i++) {
        add_step(o, 0);
    }
    for (uint32_t i = done; i != 0; i = links[i].before) {
        o->steps[start + --n] = links[i].pc;
    }
    add_step(o, END);
    return start;
}

/* Follows each way from the row's instruction to the bytes it takes, the better ones first. */
static void make_row(rx_onepass_t *o, uint32_t index) {
    const rx_prog_t *p = o->prog;
    size_t row = (size_t)index * p->nclasses;
    for (uint32_t c = 0; c < p->nclasses; c++) {
        o->table[row + c] = DEAD;
    }
    way_t ways[MAX_WAYS + 2];
    link_t links[MAX_WAYS + 1];
    uint32_t nways = 0;
    uint32_t nlinks = 1;
    ways[nways++] = (way_t){.pc = o->rows[index].pc};
    for (uint32_t count = 0; nways > 0 && !o->failed; count++) {
        way_t way = ways[--nways];
        const rx_inst_t *in = &p->insts[way.pc];
        /* Two ways to one place are too many. So is one that counts only if a match fails. */
        if (count == MAX_WAYS || o->seen[way.pc] == index + 1 || o->rows[index].looks) {
            o->failed = true;
            break;
        }
        o->seen[way.pc] = index + 1;
        bool looks = false;
        switch (in->op) {
        case RX_I_SPLIT:
            ways[nways++] = (way_t){.pc = in->a, .done = way.done};
            ways[nways++] = (way_t){.pc = in->next, .done = way.done};
            break;
        case RX_I_SAVE:
        case RX_I_LOOK:
            links[nlinks] = (link_t){.pc = way.pc, .before = way.done};
            ways[nways++] = (way_t){.pc = in->next, .done = nlinks++};
            break;
        case RX_I_BYTE: {
            uint64_t steps = (uint64_t)steps_of(o, links, way.done, &looks) << STEPS_SHIFT;
            for (uint32_t c = 0; c < p->nclasses && !o->failed; c++) {
                uint32_t next = rx_step(p, in, p->samples[c]);
                if (next == UINT32_MAX) {
                    continue;
                }
                if (o->table[row + c] != DEAD) {
                    o->failed = true;
                    break;
                }
                uint64_t to = row_for(o, next);
                o->table[row + c] = SPECIAL | steps | to;
            }
            break;
        }
        case RX_I_MATCH: {
            uint32_t steps = steps_of(o, links, way.done, &looks);
            row_t *r = &o->rows[index];
            r->matches = true;
            r->looks = looks;
            r->steps = steps;
            if (!looks) {
                nways = 0; /* it is better than all other ways */
            }
            break;
        }
        default:
            o->failed = true;
            break;
        }
    }
    o->rows[index].made = true;
}

/* ---- Matching ---- */

/* Does what is to do at a position; false if something does not hold there. */
static bool take_steps(const rx_onepass_t *o, uint32_t steps, const rx_input_t *input, size_t at,
                       size_t *slots) {
    if (steps == 0) {
        return true;
    }
    for (const uint32_t *s = &o->steps[steps]; *s != END; s++) {
        const rx_inst_t *in = &o->prog->insts[*s];
        if (in->op == RX_I_SAVE) {
            if (slots != nullptr) {
                slots[in->a] = at;
            }
        } else if (!rx_look(o->prog, in, input, at)) {
            return false;
        }
    }
    return true;
}

rx_onepass_result_t rx_onepass_match(rx_onepass_t *o, const rx_input_t *in, size_t *slots,
                                     uint32_t nslots, size_t *reached) {
    const rx_prog_t *p = o->prog;
    const uint32_t width = p->nclasses;
    *reached = in->from;
    if (o->failed) {
        return RX_NOT_ONEPASS;
    }
    for (uint32_t i = 0; i < p->nslots; i++) {
        o->slots[i] = RX_NONE;
    }
    size_t at = in->from;
    bool found = false; /* a match so far: its row, its end, and whether slots changed after it */
    uint32_t match_row = 0;
    size_t match_end = 0;
    bool kept = false;
    uint64_t entry = SPECIAL | row_for(o, p->start);
    size_t from = RX_NONE; /* the entry that led here, to be made simpler */
    while (true) {
        if ((entry & SPECIAL) != 0) {
            uint32_t index = (uint32_t)entry / width;
            if (!o->rows[index].made) {
                make_row(o, index);
                if (o->failed) {
                    return RX_NOT_ONEPASS;
                }
            }
            const row_t *r = &o->rows[index];
            if (!r->matches) {
                if (from != RX_NONE) {
                    o->table[from] &= ~SPECIAL;
                }
            } else if (!r->looks || take_steps(o, r->steps, in, at, nullptr)) {
                found = true;
                match_row = index;
                match_end = at;
                kept = false;
            }
        }
        /* Most bytes only lead from row to row. */
        size_t row = (uint32_t)entry;
        const uint64_t *table = o->table;
        while (at < in->end) {
            from = row + p->classes[in->text[at]];
            entry = table[from];
            if (entry >> STEPS_SHIFT != 0) {
                break;
            }
            row = entry;
            at++;
        }
        if (at == in->end || entry == DEAD) {
            break;
        }
        uint32_t steps = (uint32_t)(entry >> STEPS_SHIFT) & ~(1u << 31);
        if (steps != 0) {
            if (found && !kept) {
                memcpy(o->kept, o->slots, p->nslots * sizeof *o->slots);
                kept = true;
            }
            if (!take_steps(o, steps, in, at, o->slots)) {
                break;
            }
        }
        at++;
    }
    *reached = at;
    if (!found) {
        return RX_NO_MATCH;
    }
    size_t *last = kept ? o->kept : o->slots;
    (void)take_steps(o, o->rows[match_row].steps, in, match_end, last);
    memcpy(slots, last, nslots * sizeof *slots);
    slots[0] = in->from;
    slots[1] = match_end;
    return RX_MATCH;
}
