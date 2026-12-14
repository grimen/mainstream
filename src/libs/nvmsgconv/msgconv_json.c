/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Streaming JSON writer for the msgconv schemas. With json-glib the document
 * is built with JsonBuilder and pretty-printed like upstream json_to_string
 * (node, TRUE); otherwise a compact RFC 8259 document is written to a GString.
 * Both produce the same members in the same order.
 */
#include "msgconv_priv.h"

#include <math.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_JSON_GLIB
#include <json-glib/json-glib.h>
#else
void msgconv_json_escape(GString *out, const gchar *s)
{
    for (; s && *s; s++) {
        guchar c = (guchar)*s;
        switch (c) {
            case '"':
                g_string_append(out, "\\\"");
                break;
            case '\\':
                g_string_append(out, "\\\\");
                break;
            case '\b':
                g_string_append(out, "\\b");
                break;
            case '\f':
                g_string_append(out, "\\f");
                break;
            case '\n':
                g_string_append(out, "\\n");
                break;
            case '\r':
                g_string_append(out, "\\r");
                break;
            case '\t':
                g_string_append(out, "\\t");
                break;
            default:
                if (c < 0x20)
                    g_string_append_printf(out, "\\u%04x", c);
                else
                    g_string_append_c(out, (gchar)c);
        }
    }
}
#endif

#ifdef MAINSTREAM_HAVE_JSON_GLIB

struct MsgconvJson {
    JsonBuilder *b;
};

MsgconvJson *mj_new(void)
{
    MsgconvJson *w = g_new0(MsgconvJson, 1);
    w->b = json_builder_new();
    return w;
}

gchar *mj_finish(MsgconvJson *w)
{
    JsonNode *root = json_builder_get_root(w->b);
    JsonGenerator *gen = json_generator_new();
    gchar *s;

    json_generator_set_pretty(gen, TRUE);
    json_generator_set_root(gen, root);
    s = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    if (root)
        json_node_unref(root);
    g_object_unref(w->b);
    g_free(w);
    return s;
}

void mj_begin_object(MsgconvJson *w)
{
    json_builder_begin_object(w->b);
}

void mj_end_object(MsgconvJson *w)
{
    json_builder_end_object(w->b);
}

void mj_begin_array(MsgconvJson *w)
{
    json_builder_begin_array(w->b);
}

void mj_end_array(MsgconvJson *w)
{
    json_builder_end_array(w->b);
}

void mj_key(MsgconvJson *w, const gchar *key)
{
    json_builder_set_member_name(w->b, key);
}

void mj_null(MsgconvJson *w)
{
    json_builder_add_null_value(w->b);
}

void mj_string(MsgconvJson *w, const gchar *v)
{
    if (v)
        json_builder_add_string_value(w->b, v);
    else
        json_builder_add_null_value(w->b);
}

void mj_int(MsgconvJson *w, gint64 v)
{
    json_builder_add_int_value(w->b, v);
}

void mj_double(MsgconvJson *w, gdouble v)
{
    if (isfinite(v))
        json_builder_add_double_value(w->b, v);
    else
        json_builder_add_null_value(w->b);
}

#else /* GString writer */

#define MJ_MAX_DEPTH 32

struct MsgconvJson {
    GString *gs;
    guint depth;
    gboolean afterKey;
    gboolean hasItem[MJ_MAX_DEPTH + 1];
};

MsgconvJson *mj_new(void)
{
    MsgconvJson *w = g_new0(MsgconvJson, 1);
    w->gs = g_string_sized_new(512);
    return w;
}

gchar *mj_finish(MsgconvJson *w)
{
    gchar *s = g_string_free(w->gs, FALSE);
    g_free(w);
    return s;
}

/* Separator before a value (array element) or nothing after "key":. */
static void mj_pre_value(MsgconvJson *w)
{
    if (w->afterKey) {
        w->afterKey = FALSE;
        return;
    }
    if (w->depth > 0) {
        if (w->hasItem[w->depth])
            g_string_append_c(w->gs, ',');
        w->hasItem[w->depth] = TRUE;
    }
}

static void mj_open(MsgconvJson *w, gchar c)
{
    mj_pre_value(w);
    g_string_append_c(w->gs, c);
    if (w->depth >= MJ_MAX_DEPTH) {
        g_critical("nvmsgconv: JSON nesting deeper than %d", MJ_MAX_DEPTH);
        return;
    }
    w->depth++;
    w->hasItem[w->depth] = FALSE;
}

static void mj_close(MsgconvJson *w, gchar c)
{
    g_string_append_c(w->gs, c);
    if (w->depth > 0)
        w->depth--;
}

void mj_begin_object(MsgconvJson *w)
{
    mj_open(w, '{');
}

void mj_end_object(MsgconvJson *w)
{
    mj_close(w, '}');
}

void mj_begin_array(MsgconvJson *w)
{
    mj_open(w, '[');
}

void mj_end_array(MsgconvJson *w)
{
    mj_close(w, ']');
}

void mj_key(MsgconvJson *w, const gchar *key)
{
    if (w->hasItem[w->depth])
        g_string_append_c(w->gs, ',');
    w->hasItem[w->depth] = TRUE;
    g_string_append_c(w->gs, '"');
    msgconv_json_escape(w->gs, key);
    g_string_append(w->gs, "\":");
    w->afterKey = TRUE;
}

void mj_null(MsgconvJson *w)
{
    mj_pre_value(w);
    g_string_append(w->gs, "null");
}

void mj_string(MsgconvJson *w, const gchar *v)
{
    if (!v) {
        mj_null(w);
        return;
    }
    mj_pre_value(w);
    g_string_append_c(w->gs, '"');
    msgconv_json_escape(w->gs, v);
    g_string_append_c(w->gs, '"');
}

void mj_int(MsgconvJson *w, gint64 v)
{
    mj_pre_value(w);
    g_string_append_printf(w->gs, "%" G_GINT64_FORMAT, v);
}

void mj_double(MsgconvJson *w, gdouble v)
{
    gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

    if (!isfinite(v)) {
        mj_null(w);
        return;
    }
    mj_pre_value(w);
    g_ascii_dtostr(buf, sizeof buf, v);
    g_string_append(w->gs, buf);
    /* keep JSON number kind: a double is never printed as an integer */
    if (!strpbrk(buf, ".eE"))
        g_string_append(w->gs, ".0");
}

#endif
