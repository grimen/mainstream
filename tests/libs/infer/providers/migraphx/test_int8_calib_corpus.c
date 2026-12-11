/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nv_int8_calib_load / nv_int8_calib_free contract (int8_calib.h), derived from the
 * documented text corpus format (int8_calib.c header comment):
 *
 *   mainstream-int8-calib 1
 *   name <input>
 *   shape <d0> <d1> ...
 *   samples <N>
 *   <N lines of numel float32 values>
 *
 * The header documents: 0 = ok; err may be NULL; missing, empty and malformed files
 * are rejected; TensorRT calibration caches are rejected. Bounds asserted here are the
 * ones int8_calib.h exposes (NV_INT8_CALIB_MAX_DIM, NV_INT8_CALIB_NAME); 64 samples
 * (the provider's calibration slots) load. Oversized inputs must be rejected, not
 * allocated; the exact limits are not asserted.
 */
#define _POSIX_C_SOURCE 200809L
#include "int8_calib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (m));                          \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static char g_dir[64];
static char g_path[256];

static void put(const char *text)
{
    FILE *f = fopen(g_path, "wb");
    CHECK(f != NULL, "open corpus");
    if (!f)
        return;
    fputs(text, f);
    fclose(f);
}

/* Loads g_path; returns the status and leaves the error text in err. */
static int load(NvInt8Calib *c, char *err, size_t n)
{
    memset(c, 0x5a, sizeof *c);
    return nv_int8_calib_load(g_path, c, err, n);
}

static int is_cleared(const NvInt8Calib *c)
{
    return c->data == NULL && c->nsamples == 0 && c->ndim == 0 && c->numel == 0 && c->name[0] == 0;
}

static void expect_reject(const char *text, const char *why)
{
    NvInt8Calib c;
    char err[256] = "";
    put(text);
    CHECK(load(&c, err, sizeof err) != 0, why);
    CHECK(err[0] != 0, "a rejection carries a reason");
    CHECK(is_cleared(&c), "a rejected corpus leaves the output cleared");
    nv_int8_calib_free(&c);
}

static void test_accepts(void)
{
    NvInt8Calib c;
    char err[256] = "stale";

    /* Comments, blank and indented lines, CRLF endings, and no final newline. */
    put("# produced by a calibration export\r\n"
        "\r\n"
        "   mainstream-int8-calib 1\r\n"
        "# header\r\n"
        "  name   input_1:0\r\n"
        "\r\n"
        "shape 1 2  3\r\n"
        "samples 2\r\n"
        "# first sample\r\n"
        "1 2 3 4 5 6\r\n"
        "\r\n"
        "  -1.5e0 0.25 7 8 9 10\r\n"
        "# trailing comment\r\n"
        "   ");
    CHECK(load(&c, err, sizeof err) == 0, "well-formed corpus loads");
    CHECK(err[0] == 0, "success clears the error text");
    CHECK(strcmp(c.name, "input_1:0") == 0, "input name kept verbatim");
    CHECK(c.ndim == 3 && c.shape[0] == 1 && c.shape[1] == 2 && c.shape[2] == 3, "shape");
    CHECK(c.nsamples == 2 && c.numel == 6, "sample count and per-sample size");
    CHECK(c.data && c.data[0] == 1.0f && c.data[5] == 6.0f && c.data[6] == -1.5f &&
              c.data[7] == 0.25f && c.data[11] == 10.0f,
          "samples stored in order as float32");
    unsigned long long d1 = c.digest;
    nv_int8_calib_free(&c);
    CHECK(is_cleared(&c), "free clears the corpus");
    nv_int8_calib_free(&c); /* double free of a cleared corpus is harmless */
    nv_int8_calib_free(NULL);

    /* err may be NULL. */
    put("mainstream-int8-calib 1\nname x\nshape 1\nsamples 1\n0.5\n");
    CHECK(nv_int8_calib_load(g_path, &c, NULL, 0) == 0, "NULL err buffer accepted");
    CHECK(c.nsamples == 1 && c.data && c.data[0] == 0.5f, "single-value corpus");
    CHECK(c.digest != d1, "different corpora have different digests");
    unsigned long long d2 = c.digest;
    nv_int8_calib_free(&c);
    CHECK(nv_int8_calib_load(g_path, &c, err, sizeof err) == 0, "reload");
    CHECK(c.digest == d2, "digest is a function of the file contents");
    nv_int8_calib_free(&c);

    /* Bounds advertised by the header and the calibration limit. */
    put("mainstream-int8-calib 1\nname n\nshape 1 1 1 1 1 1 1 2\nsamples 1\n3 4\n");
    CHECK(load(&c, err, sizeof err) == 0, "NV_INT8_CALIB_MAX_DIM dimensions accepted");
    CHECK(c.ndim == NV_INT8_CALIB_MAX_DIM && c.numel == 2, "8-D shape");
    nv_int8_calib_free(&c);
    char name[NV_INT8_CALIB_NAME];
    memset(name, 'n', sizeof name - 1);
    name[sizeof name - 1] = 0;
    char text[512];
    snprintf(text, sizeof text, "mainstream-int8-calib 1\nname %s\nshape 1\nsamples 1\n1\n", name);
    put(text);
    CHECK(load(&c, err, sizeof err) == 0, "longest representable input name accepted");
    CHECK(strcmp(c.name, name) == 0, "long name kept whole");
    nv_int8_calib_free(&c);
    FILE *f = fopen(g_path, "wb");
    CHECK(f != NULL, "open 64-sample corpus");
    if (f) {
        fputs("mainstream-int8-calib 1\nname s\nshape 1\nsamples 64\n", f);
        for (int i = 0; i < 64; i++)
            fprintf(f, "%d\n", i);
        fclose(f);
    }
    CHECK(load(&c, err, sizeof err) == 0, "64 samples accepted");
    CHECK(c.nsamples == 64 && c.data && c.data[63] == 63.0f, "all 64 samples kept");
    nv_int8_calib_free(&c);
}

static void test_rejects_files(void)
{
    NvInt8Calib c;
    char err[256];
    CHECK(nv_int8_calib_load(NULL, &c, err, sizeof err) != 0 && err[0], "NULL path");
    CHECK(nv_int8_calib_load("", &c, err, sizeof err) != 0 && err[0], "empty path");
    put("mainstream-int8-calib 1\nname x\nshape 1\nsamples 1\n1\n");
    CHECK(nv_int8_calib_load(g_path, NULL, err, sizeof err) != 0, "NULL output");
    char missing[300];
    snprintf(missing, sizeof missing, "%s/absent.txt", g_dir);
    CHECK(nv_int8_calib_load(missing, &c, err, sizeof err) != 0 && err[0], "missing file");
    CHECK(nv_int8_calib_load(missing, &c, NULL, 0) != 0, "missing file with NULL err");
    char tiny[4] = "zzz";
    CHECK(nv_int8_calib_load(missing, &c, tiny, 1) != 0 && tiny[0] == 0,
          "error text is truncated to the caller's buffer");
    CHECK(nv_int8_calib_load(g_dir, &c, err, sizeof err) != 0, "directory is not a corpus");

    /* An over-sized file is rejected without reading it (sparse, 1 GiB). */
    FILE *f = fopen(g_path, "wb");
    CHECK(f != NULL, "open sparse file");
    if (f) {
        CHECK(fseek(f, 1024L * 1024L * 1024L, SEEK_SET) == 0, "seek sparse");
        fputc('\n', f);
        fclose(f);
    }
    CHECK(load(&c, err, sizeof err) != 0 && err[0], "1 GiB file rejected");
    CHECK(is_cleared(&c), "too-large corpus leaves the output cleared");

    expect_reject("", "empty file");
    expect_reject("\n# only comments\n   \n", "comment-only file");
    expect_reject("TRT-8601-EntropyCalibration2\ninput: 3c010a3d\n",
                  "TensorRT calibration cache rejected");
    char err2[256];
    put("TRT-8601-EntropyCalibration2\n");
    CHECK(load(&c, err2, sizeof err2) != 0 && strstr(err2, "TensorRT") != NULL,
          "rejection names TensorRT caches");
    expect_reject("mainstream-int8-calib 2\nname x\nshape 1\nsamples 1\n1\n",
                  "unknown format version");
}

static void test_rejects_header(void)
{
    char name[NV_INT8_CALIB_NAME + 1];
    memset(name, 'n', sizeof name - 1);
    name[sizeof name - 1] = 0;
    char text[512];
    snprintf(text, sizeof text, "mainstream-int8-calib 1\nname %s\nshape 1\nsamples 1\n1\n", name);
    expect_reject(text, "input name longer than NV_INT8_CALIB_NAME-1");
    expect_reject("mainstream-int8-calib 1\nname    \nshape 1\nsamples 1\n1\n", "blank name");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1 0 2\nsamples 1\n1\n", "zero dim");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1 -3\nsamples 1\n1\n", "negative dim");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1 x\nsamples 1\n1\n", "non-numeric dim");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2 3,\nsamples 1\n1\n", "junk after dim");
    expect_reject("mainstream-int8-calib 1\nname x\nshape    \nsamples 1\n1\n", "empty shape");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1 1 1 1 1 1 1 1 1\nsamples 1\n1\n",
                  "more than NV_INT8_CALIB_MAX_DIM dims");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\nsamples 0\n", "zero samples");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\nsamples 100000\n", "huge count");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\nsamples\n1\n", "missing count");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\nsamples two\n1\n", "word count");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\nsamples 1 2\n1\n", "two counts");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\ndtype fp32\nsamples 1\n1\n",
                  "unknown header key");
    expect_reject("mainstream-int8-calib 1\nshape 1\nsamples 1\n1\n", "missing name");
    expect_reject("mainstream-int8-calib 1\nname x\nsamples 1\n1\n", "missing shape");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 1\n", "missing samples line");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 4611686018427387904 4\nsamples 1\n1\n",
                  "shape whose element count overflows");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 65536 65536\nsamples 1\n1\n",
                  "4 Gi-element sample tensor rejected, not allocated");
}

static void test_rejects_samples(void)
{
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2\nsamples 2\n1 2\n", "missing sample");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2\nsamples 2\n1 2\n# c\n\n",
                  "sample count larger than samples present");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 3\nsamples 1\n1 2\n", "short sample");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2\nsamples 1\n1 two\n", "word value");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2\nsamples 1\n1 2 3\n", "extra value");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2\nsamples 1\n1 2\n3 4\n",
                  "more sample lines than declared");
    expect_reject("mainstream-int8-calib 1\nname x\nshape 2\nsamples 1\n1 2\nname y\n",
                  "data after the last sample");
}

/* Failure injection for the loader's stdio and heap calls (linked with --wrap).
 * fail_at[k] = n fails the n-th call of that function after arming; 0 = never. */
enum { W_FSEEK, W_FREAD, W_MALLOC, W_CALLOC, W_N };
static int g_armed, g_calls[W_N], g_fail_at[W_N];
static long g_live; /* heap blocks from the wrapped allocators not yet freed */

static int inject(int k)
{
    return g_armed && ++g_calls[k] == g_fail_at[k];
}

int __real_fseek(FILE *f, long off, int whence);
size_t __real_fread(void *p, size_t size, size_t n, FILE *f);
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t size);
void __real_free(void *p);

int __wrap_fseek(FILE *f, long off, int whence)
{
    return inject(W_FSEEK) ? -1 : __real_fseek(f, off, whence);
}

size_t __wrap_fread(void *p, size_t size, size_t n, FILE *f)
{
    if (inject(W_FREAD))
        return 0;
    return __real_fread(p, size, n, f);
}

void *__wrap_malloc(size_t n)
{
    void *p = inject(W_MALLOC) ? NULL : __real_malloc(n);
    if (p)
        g_live++;
    return p;
}

void *__wrap_calloc(size_t n, size_t size)
{
    void *p = inject(W_CALLOC) ? NULL : __real_calloc(n, size);
    if (p)
        g_live++;
    return p;
}

void __wrap_free(void *p)
{
    if (p)
        g_live--;
    __real_free(p);
}

/* A file that cannot be positioned, read or held in memory is rejected with a
 * reason, leaves the output cleared, and leaks nothing (int8_calib.h: 0 = ok,
 * missing/empty/malformed files are rejected). */
static void test_io_and_memory_failures(void)
{
    put("mainstream-int8-calib 1\nname x\nshape 2\nsamples 1\n1 2\n");
    static const struct {
        int which, at;
        const char *what;
    } cases[] = {
        {W_FSEEK, 1, "seek to the end fails"},
        {W_FSEEK, 2, "seek back to the start fails"},
        {W_FREAD, 1, "read fails"},
        {W_MALLOC, 1, "file buffer not allocated"},
        {W_CALLOC, 1, "sample data not allocated"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        NvInt8Calib c;
        char err[256] = "";
        long live = g_live;
        memset(g_calls, 0, sizeof g_calls);
        memset(g_fail_at, 0, sizeof g_fail_at);
        g_fail_at[cases[i].which] = cases[i].at;
        g_armed = 1;
        int rc = load(&c, err, sizeof err);
        g_armed = 0;
        CHECK(g_calls[cases[i].which] >= cases[i].at, "the failure was injected");
        CHECK(rc != 0, cases[i].what);
        CHECK(err[0] != 0, "the failure carries a reason");
        CHECK(is_cleared(&c), "a failed load leaves the output cleared");
        nv_int8_calib_free(&c);
        CHECK(g_live == live, "a failed load leaks nothing");
    }
    /* The same file loads once nothing fails. */
    NvInt8Calib c;
    char err[256] = "";
    CHECK(load(&c, err, sizeof err) == 0 && c.nsamples == 1, "load without injected failures");
    nv_int8_calib_free(&c);
}

int main(void)
{
    snprintf(g_dir, sizeof g_dir, "/tmp/a4-calib-XXXXXX");
    CHECK(mkdtemp(g_dir) != NULL, "mkdtemp");
    snprintf(g_path, sizeof g_path, "%s/corpus.txt", g_dir);
    test_accepts();
    test_rejects_files();
    test_rejects_header();
    test_rejects_samples();
    test_io_and_memory_failures();
    remove(g_path);
    rmdir(g_dir);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all INT8 calibration corpus tests passed\n");
    return 0;
}
