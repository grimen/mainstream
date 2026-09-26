/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/* mainstream patch 0003: accept generated clips and observe bin-managed source switches.
 * See patches/0003-dynamicsrcbin-sample.md. */

#include <gst/gst.h>
#include <pthread.h>

/* Function prototypes */
void add_remove_source_test(void *data, gint source_id);
void add_source_test(void *data, gint source_id);

/* Configuration constants */
#define N_CHUNKS 2
#define VIDEO_FILE "/opt/nvidia/deepstream/deepstream/samples/streams/sample_1080p_h264.mp4"

/**
 * @brief Application data structure to hold pipeline components and state
 */
typedef struct {
    GstElement *pipeline;    /* Main GStreamer pipeline */
    GstElement *src;         /* nvdsdynamicsrcbin source element */
    GstElement *sink;        /* fakesink element for testing */
    GMainLoop *loop;         /* Main event loop */
    pthread_t signal_thread;  /* Thread for sending dynamic source signals */
    gboolean thread_running;  /* Flag to track thread state */
    gchar **files;             /* Input files in source-ID order */
    gint n_files;              /* Number of input files */
} AppData;

/* Global variables for tracking frame processing */
guint frame_count = 0;
gint current_source_id = -1;

/**
 * @brief Pad probe callback for sink input to monitor frame processing
 * 
 * This callback is attached to the sink pad to:
 * - Count processed frames
 * - Handle custom stream start events from nvdsdynamicsrcbin
 * - Track source ID changes
 * 
 * @param pad The sink pad being probed
 * @param info Probe information containing buffer or event data
 * @param user_data AppData with source paths
 * @return GST_PAD_PROBE_OK to continue processing
 */
static GstPadProbeReturn sink_input_buffer_callback(GstPad *pad, GstPadProbeInfo *info, gpointer user_data) {
    AppData *app = (AppData *)user_data;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        frame_count++;
        g_print("Frame Number: %d, Current Source ID: %d\n", frame_count, current_source_id);
    } else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        /* Check for custom stream start event from nvdsdynamicsrcbin */
        if (GST_EVENT_TYPE(event) == GST_EVENT_CUSTOM_DOWNSTREAM) {
            const GstStructure *structure = gst_event_get_structure(event);
            if (structure && gst_structure_has_name(structure, "custom-stream-start-event")) {
                gint source_id = -1;
                if (gst_structure_get_int(structure, "source-id", &source_id)) {
                    g_print("Source change event received for source ID: %d\n", source_id);
                    gint current_id = -1;
                    gchar *current_file = NULL;
                    g_object_get(app->src, "current-id", &current_id,
                                 "current-file", &current_file, NULL);
                    if (source_id == current_id && current_file) {
                        g_print("Playing next file: %s\n", current_file);
                        g_print("Current ID: %d, Current File: %s\n",
                                current_id, current_file);
                    } else {
                        g_printerr("Source property mismatch for ID %d\n", source_id);
                    }
                    g_free(current_file);
                    current_source_id = source_id;
                    /* Reset frame count for new source */
                    frame_count = 0;
                }
            }
        }
    }
    return GST_PAD_PROBE_OK;
}

/**
 * @brief Bus callback to handle GStreamer messages
 * 
 * Handles various GStreamer bus messages including:
 * - EOS (End of Stream)
 * - Warnings and Errors
 * - Latency messages
 * 
 * @param bus The GStreamer bus
 * @param msg The message to handle
 * @param data Pointer to AppData structure
 * @return TRUE to continue receiving messages
 */
static gboolean bus_call(GstBus *bus, GstMessage *msg, gpointer data) { 
    AppData *app = (AppData *)data;
    
    switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_EOS: {
            g_print("End of stream\n");
            g_main_loop_quit(app->loop);
            break;
        }
        case GST_MESSAGE_WARNING: {
            gchar *debug = NULL;
            GError *error = NULL;
            gst_message_parse_warning(msg, &error, &debug);
            g_printerr("WARNING from element %s: %s\n",
                GST_OBJECT_NAME(msg->src), error->message);
            g_free(debug);
            g_printerr("Warning: %s\n", error->message);
            g_error_free(error);
            break;
        }
        case GST_MESSAGE_ERROR: {
            gchar *debug = NULL;
            GError *error = NULL;
            gst_message_parse_error(msg, &error, &debug);
            g_printerr("ERROR from element %s: %s\n",
                GST_OBJECT_NAME(msg->src), error->message);
            if (debug)
                g_printerr("Error details: %s\n", debug);
            g_free(debug);
            g_error_free(error);
            g_main_loop_quit(app->loop);
            break;
        }
        case GST_MESSAGE_LATENCY: {
            /* Recalculate latency when receiving latency message */
            gst_bin_recalculate_latency(GST_BIN(app->pipeline));
            break;
        }
        default:
            break;
    }
    return TRUE;
}

/**
 * @brief Test function to add and immediately remove a source
 * 
 * Demonstrates how to add a source and then remove it before completion.
 * 
 * @param data Pointer to AppData structure
 * @param source_id The source ID to add and remove
 */
void add_remove_source_test(void *data, gint source_id) {
    AppData *app = (AppData *)data;
    g_signal_emit_by_name(app->src, "add-source", app->files[source_id], source_id);
    g_print("Thread: Emitted signal for ID: %u, File: %s\n",
            source_id, app->files[source_id]);
    g_usleep(500000); /* 0.5 second delay */
    g_signal_emit_by_name(app->src, "remove-source", source_id);
    g_print("Thread: Emitted signal for ID: %u, File: %s\n",
            source_id, app->files[source_id]);
    g_usleep(500000); /* 0.5 second delay */
}

/**
 * @brief Test function to add a source
 * 
 * @param data Pointer to AppData structure
 * @param source_id The source ID to add
 */
void add_source_test(void *data, gint source_id) {
    AppData *app = (AppData *)data;
    g_signal_emit_by_name(app->src, "add-source", app->files[source_id], source_id);
    g_print("Thread: Emitted signal for ID: %u, File: %s\n",
            source_id, app->files[source_id]);
}

/**
 * @brief Thread function to send dynamic source signals
 * 
 * This thread demonstrates how to dynamically add sources to the nvdsdynamicsrcbin
 * element. It adds sources sequentially and then terminates the pipeline.
 * 
 * @param data Pointer to AppData structure
 * @return NULL
 */
static void* signal_thread_func(void *data) {
    AppData *app = (AppData *)data;
    
    /* Wait for the pipeline to be ready */
    g_usleep(1000000); /* 1 second delay */
    
    /* Add sources sequentially */
    for (gint source_id = 0; source_id < app->n_files; source_id++) {
        add_source_test(app, source_id);
        /* Uncomment the line below to see how to remove source before it completes */
        /* add_remove_source_test(app, source_id); */
    }

    g_usleep(10000000); /* 10 second delay */
    /* Terminate the pipeline - for demonstration purposes only */
    /* Use when you don't need to add more sources and don't want to wait for completion */
    g_signal_emit_by_name(app->src, "terminate"); 

    g_print("Signal thread completed\n");
    app->thread_running = FALSE;
    return NULL;
}

/**
 * @brief Main function
 * 
 * Sets up the GStreamer pipeline with nvdsdynamicsrcbin and fakesink,
 * creates a signal thread for dynamic source management, and runs the main loop.
 * 
 * @param argc Number of command line arguments
 * @param argv Array of command line arguments
 * @return 0 on success, -1 on failure
 */
int main(int argc, char *argv[]) {
    AppData app;
    guint bus_watch_id;
    GstBus *bus;
    gchar *default_files[N_CHUNKS] = {VIDEO_FILE, VIDEO_FILE};

    /* Input filenames are positional arguments; the default keeps the original demo. */
    app.files = argc > 1 ? &argv[1] : default_files;
    app.n_files = argc > 1 ? argc - 1 : N_CHUNKS;

    /* Initialize GStreamer */
    gst_init(NULL, NULL);
    app.loop = g_main_loop_new(NULL, FALSE);

    /* Create pipeline elements */
    app.pipeline = gst_pipeline_new("dynamicsrcbin-test");
    app.src = gst_element_factory_make("nvdsdynamicsrcbin", "src");
    app.sink = gst_element_factory_make("fakesink", "sink");

    if (!app.src || !app.sink) {
        g_printerr("Failed to create elements\n");
        return -1;
    }

    /* Configure sink element properties */
    g_object_set(app.sink, "sync", 0, NULL);
    g_object_set(app.sink, "qos", 0, NULL);

    /* Set up bus monitoring */
    bus = gst_pipeline_get_bus(GST_PIPELINE(app.pipeline));
    bus_watch_id = gst_bus_add_watch(bus, bus_call, &app);

    /* Add elements to pipeline and link them */
    gst_bin_add_many(GST_BIN(app.pipeline), app.src, app.sink, NULL);

    if (!gst_element_link_many(app.src, app.sink, NULL)) {
        g_printerr("Failed to link nvdsdynamicsrcbin to fakesink\n");
        return -1;
    }

    /* Add probe to monitor frame processing */
    GstPad *sink_pad = gst_element_get_static_pad(app.sink, "sink");
    gst_pad_add_probe(sink_pad,
        GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
        (GstPadProbeCallback)sink_input_buffer_callback,
        &app,
        NULL);
    gst_object_unref(sink_pad);

    /* Set pipeline to PLAYING state */
    gst_element_set_state(app.pipeline, GST_STATE_PLAYING);

    /* Create and start the signal thread */
    app.thread_running = TRUE;
    if (pthread_create(&app.signal_thread, NULL, signal_thread_func, &app) != 0) {
        g_printerr("Failed to create signal thread\n");
        return -1;
    }
    g_print("Signal thread created and started\n");

    g_print("Running main loop...\n");
    g_main_loop_run(app.loop);

    /* Wait for signal thread to complete if it's still running */
    if (app.thread_running) {
        g_print("Waiting for signal thread to complete...\n");
        pthread_join(app.signal_thread, NULL);
    }

    /* Cleanup */
    g_print("Stopping playback\n");
    gst_element_set_state(app.pipeline, GST_STATE_NULL);
    gst_object_unref(GST_OBJECT(app.pipeline));
    gst_object_unref(bus);
    g_source_remove(bus_watch_id);
    g_main_loop_unref(app.loop);

    return 0;
}