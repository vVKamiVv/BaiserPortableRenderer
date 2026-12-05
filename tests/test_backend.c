/* The backend fills psprecomp's interface completely, and until it draws, its
 * init() fails so a host keeps the software backend. */

#include "bpr/bpr.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, msg) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); failures++; } } while (0)

int main(void) {
    const psp_render_backend *b = &bpr_backend;
    CHECK(b->name && strcmp(b->name, "baiser") == 0, "backend name is \"baiser\"");
    CHECK(b->init && b->shutdown && b->set_target && b->draw && b->finish && b->present,
          "every entry point is set");
    CHECK(b->init(480, 272) != 0, "init fails until the backend draws");
    if (failures) { fprintf(stderr, "backend: %d failure(s)\n", failures); return 1; }
    puts("backend: all tests passed");
    return 0;
}
