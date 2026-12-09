/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "nvds_version.h"
int main(void)
{
    unsigned major = 0, minor = 0;
    nvds_version(&major, NULL);
    nvds_version(NULL, &minor);
    nvds_version(NULL, NULL);
    assert(major == NVDS_VERSION_MAJOR && minor == NVDS_VERSION_MINOR);
    FILE *capture = tmpfile();
    assert(capture && !fflush(stdout));
    int saved = dup(STDOUT_FILENO);
    assert(saved >= 0 && dup2(fileno(capture), STDOUT_FILENO) >= 0);
    nvds_version_print();
    assert(!fflush(stdout) && dup2(saved, STDOUT_FILENO) >= 0);
    close(saved);
    rewind(capture);
    char expected[128], actual[128];
    snprintf(expected, sizeof(expected), "DeepStreamSDK %u.%u.%u (Mainstream)\n",
             NVDS_VERSION_MAJOR, NVDS_VERSION_MINOR, NVDS_VERSION_MICRO);
    assert(fgets(actual, sizeof(actual), capture) && !strcmp(actual, expected));
    assert(fgetc(capture) == EOF);
    fclose(capture);
}
