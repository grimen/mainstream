/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CPU stand-in for libmigraphx_c. Signatures and status/datatype values follow the
 * public MIGraphX C API (docs/research/inference/migraphx.h): every call returns
 * migraphx_status (0 = success), handles are opaque, and each *_create has a
 * matching *_destroy. Programs are identity models: every output is a copy of the
 * first input parameter. See fake_migraphx_c.h for the control block.
 *
 * Build variants:
 *   FAKE_MGX_MINIMAL  no compile_mode setter, input-shape option, shape_create or
 *                     program_run_async (optional symbols an older libmigraphx_c lacks)
 *   FAKE_MGX_NO_INT8  no quantize_int8* (optional)
 *   FAKE_MGX_NO_SAVE  no migraphx_save (a required symbol)
 */
#define _POSIX_C_SOURCE 200809L
#include "fake_migraphx_c.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OK 0
#define BAD_PARAM 1
#define UNKNOWN_TARGET 3
#define UNKNOWN_ERROR 4

__attribute__((visibility("default"))) FakeMgxCtl fake_mgx_ctl;
#define C fake_mgx_ctl

typedef struct Shape {
    int type;
    size_t rank;
    size_t lens[16];
} Shape;

typedef struct Program {
    int n;
    char names[FAKE_MGX_MAX_PARAMS][32];
    Shape shapes[FAKE_MGX_MAX_PARAMS];
    const char *name_ptrs[FAKE_MGX_MAX_PARAMS];
} Program;

typedef struct OnnxOptions {
    size_t default_dim;
    int n;
    char names[16][32];
    Shape shapes[16];
} OnnxOptions;

typedef struct Target {
    char name[8];
} Target;

typedef struct CompileOptions {
    int offload_copy;
} CompileOptions;

typedef struct Argument {
    Shape shape;
    char *buffer;
    char *owned;
} Argument;

typedef struct Parameters {
    int n;
    char names[32][32];
    const Argument *args[32];
} Parameters;

typedef struct Results {
    size_t n;
    Argument args[FAKE_MGX_MAX_OUTPUTS];
} Results;

typedef struct ParameterShapes {
    Program *prog;
} ParameterShapes;

static size_t elem_size(int type)
{
    switch (type) {
        case FAKE_MGX_HALF:
            return 2;
        case FAKE_MGX_DOUBLE:
        case FAKE_MGX_INT64:
            return 8;
        case FAKE_MGX_UINT8:
        case FAKE_MGX_INT8:
            return 1;
        default:
            return 4;
    }
}

static size_t shape_bytes(const Shape *s)
{
    size_t n = elem_size(s->type);
    for (size_t i = 0; i < s->rank; i++)
        n *= s->lens[i];
    return n;
}

/* ---- onnx options / parse ------------------------------------------------ */
int migraphx_onnx_options_create(void **out)
{
    if (C.fail_onnx_options)
        return UNKNOWN_ERROR;
    *out = calloc(1, sizeof(OnnxOptions));
    C.live_onnx_options++;
    return OK;
}

int migraphx_onnx_options_destroy(void *o)
{
    if (o)
        C.live_onnx_options--;
    free(o);
    return OK;
}

int migraphx_onnx_options_set_default_dim_value(void *o, size_t value)
{
    ((OnnxOptions *)o)->default_dim = value;
    C.default_dim = value;
    return OK;
}

#ifndef FAKE_MGX_MINIMAL
int migraphx_onnx_options_set_input_parameter_shape(void *o, const char *name, size_t *dims,
                                                    size_t n)
{
    OnnxOptions *opts = o;
    if (!name || !dims || n == 0 || n > 8 || opts->n >= 16)
        return BAD_PARAM;
    snprintf(opts->names[opts->n], sizeof opts->names[0], "%s", name);
    opts->shapes[opts->n].type = FAKE_MGX_FLOAT;
    opts->shapes[opts->n].rank = n;
    memcpy(opts->shapes[opts->n].lens, dims, n * sizeof *dims);
    opts->n++;
    if (C.n_input_shapes < 16) {
        snprintf(C.input_shape_names[C.n_input_shapes], sizeof C.input_shape_names[0], "%s", name);
        C.input_shape_rank[C.n_input_shapes] = n;
        memcpy(C.input_shape_dims[C.n_input_shapes], dims, n * sizeof *dims);
        C.n_input_shapes++;
    }
    return OK;
}
#endif

static Program *program_new(void)
{
    Program *p = calloc(1, sizeof *p);
    C.live_programs++;
    return p;
}

int migraphx_parse_onnx(void **out, const char *path, void *o)
{
    OnnxOptions *opts = o;
    C.parse_calls++;
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f || C.fail_parse || (C.fail_parse_at && C.parse_calls == C.fail_parse_at)) {
        if (f)
            fclose(f);
        return BAD_PARAM;
    }
    fclose(f);
    Program *p = program_new();
    p->n = C.n_params;
    for (int i = 0; i < p->n; i++) {
        snprintf(p->names[i], sizeof p->names[i], "%s", C.param_names[i]);
        p->name_ptrs[i] = p->names[i];
        Shape *s = &p->shapes[i];
        s->type = C.param_type[i] ? C.param_type[i] : FAKE_MGX_FLOAT;
        s->rank = C.param_rank[i];
        for (size_t d = 0; d < s->rank; d++)
            s->lens[d] = C.param_dims[i][d] ? C.param_dims[i][d] : opts->default_dim;
        for (int k = 0; !C.ignore_input_shapes && k < opts->n; k++) {
            if (strcmp(opts->names[k], p->names[i]) == 0) {
                s->rank = opts->shapes[k].rank;
                memcpy(s->lens, opts->shapes[k].lens, sizeof s->lens);
            }
        }
    }
    *out = p;
    return OK;
}

int migraphx_program_destroy(void *p)
{
    if (p)
        C.live_programs--;
    free(p);
    return OK;
}

/* ---- quantization -------------------------------------------------------- */
int migraphx_quantize_fp16(void *p)
{
    (void)p;
    C.fp16_calls++;
    return C.fail_fp16 ? UNKNOWN_ERROR : OK;
}

#ifndef FAKE_MGX_NO_INT8
typedef struct Int8Options {
    int ops;
} Int8Options;

int migraphx_quantize_int8_options_create(void **out)
{
    if (C.fail_int8_options)
        return UNKNOWN_ERROR;
    *out = calloc(1, sizeof(Int8Options));
    C.live_int8_options++;
    return OK;
}

int migraphx_quantize_int8_options_destroy(void *o)
{
    if (o)
        C.live_int8_options--;
    free(o);
    return OK;
}

int migraphx_quantize_int8_options_add_op_name(void *o, const char *name)
{
    (void)o;
    if (name && name[0])
        C.int8_op_names++;
    return OK;
}

int migraphx_quantize_int8_options_add_calibration_data(void *o, void *params)
{
    (void)o;
    Parameters *ps = params;
    if (C.fail_add_calibration || !ps || ps->n < 1)
        return BAD_PARAM;
    if (C.calib_samples < FAKE_MGX_MAX_SAMPLES) {
        snprintf(C.calib_names[C.calib_samples], sizeof C.calib_names[0], "%s", ps->names[0]);
        C.calib_first[C.calib_samples] = *(const float *)ps->args[0]->buffer;
    }
    C.calib_samples++;
    return OK;
}

int migraphx_quantize_int8(void *p, void *t, void *o)
{
    (void)p;
    (void)t;
    (void)o;
    C.int8_calls++;
    return C.fail_quantize_int8 ? UNKNOWN_ERROR : OK;
}
#endif

/* ---- compile -------------------------------------------------------------- */
int migraphx_compile_options_create(void **out)
{
    if (C.fail_compile_options)
        return UNKNOWN_ERROR;
    *out = calloc(1, sizeof(CompileOptions));
    C.live_compile_options++;
    return OK;
}

int migraphx_compile_options_destroy(void *o)
{
    if (o)
        C.live_compile_options--;
    free(o);
    return OK;
}

int migraphx_compile_options_set_offload_copy(void *o, bool value)
{
    ((CompileOptions *)o)->offload_copy = value ? 1 : 0;
    return OK;
}

#ifndef FAKE_MGX_MINIMAL
int migraphx_compile_options_set_compile_mode(void *o, int8_t value)
{
    (void)o;
    C.compile_mode = value;
    C.compile_mode_set = 1;
    return OK;
}
#endif

int migraphx_target_create(void **out, const char *name)
{
    if (!name || (strcmp(name, "gpu") != 0 && strcmp(name, "ref") != 0))
        return UNKNOWN_TARGET;
    if ((strcmp(name, "gpu") == 0 && C.fail_gpu_target) ||
        (strcmp(name, "ref") == 0 && C.fail_ref_target))
        return UNKNOWN_TARGET;
    Target *t = calloc(1, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    *out = t;
    C.live_targets++;
    return OK;
}

int migraphx_target_destroy(void *t)
{
    if (t)
        C.live_targets--;
    free(t);
    return OK;
}

int migraphx_program_compile(void *p, void *t, void *o)
{
    Target *tgt = t;
    C.compile_calls++;
    if ((strcmp(tgt->name, "gpu") == 0 && C.fail_gpu_compile) ||
        (strcmp(tgt->name, "ref") == 0 && C.fail_ref_compile))
        return UNKNOWN_ERROR;
    snprintf(C.last_target, sizeof C.last_target, "%s", tgt->name);
    C.offload_copy = ((CompileOptions *)o)->offload_copy;
    Program *prog = p;
    C.compiled_rank = prog->n > 0 ? prog->shapes[0].rank : 0;
    if (prog->n > 0)
        memcpy(C.compiled_dims, prog->shapes[0].lens, sizeof C.compiled_dims);
    return OK;
}

/* ---- save / load ---------------------------------------------------------- */
int migraphx_file_options_create(void **out)
{
    if (C.fail_file_options)
        return UNKNOWN_ERROR;
    *out = calloc(1, 1);
    C.live_file_options++;
    return OK;
}

int migraphx_file_options_destroy(void *o)
{
    if (o)
        C.live_file_options--;
    free(o);
    return OK;
}

#ifndef FAKE_MGX_NO_SAVE
int migraphx_save(void *p, const char *path, void *o)
{
    (void)o;
    Program *prog = p;
    C.save_calls++;
    if (C.fail_save)
        return UNKNOWN_ERROR;
    FILE *f = fopen(path, "w");
    if (!f)
        return BAD_PARAM;
    fprintf(f, "fake-mxr %d\n", prog->n);
    for (int i = 0; i < prog->n; i++) {
        fprintf(f, "%s %d %zu", prog->names[i], prog->shapes[i].type, prog->shapes[i].rank);
        for (size_t d = 0; d < prog->shapes[i].rank; d++)
            fprintf(f, " %zu", prog->shapes[i].lens[d]);
        fputc('\n', f);
    }
    fclose(f);
    return OK;
}
#endif

int migraphx_load(void **out, const char *path, void *o)
{
    (void)o;
    C.load_calls++;
    if (C.fail_load)
        return UNKNOWN_ERROR;
    FILE *f = fopen(path, "r");
    if (!f)
        return BAD_PARAM;
    Program *p = program_new();
    int ok = fscanf(f, "fake-mxr %d", &p->n) == 1 && p->n >= 0 && p->n <= FAKE_MGX_MAX_PARAMS;
    for (int i = 0; ok && i < p->n; i++) {
        Shape *s = &p->shapes[i];
        ok = fscanf(f, "%31s %d %zu", p->names[i], &s->type, &s->rank) == 3 && s->rank <= 8;
        for (size_t d = 0; ok && d < s->rank; d++)
            ok = fscanf(f, "%zu", &s->lens[d]) == 1;
        p->name_ptrs[i] = p->names[i];
    }
    fclose(f);
    if (!ok) {
        migraphx_program_destroy(p);
        return BAD_PARAM;
    }
    *out = p;
    return OK;
}

/* ---- parameter metadata ---------------------------------------------------- */
int migraphx_program_get_parameter_shapes(void **out, void *p)
{
    if (C.fail_parameter_shapes)
        return UNKNOWN_ERROR;
    ParameterShapes *ps = calloc(1, sizeof *ps);
    ps->prog = p;
    *out = ps;
    C.live_parameter_shapes++;
    return OK;
}

int migraphx_program_parameter_shapes_destroy(void *ps)
{
    if (ps)
        C.live_parameter_shapes--;
    free(ps);
    return OK;
}

int migraphx_program_parameter_shapes_size(size_t *out, void *ps)
{
    *out = (size_t)((ParameterShapes *)ps)->prog->n;
    return OK;
}

int migraphx_program_parameter_shapes_names(const char **out, void *ps)
{
    Program *p = ((ParameterShapes *)ps)->prog;
    for (int i = 0; i < p->n; i++)
        out[i] = p->name_ptrs[i];
    return OK;
}

int migraphx_program_parameter_shapes_get(const void **out, void *ps, const char *name)
{
    Program *p = ((ParameterShapes *)ps)->prog;
    for (int i = 0; i < p->n; i++) {
        if (strcmp(p->names[i], name) == 0) {
            *out = &p->shapes[i];
            return OK;
        }
    }
    return BAD_PARAM;
}

/* ---- shapes / arguments --------------------------------------------------- */
#ifndef FAKE_MGX_MINIMAL
int migraphx_shape_create(void **out, int type, size_t *lens, size_t n)
{
    C.shape_create_calls++;
    if (C.fail_shape_create ||
        (C.fail_shape_create_at && C.shape_create_calls == C.fail_shape_create_at) || n > 8)
        return BAD_PARAM;
    Shape *s = calloc(1, sizeof *s);
    s->type = type;
    s->rank = n;
    memcpy(s->lens, lens, n * sizeof *lens);
    *out = s;
    C.live_shapes++;
    return OK;
}

int migraphx_shape_destroy(void *s)
{
    if (s)
        C.live_shapes--;
    free(s);
    return OK;
}
#endif

int migraphx_shape_bytes(size_t *out, const void *s)
{
    *out = shape_bytes(s);
    return OK;
}

int migraphx_shape_type(int *out, const void *s)
{
    if (C.fail_shape_type)
        return UNKNOWN_ERROR;
    *out = ((const Shape *)s)->type;
    return OK;
}

int migraphx_shape_lengths(const size_t **out, size_t *n, const void *s)
{
    if (C.fail_shape_lengths)
        return UNKNOWN_ERROR;
    *out = ((const Shape *)s)->lens;
    *n = ((const Shape *)s)->rank;
    return OK;
}

int migraphx_argument_create(void **out, const void *shape, void *buffer)
{
    C.argument_create_calls++;
    if (C.fail_argument_create ||
        (C.fail_argument_create_at && C.argument_create_calls == C.fail_argument_create_at))
        return BAD_PARAM;
    Argument *a = calloc(1, sizeof *a);
    a->shape = *(const Shape *)shape;
    a->buffer = buffer;
    *out = a;
    C.live_arguments++;
    return OK;
}

int migraphx_argument_destroy(void *a)
{
    if (a)
        C.live_arguments--;
    free(a);
    return OK;
}

int migraphx_argument_buffer(char **out, const void *a)
{
    *out = ((const Argument *)a)->buffer;
    return OK;
}

int migraphx_argument_shape(const void **out, const void *a)
{
    *out = &((const Argument *)a)->shape;
    return OK;
}

/* ---- parameters / run ----------------------------------------------------- */
int migraphx_program_parameters_create(void **out)
{
    if (C.fail_params_create)
        return UNKNOWN_ERROR;
    *out = calloc(1, sizeof(Parameters));
    C.live_parameters++;
    return OK;
}

int migraphx_program_parameters_destroy(void *ps)
{
    if (ps)
        C.live_parameters--;
    free(ps);
    return OK;
}

int migraphx_program_parameters_add(void *params, const char *name, const void *arg)
{
    Parameters *ps = params;
    if (C.fail_params_add || !name || !arg)
        return BAD_PARAM;
    for (int i = 0; i < ps->n; i++) {
        if (strcmp(ps->names[i], name) == 0) {
            ps->args[i] = arg;
            return OK;
        }
    }
    if (ps->n >= 32)
        return BAD_PARAM;
    snprintf(ps->names[ps->n], sizeof ps->names[0], "%s", name);
    ps->args[ps->n++] = arg;
    return OK;
}

int migraphx_program_run(void **out, void *p, void *params)
{
    Program *prog = p;
    Parameters *ps = params;
    C.run_calls++;
    if (C.fail_run || prog->n < 1)
        return UNKNOWN_ERROR;
    const Argument *first = NULL;
    for (int i = 0; i < prog->n; i++) {
        const Argument *a = NULL;
        for (int k = 0; k < ps->n; k++)
            if (strcmp(ps->names[k], prog->names[i]) == 0)
                a = ps->args[k];
        if (!a || shape_bytes(&a->shape) != shape_bytes(&prog->shapes[i]))
            return BAD_PARAM;
        if (i == 0)
            first = a;
    }
    C.run_first = *(const float *)first->buffer;
    Results *r = calloc(1, sizeof *r);
    r->n = C.n_outputs > 0 ? (size_t)C.n_outputs : 1;
    for (size_t k = 0; k < r->n; k++) {
        Argument *o = &r->args[k];
        o->shape = prog->shapes[0];
        if (C.output_rank > 0 && C.output_rank <= 16) {
            for (size_t d = o->shape.rank; d < (size_t)C.output_rank; d++)
                o->shape.lens[d] = 1;
            o->shape.rank = (size_t)C.output_rank;
        }
        o->shape.type = C.output_type[k] ? C.output_type[k] : FAKE_MGX_FLOAT;
        size_t bytes = shape_bytes(&o->shape);
        o->owned = calloc(1, bytes);
        if (o->shape.type == FAKE_MGX_FLOAT)
            memcpy(o->owned, first->buffer, bytes);
        o->buffer = o->owned;
    }
    *out = r;
    C.live_results++;
    return OK;
}

#ifndef FAKE_MGX_MINIMAL
/* The stand-in has no device queue: an asynchronous run completes before it returns. */
int migraphx_program_run_async(void **out, void *p, void *params, void *stream, const char *name)
{
    (void)stream;
    (void)name;
    C.run_async_calls++;
    return migraphx_program_run(out, p, params);
}
#endif

int migraphx_arguments_destroy(void *r)
{
    Results *res = r;
    if (!res)
        return OK;
    for (size_t k = 0; k < res->n; k++)
        free(res->args[k].owned);
    free(res);
    C.live_results--;
    return OK;
}

int migraphx_arguments_size(size_t *out, void *r)
{
    *out = ((Results *)r)->n;
    return OK;
}

int migraphx_arguments_get(const void **out, void *r, size_t i)
{
    Results *res = r;
    if (i >= res->n)
        return BAD_PARAM;
    *out = &res->args[i];
    return OK;
}
