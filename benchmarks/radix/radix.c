#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t *new_array(size_t n) {
    int64_t *out = malloc(n * sizeof *out);
    if (out == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    return out;
}

static int64_t *radix_sort(const int64_t *xs, size_t n) {
    int64_t *from = new_array(n);
    int64_t *to = new_array(n);
    memcpy(from, xs, n * sizeof *from);
    for (int shift = 0; shift < 32; shift += 8) {
        int64_t at[256] = {0};
        for (size_t i = 0; i < n; i++) {
            at[(from[i] >> shift) & 255]++;
        }
        int64_t sum = 0;
        for (int i = 0; i < 256; i++) {
            int64_t count = at[i];
            at[i] = sum;
            sum += count;
        }
        for (size_t i = 0; i < n; i++) {
            to[at[(from[i] >> shift) & 255]++] = from[i];
        }
        int64_t *done = to;
        to = from;
        from = done;
    }
    free(to);
    return from;
}

int main(void) {
    const int64_t n = 200000;
    const int64_t rounds = 10;
    int64_t *data = new_array((size_t)n);
    int64_t state = 1;
    for (int64_t i = 0; i < n; i++) {
        state = (state * 48271) % 2147483647;
        data[i] = state;
    }

    int64_t check = 0;
    for (int64_t round = 0; round < rounds; round++) {
        int64_t *sorted = radix_sort(data, (size_t)n);
        check += sorted[round * 19999];
        free(sorted);
    }
    int64_t *sorted = radix_sort(data, (size_t)n);
    printf("radix(%" PRId64 "): first=%" PRId64 " mid=%" PRId64 " last=%" PRId64 " check=%" PRId64
           "\n",
           n, sorted[0], sorted[n / 2], sorted[n - 1], check);
    free(sorted);
    free(data);
    return 0;
}
