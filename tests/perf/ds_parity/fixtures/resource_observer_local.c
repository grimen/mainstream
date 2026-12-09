/* SPDX-License-Identifier: Apache-2.0 */
#include <dlfcn.h>
#include <stddef.h>
int main(int argc, char **argv)
{
    if (argc == 3) {
        void *modules[2] = {NULL, NULL}, *pointers[2] = {NULL, NULL};
        int (*release[2])(void *) = {NULL, NULL};
        for (int i = 0; i < 2; i++) {
            modules[i] = dlopen(argv[i + 1], RTLD_NOW | RTLD_LOCAL);
            int (*allocate)(void **, size_t) = modules[i] ? dlsym(modules[i], "hipMalloc") : NULL;
            void *(*callback)(void) = modules[i] ? dlsym(modules[i], "release_callback") : NULL;
            if (!allocate || !callback || allocate(&pointers[i], 64))
                return 4;
            release[i] = callback();
        }
        /* The caller has no HIP dependency. Each callback must retain the
         * allocation's local API implementation, even after another is loaded. */
        for (int i = 0; i < 2; i++) {
            int status = release[i] ? release[i](pointers[i]) : 5;
            if (status)
                return status;
            dlclose(modules[i]);
        }
        return 0;
    }
    if (argc != 2)
        return 2;
    void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    int (*test)(void) = module ? dlsym(module, "local_allocations") : 0;
    int rc = test ? test() : 3;
    if (module)
        dlclose(module);
    return rc;
}
