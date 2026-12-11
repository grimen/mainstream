/* SPDX-License-Identifier: Apache-2.0 */
/* A local surface library shaped like src/libs/surface: NvBufSurfaceDestroy
 * drops one reference, surfaces can be imported without NvBufSurfaceCreate,
 * and a GLib-style free callback tail-calls NvBufSurfaceDestroy. */
#include <stdlib.h>

struct Surface {
    int refs;
};
static int destroy_calls, frees;

int NvBufSurfaceCreate(void **surface, unsigned batch, const void *params)
{
    (void)batch, (void)params;
    struct Surface *s = calloc(1, sizeof *s);
    if (!s)
        return -1;
    s->refs = 1;
    *surface = s;
    return 0;
}
int NvBufSurfaceDestroy(void *surface)
{
    struct Surface *s = surface;
    destroy_calls++;
    if (!s || s->refs <= 0)
        return -1;
    if (--s->refs == 0) {
        free(s);
        frees++;
    }
    return 0;
}
/* Not an observed creation API, like NvBufSurfaceImport. */
void *owner_import(void)
{
    struct Surface *s = calloc(1, sizeof *s);
    if (s)
        s->refs = 1;
    return s;
}
/* Created through the observed API, then shared once more. */
void *owner_create_shared(void)
{
    void *surface = NULL;
    if (NvBufSurfaceCreate(&surface, 1, NULL) != 0)
        return NULL;
    ((struct Surface *)surface)->refs++;
    return surface;
}
/* Releases one reference from inside this library. */
int owner_release(void *surface)
{
    return NvBufSurfaceDestroy(surface);
}
int owner_destroy_calls(void)
{
    return destroy_calls;
}
int owner_frees(void)
{
    return frees;
}
/* The release callback as an optimizing compiler emits it: a tail call, so the
 * observer sees the callback's caller as its return address. */
__asm__(".text\n"
        ".globl owner_free_callback\n"
        ".type owner_free_callback, @function\n"
        "owner_free_callback:\n"
        "    jmp NvBufSurfaceDestroy@PLT\n"
        ".size owner_free_callback, .-owner_free_callback\n");
