/* SPDX-License-Identifier: Apache-2.0 */
#include <dlfcn.h>
#include <stdio.h>

int glue_release(int (*callback)(void *), void *pointer);

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!module)
        return 3;
    void *(*import)(void) = dlsym(module, "owner_import");
    void *(*create_shared)(void) = dlsym(module, "owner_create_shared");
    int (*release)(void *) = dlsym(module, "owner_release");
    int (*callback)(void *) = dlsym(module, "owner_free_callback");
    int (*destroy_calls)(void) = dlsym(module, "owner_destroy_calls");
    int (*frees)(void) = dlsym(module, "owner_frees");
    if (!import || !create_shared || !release || !callback || !destroy_calls || !frees)
        return 4;
    /* An imported surface released by a foreign callback. */
    void *imported = import();
    if (!imported || glue_release(callback, imported) != 0)
        return 5;
    /* A shared surface: the first release is observed, the last is foreign. */
    void *shared = create_shared();
    if (!shared || release(shared) != 0 || glue_release(callback, shared) != 0)
        return 6;
    printf("destroy_calls=%d frees=%d\n", destroy_calls(), frees());
    return destroy_calls() == 3 && frees() == 2 ? 0 : 7;
}
