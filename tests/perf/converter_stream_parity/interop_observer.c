/* SPDX-License-Identifier: Apache-2.0 */
/* Diagnostic only: reuse the unchanged synchronization observer and add VA waits. */
#include "../provider_pipeline_parity/sync_observer.c"
#include <va/va.h>
static pthread_once_t va_once = PTHREAD_ONCE_INIT;
static VAStatus (*real_va_sync)(VADisplay, VASurfaceID);
static void *va_module;
static void resolve_va(void)
{
    real_va_sync = dlsym(RTLD_NEXT, "vaSyncSurface");
    /* GStreamer can load libva in a local scope, outside RTLD_NEXT's lookup.
     * Resolve its actual export explicitly and retain the loaded provider. */
    if (!real_va_sync) {
        va_module = dlopen("libva.so.2", RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
        if (va_module)
            real_va_sync = dlsym(va_module, "vaSyncSurface");
    }
}
VAStatus vaSyncSurface(VADisplay display, VASurfaceID surface)
{
    pthread_once(&va_once, resolve_va);
    if (!real_va_sync) {
        fputs("OBSERVER_RESOLUTION_ERROR: vaSyncSurface\n", stderr);
        abort();
    }
    uint64_t started = now();
    VAStatus result = real_va_sync(display, surface);
    record(__builtin_return_address(0), "va-surface", now() - started,
           result == VA_STATUS_SUCCESS ? hipSuccess : hipErrorUnknown, 0);
    return result;
}
