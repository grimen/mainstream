/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Control block of the stand-in libmigraphx_c used by test_provider_raw.c.
 *
 * The stand-in implements a subset of the public MIGraphX C API
 * (docs/research/inference/migraphx.h) on the CPU. The provider loads it through its
 * documented MIGRAPHX_LIB switch. A test describes the "model" (input parameters and
 * outputs), injects API failures, and reads back what the provider asked MIGraphX to
 * do. The live_* counters track every handle the API created and has not destroyed.
 */
#ifndef FAKE_MIGRAPHX_C_H
#define FAKE_MIGRAPHX_C_H

#include <stddef.h>

#define FAKE_MGX_MAX_PARAMS 20
#define FAKE_MGX_MAX_OUTPUTS 10
#define FAKE_MGX_MAX_SAMPLES 64

/* migraphx_shape_datatype_t values from the public header. */
enum {
    FAKE_MGX_HALF = 3,
    FAKE_MGX_FLOAT = 4,
    FAKE_MGX_DOUBLE = 5,
    FAKE_MGX_UINT8 = 6,
    FAKE_MGX_INT8 = 7,
    FAKE_MGX_INT32 = 10,
    FAKE_MGX_INT64 = 11,
};

typedef struct FakeMgxCtl {
    /* Model description. A zero dimension is dynamic: parse_onnx replaces it with
     * the default_dim_value option, as MIGraphX does. */
    int n_params;
    char param_names[FAKE_MGX_MAX_PARAMS][32];
    size_t param_rank[FAKE_MGX_MAX_PARAMS];
    size_t param_dims[FAKE_MGX_MAX_PARAMS][8];
    int param_type[FAKE_MGX_MAX_PARAMS]; /* 0 = float */
    int n_outputs;                       /* 0 = one output */
    int output_rank; /* 0 = the first parameter's rank; otherwise outputs gain unit dims */
    int output_type[FAKE_MGX_MAX_OUTPUTS];

    /* Failure injection: a non-zero field makes that call fail. */
    int fail_onnx_options, fail_parse, fail_fp16, fail_compile_options, fail_gpu_target,
        fail_ref_target, fail_gpu_compile, fail_ref_compile, fail_int8_options, fail_quantize_int8,
        fail_shape_create, fail_argument_create, fail_params_create, fail_params_add,
        fail_add_calibration, fail_file_options, fail_save, fail_load, fail_parameter_shapes,
        fail_run, fail_shape_type, fail_shape_lengths;
    /* Fail the Nth successful-so-far shape_create / argument_create (1-based); 0 = never. */
    int fail_shape_create_at, fail_argument_create_at;
    int fail_parse_at;       /* fail only this parse call (1-based) */
    int ignore_input_shapes; /* parse keeps the declared shapes (a baked-in batch) */

    /* Observations. */
    int parse_calls, compile_calls, save_calls, load_calls, run_calls, fp16_calls, int8_calls,
        argument_create_calls, shape_create_calls, run_async_calls;
    size_t default_dim;
    int n_input_shapes;
    char input_shape_names[16][32];
    size_t input_shape_rank[16];
    size_t input_shape_dims[16][8];
    size_t compiled_dims[8]; /* first parameter after the last successful compile */
    size_t compiled_rank;
    int offload_copy;
    int compile_mode;
    int compile_mode_set;
    char last_target[8];
    int int8_op_names;
    int calib_samples;
    char calib_names[FAKE_MGX_MAX_SAMPLES][32];
    float calib_first[FAKE_MGX_MAX_SAMPLES];
    float run_first;

    /* Handles created and not yet destroyed. */
    long live_programs, live_onnx_options, live_compile_options, live_targets, live_file_options,
        live_int8_options, live_shapes, live_arguments, live_parameters, live_parameter_shapes,
        live_results;
} FakeMgxCtl;

#endif
