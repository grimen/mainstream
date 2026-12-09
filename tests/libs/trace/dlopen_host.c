/* SPDX-License-Identifier: Apache-2.0 */
/* A host built without instrumentation and without the trace library, like gst-launch-1.0 or
 * python. It loads the instrumented object named on the command line the way they load plugins
 * and extension modules; with no argument it runs no instrumented code at all. */
#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char **argv)
{
    if (argc < 2)
        return 0;
    void *plugin = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!plugin) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    void (*entry)(void) = (void (*)(void))dlsym(plugin, "plugin_entry");
    if (!entry)
        return 1;
    entry();
    return 0;
}
