/* The backend's entry points. Nothing is drawn yet: init() reports failure so
 * a host falls back to psprecomp's software backend. */

#include "bpr/bpr.h"

static int bpr_init(int width, int height) {
    (void)width; (void)height;
    return -1;
}

static void bpr_shutdown(void) { }

static void bpr_set_target(uint32_t addr, uint32_t stride, int fmt) {
    (void)addr; (void)stride; (void)fmt;
}

static void bpr_draw(int prim, const psp_vertex *v, int count, const psp_draw_state *st) {
    (void)prim; (void)v; (void)count; (void)st;
}

static void bpr_finish(void) { }

static void bpr_present(uint32_t addr, uint32_t stride, int fmt) {
    (void)addr; (void)stride; (void)fmt;
}

static void bpr_vram_access(uint32_t addr, uint32_t size, int write) {
    (void)addr; (void)size; (void)write;
}

const psp_render_backend bpr_backend = {
    "baiser", bpr_init, bpr_shutdown, bpr_set_target, bpr_draw, bpr_finish, bpr_present, bpr_vram_access
};
