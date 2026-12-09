/**
 * @file leakprobe.c
 * @brief The heap gate's negative control: a program that leaks, or that
 * overruns a heap block, on purpose.
 *
 * SPDX-License-Identifier: MIT
 *
 * @details tests/run.sh runs it under the same HEAPCHK options as whoson and
 * requires tests/heapchk.sh to report the leak, and the overrun to end the
 * program with LE's heap-damage abend. A gate that cannot see these would
 * pass whoson for the wrong reason.
 *
 * Usage: leakprobe leak | overrun | clean
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Kept here so the compiler cannot prove the blocks unused. */
static char *volatile sink;

/** @brief Allocate n bytes from a function of the program's own. */
static char *probe_alloc(size_t n) {
    char *p = malloc(n);

    if (p != nullptr)
        memset(p, 'L', n);
    return p;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "clean";

    if (strcmp(mode, "leak") == 0) {
        sink = probe_alloc(48);
        sink = calloc(3, 16);
        sink = nullptr;
    } else if (strcmp(mode, "overrun") == 0) {
        sink = probe_alloc(16);
        /* 16 bytes past the end: over the next block's header. */
        memset(sink, 'O', 32);
        free(sink);
        sink = malloc(16);
        free(sink);
    } else {
        sink = probe_alloc(64);
        free(sink);
    }
    puts("leakprobe: done");
    return 0;
}
