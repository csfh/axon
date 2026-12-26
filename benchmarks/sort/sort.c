#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int compare(const void *pa, const void *pb) {
    int64_t a = *(const int64_t *)pa;
    int64_t b = *(const int64_t *)pb;
    return (a > b) - (a < b);
}

static int64_t *sorted_copy(const int64_t *xs, size_t n) {
    int64_t *out = malloc(n * sizeof *out);
    if (out == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    memcpy(out, xs, n * sizeof *out);
    qsort(out, n, sizeof *out, compare);
    return out;
}

int main(void) {
    const int64_t n = 1000000;
    const int64_t rounds = 5;
    int64_t *data = malloc((size_t)n * sizeof *data);
    if (data == NULL) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }
    int64_t state = 1;
    for (int64_t i = 0; i < n; i++) {
        int64_t high = (state * 48271) % 2147483647;
        state = (high * 48271) % 2147483647;
        data[i] = high * 2097152 + state % 2097152 - 2251799813685248;
    }

    int64_t check = 0;
    for (int64_t round = 0; round < rounds; round++) {
        int64_t *sorted = sorted_copy(data, (size_t)n);
        check += sorted[round * 199999] % 1000003;
        free(sorted);
    }
    int64_t *sorted = sorted_copy(data, (size_t)n);
    printf("sort(%" PRId64 "): first=%" PRId64 " mid=%" PRId64 " last=%" PRId64 " check=%" PRId64
           "\n",
           n, sorted[0], sorted[n / 2], sorted[n - 1], check);
    free(sorted);
    free(data);
    return 0;
}
