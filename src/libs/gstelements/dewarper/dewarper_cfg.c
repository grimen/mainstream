/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DS 9.1 nvdewarper config-file subset. Key names from GREEN
 * nvdewarper_property_parser.h / public docs. Unknown keys warn+continue.
 */
#include "dewarper_cfg.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define DEG (M_PI / 180.0)

void gst_nv_dewarper_cfg_init(DewarpConfig *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->output_width = 960;
    cfg->output_height = 752;
    cfg->num_batch_buffers = 4;
    cfg->dump_frames = 0;
    cfg->cuda_memory_type = 0;
}

gboolean gst_nv_dewarper_models_from_type(guint t, int *src_m, int *dst_m)
{
    int s = DEWARP_MODEL_PERSPECTIVE, d = DEWARP_MODEL_PERSPECTIVE;
    if (t < NVDS_META_SURFACE_FISH_PUSHBROOM || t > NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER)
        return FALSE;
    switch (t) {
        case NVDS_META_SURFACE_FISH_PUSHBROOM:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_PUSHBROOM;
            break;
        case NVDS_META_SURFACE_FISH_VERTCYL:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_VERTCYL;
            break;
        case NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE:
            s = DEWARP_MODEL_PERSPECTIVE;
            d = DEWARP_MODEL_PERSPECTIVE;
            break;
        case NVDS_META_SURFACE_FISH_PERSPECTIVE:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_PERSPECTIVE;
            break;
        case NVDS_META_SURFACE_FISH_FISH:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_FISHEYE;
            break;
        case NVDS_META_SURFACE_FISH_CYL:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_CYLINDER;
            break;
        case NVDS_META_SURFACE_FISH_EQUIRECT:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_EQUIRECT;
            break;
        case NVDS_META_SURFACE_FISH_PANINI:
            s = DEWARP_MODEL_FISHEYE;
            d = DEWARP_MODEL_PANINI;
            break;
        case NVDS_META_SURFACE_PERSPECTIVE_EQUIRECT:
            s = DEWARP_MODEL_PERSPECTIVE;
            d = DEWARP_MODEL_EQUIRECT;
            break;
        case NVDS_META_SURFACE_PERSPECTIVE_PANINI:
            s = DEWARP_MODEL_PERSPECTIVE;
            d = DEWARP_MODEL_PANINI;
            break;
        case NVDS_META_SURFACE_EQUIRECT_CYLINDER:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_CYLINDER;
            break;
        case NVDS_META_SURFACE_EQUIRECT_EQUIRECT:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_EQUIRECT;
            break;
        case NVDS_META_SURFACE_EQUIRECT_FISHEYE:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_FISHEYE;
            break;
        case NVDS_META_SURFACE_EQUIRECT_PANINI:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_PANINI;
            break;
        case NVDS_META_SURFACE_EQUIRECT_PERSPECTIVE:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_PERSPECTIVE;
            break;
        case NVDS_META_SURFACE_EQUIRECT_PUSHBROOM:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_PUSHBROOM;
            break;
        case NVDS_META_SURFACE_EQUIRECT_STEREOGRAPHIC:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_STEREOGRAPHIC;
            break;
        case NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER:
            s = DEWARP_MODEL_EQUIRECT;
            d = DEWARP_MODEL_VERTCYL;
            break;
        default:
            return FALSE;
    }
    if (src_m)
        *src_m = s;
    if (dst_m)
        *dst_m = d;
    return TRUE;
}

static void axis_matrix(char axis, float deg, float m[9])
{
    float t = (float)(deg * DEG);
    float c = cosf(t), s = sinf(t);
    memset(m, 0, 9 * sizeof(float));
    switch (axis) {
        case 'X':
            m[0] = 1.f;
            m[4] = c;
            m[5] = -s;
            m[7] = s;
            m[8] = c;
            break;
        case 'Y':
            m[0] = c;
            m[2] = s;
            m[4] = 1.f;
            m[6] = -s;
            m[8] = c;
            break;
        default:
            m[0] = c;
            m[1] = -s;
            m[3] = s;
            m[4] = c;
            m[8] = 1.f;
            break;
    }
}

static void mul3(const float a[9], const float b[9], float o[9])
{
    int r, c;
    for (r = 0; r < 3; r++) {
        for (c = 0; c < 3; c++)
            o[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    }
}

void gst_nv_dewarper_make_rotation(const char *axes, float pitch, float yaw, float roll, float R[9])
{
    const char *a = (axes && axes[0]) ? axes : "YXZ";
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    int i;
    for (i = 0; i < 3 && a[i]; i++) {
        char c = a[i];
        char u = (char)toupper((unsigned char)c);
        float deg = 0.f;
        float ax[9], t[9];
        if (u == 'X')
            deg = pitch;
        else if (u == 'Y')
            deg = yaw;
        else
            deg = roll;
        if (c >= 'a' && c <= 'z')
            deg = -deg;
        axis_matrix(u, deg, ax);
        mul3(ax, m, t);
        memcpy(m, t, sizeof(m));
    }
    memcpy(R, m, sizeof(m));
}

gboolean gst_nv_dewarper_fill_job(const DewarpSurface *s, int src_w, int src_h, int dst_w,
                                  int dst_h, DewarpJob *j)
{
    int src_m = DEWARP_MODEL_PERSPECTIVE, dst_m = DEWARP_MODEL_PERSPECTIVE;
    float src_fx, src_fy, dst_fx, dst_fy;
    if (!s || !j)
        return FALSE;
    memset(j, 0, sizeof(*j));
    if (!gst_nv_dewarper_models_from_type(s->projection_type, &src_m, &dst_m))
        return FALSE;
    j->src_w = src_w;
    j->src_h = src_h;
    j->dst_w = dst_w;
    j->dst_h = dst_h;
    j->src_model = src_m;
    j->dst_model = dst_m;
    j->address_mode = (int)s->address_mode;
    j->control = s->control;
    memcpy(j->dist, s->dist, sizeof(j->dist));

    src_fx = s->has_src_f ? s->src_fx : 0.f;
    src_fy = s->has_src_f ? (s->src_fy > 0.f ? s->src_fy : s->src_fx) : 0.f;
    if (src_fx <= 0.f && s->src_fov > 0.f) {
        float fov = (float)(s->src_fov * DEG);
        if (src_m == DEWARP_MODEL_FISHEYE)
            src_fx = src_fy = (src_h > 0) ? (float)src_h / fov : 1.f;
        else
            src_fx = src_fy = (src_h > 0) ? (0.5f * (float)src_h) / tanf(fov * 0.5f) : 1.f;
    }
    if (src_fx <= 0.f)
        src_fx = src_w > 1 ? 0.5f * (float)(src_w - 1) : 1.f;
    if (src_fy <= 0.f)
        src_fy = src_fx;
    j->src_fx = src_fx;
    j->src_fy = src_fy;
    j->src_cx = s->has_src_cx ? s->src_cx : (src_w > 0 ? 0.5f * (float)(src_w - 1) : 0.f);
    j->src_cy = s->has_src_cy ? s->src_cy : (src_h > 0 ? 0.5f * (float)(src_h - 1) : 0.f);

    dst_fx = s->has_dst_f ? s->dst_fx : src_fx;
    dst_fy = s->has_dst_f ? (s->dst_fy > 0.f ? s->dst_fy : s->dst_fx) : src_fy;
    if (!s->has_dst_f && (s->top_angle != 0.f || s->bottom_angle != 0.f) && dst_h > 0) {
        float top = (float)(s->top_angle * DEG);
        float bot = (float)(s->bottom_angle * DEG);
        float span = tanf(top) - tanf(bot);
        if (fabsf(span) > 1e-6f)
            dst_fy = (float)dst_h / span;
    }
    if (dst_fx <= 0.f)
        dst_fx = src_fx;
    if (dst_fy <= 0.f)
        dst_fy = src_fy;
    j->dst_fx = dst_fx;
    j->dst_fy = dst_fy;
    j->dst_cx = s->has_dst_pp ? s->dst_cx : (dst_w > 0 ? 0.5f * (float)(dst_w - 1) : 0.f);
    j->dst_cy = s->has_dst_pp ? s->dst_cy : (dst_h > 0 ? 0.5f * (float)(dst_h - 1) : 0.f);

    if (s->rot_matrix_valid)
        memcpy(j->R, s->rot_matrix, sizeof(j->R));
    else
        gst_nv_dewarper_make_rotation(s->rot_axes, s->pitch, s->yaw, s->roll, j->R);
    return TRUE;
}

static int known_property_key(const char *k)
{
    static const char *keys[] = {"output-width",           "output-height",
                                 "cuda-memory-type",       "num-batch-buffers",
                                 "dewarp-dump-frames",     "dewarper-dump-frames",
                                 "aisle-calibration-file", "spot-calibration-file"};
    guint i;
    for (i = 0; i < G_N_ELEMENTS(keys); i++) {
        if (g_strcmp0(k, keys[i]) == 0)
            return 1;
    }
    return 0;
}

static int known_surface_key(const char *k)
{
    static const char *keys[] = {"surface-index",
                                 "projection-type",
                                 "width",
                                 "height",
                                 "top-angle",
                                 "bottom-angle",
                                 "pitch",
                                 "yaw",
                                 "roll",
                                 "focal-length",
                                 "cuda-address-mode",
                                 "rot-axes",
                                 "control",
                                 "rot-matrix",
                                 "src-fov",
                                 "distortion",
                                 "src-x0",
                                 "src-y0",
                                 "dst-focal-length",
                                 "dst-principal-point"};
    guint i;
    for (i = 0; i < G_N_ELEMENTS(keys); i++) {
        if (g_strcmp0(k, keys[i]) == 0)
            return 1;
    }
    return 0;
}

static gboolean parse_surface(GKeyFile *kf, const gchar *group, const gchar *path, guint id,
                              DewarpSurface *s)
{
    gchar **keys, **k;
    GError *err = NULL;
    gboolean have_proj = FALSE;
    memset(s, 0, sizeof(*s));
    s->control = 0.6f;
    s->id = id;
    g_strlcpy(s->rot_axes, "YXZ", sizeof(s->rot_axes));
    keys = g_key_file_get_keys(kf, group, NULL, &err);
    if (err) {
        g_warning("%s: %s", path, err->message);
        g_error_free(err);
        return FALSE;
    }
    for (k = keys; *k; k++) {
        if (!known_surface_key(*k)) {
            g_warning("%s: Unknown key '%s' for group [%s]", path, *k, group);
            continue;
        }
        if (g_strcmp0(*k, "projection-type") == 0) {
            GError *perr = NULL;
            gint v = g_key_file_get_integer(kf, group, *k, &perr);
            if (perr || v < (gint)NVDS_META_SURFACE_FISH_PUSHBROOM ||
                v > (gint)NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER) {
                g_warning("%s: invalid projection-type for [%s]%s%s", path, group,
                          perr ? ": " : "", perr ? perr->message : "");
                g_clear_error(&perr);
                g_strfreev(keys);
                return FALSE;
            }
            s->projection_type = (guint)v;
            have_proj = TRUE;
        }
        else if (g_strcmp0(*k, "surface-index") == 0)
            s->surface_index = (guint)g_key_file_get_integer(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "width") == 0)
            s->width = (guint)g_key_file_get_integer(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "height") == 0)
            s->height = (guint)g_key_file_get_integer(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "top-angle") == 0)
            s->top_angle = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "bottom-angle") == 0)
            s->bottom_angle = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "pitch") == 0)
            s->pitch = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "yaw") == 0)
            s->yaw = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "roll") == 0)
            s->roll = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "focal-length") == 0) {
            gsize n = 0;
            gdouble *v = g_key_file_get_double_list(kf, group, *k, &n, NULL);
            if (v && n >= 1) {
                s->src_fx = (gfloat)v[0];
                s->src_fy = n >= 2 ? (gfloat)v[1] : (gfloat)v[0];
                s->has_src_f = TRUE;
            }
            g_free(v);
        }
        else if (g_strcmp0(*k, "cuda-address-mode") == 0)
            s->address_mode = (guint)g_key_file_get_integer(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "rot-axes") == 0) {
            gchar *v = g_key_file_get_string(kf, group, *k, NULL);
            if (v) {
                g_strlcpy(s->rot_axes, v, sizeof(s->rot_axes));
                g_free(v);
            }
        }
        else if (g_strcmp0(*k, "control") == 0)
            s->control = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "rot-matrix") == 0) {
            gsize n = 0;
            gdouble *v = g_key_file_get_double_list(kf, group, *k, &n, NULL);
            if (v && n == 9) {
                gsize i;
                for (i = 0; i < 9; i++)
                    s->rot_matrix[i] = (gfloat)v[i];
                s->rot_matrix_valid = TRUE;
            }
            g_free(v);
        }
        else if (g_strcmp0(*k, "src-fov") == 0)
            s->src_fov = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
        else if (g_strcmp0(*k, "distortion") == 0) {
            gsize n = 0, i;
            gdouble *v = g_key_file_get_double_list(kf, group, *k, &n, NULL);
            if (v) {
                if (n > 5)
                    n = 5;
                for (i = 0; i < n; i++)
                    s->dist[i] = (gfloat)v[i];
            }
            g_free(v);
        }
        else if (g_strcmp0(*k, "src-x0") == 0) {
            s->src_cx = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
            s->has_src_cx = TRUE;
        }
        else if (g_strcmp0(*k, "src-y0") == 0) {
            s->src_cy = (gfloat)g_key_file_get_double(kf, group, *k, NULL);
            s->has_src_cy = TRUE;
        }
        else if (g_strcmp0(*k, "dst-focal-length") == 0) {
            gsize n = 0;
            gdouble *v = g_key_file_get_double_list(kf, group, *k, &n, NULL);
            if (v && n >= 1) {
                s->dst_fx = (gfloat)v[0];
                s->dst_fy = n >= 2 ? (gfloat)v[1] : (gfloat)v[0];
                s->has_dst_f = TRUE;
            }
            g_free(v);
        }
        else if (g_strcmp0(*k, "dst-principal-point") == 0) {
            gsize n = 0;
            gdouble *v = g_key_file_get_double_list(kf, group, *k, &n, NULL);
            if (v && n == 2) {
                s->dst_cx = (gfloat)v[0];
                s->dst_cy = (gfloat)v[1];
                s->has_dst_pp = TRUE;
            }
            g_free(v);
        }
    }
    g_strfreev(keys);
    if (!have_proj) {
        g_warning("%s: [%s] missing projection-type", path, group);
        return FALSE;
    }
    s->valid = TRUE;
    return TRUE;
}

static gboolean cfg_parse_into(const gchar *path, DewarpConfig *cfg)
{
    GKeyFile *kf;
    GError *err = NULL;
    gchar **groups, **g;
    gboolean ok = FALSE;
    if (!path || !path[0] || !cfg)
        return FALSE;
    kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        g_warning("nvdewarper: failed to parse %s: %s", path, err ? err->message : "?");
        g_clear_error(&err);
        g_key_file_free(kf);
        return FALSE;
    }
    if (!g_key_file_has_group(kf, "property")) {
        g_warning("nvdewarper: %s missing [property] group", path);
        g_key_file_free(kf);
        return FALSE;
    }
    {
        gchar **keys, **k;
        keys = g_key_file_get_keys(kf, "property", NULL, NULL);
        for (k = keys; k && *k; k++) {
            if (!known_property_key(*k)) {
                g_warning("%s: Unknown key '%s' for group [property]", path, *k);
                continue;
            }
            if (g_strcmp0(*k, "output-width") == 0)
                cfg->output_width = (guint)g_key_file_get_integer(kf, "property", *k, NULL);
            else if (g_strcmp0(*k, "output-height") == 0)
                cfg->output_height = (guint)g_key_file_get_integer(kf, "property", *k, NULL);
            else if (g_strcmp0(*k, "cuda-memory-type") == 0)
                cfg->cuda_memory_type = g_key_file_get_integer(kf, "property", *k, NULL);
            else if (g_strcmp0(*k, "num-batch-buffers") == 0) {
                gint v = g_key_file_get_integer(kf, "property", *k, NULL);
                if (v < 0)
                    v = 0;
                if (v > (gint)DEWARP_MAX_SURFACES)
                    v = (gint)DEWARP_MAX_SURFACES;
                cfg->num_batch_buffers = (guint)v;
            }
            else if (g_strcmp0(*k, "dewarp-dump-frames") == 0 ||
                     g_strcmp0(*k, "dewarper-dump-frames") == 0)
                cfg->dump_frames = (guint)g_key_file_get_integer(kf, "property", *k, NULL);
            else if (g_strcmp0(*k, "aisle-calibration-file") == 0 ||
                     g_strcmp0(*k, "spot-calibration-file") == 0)
                g_warning("nvdewarper: %s ignored (CSV calibration not in v1 subset)", *k);
        }
        g_strfreev(keys);
    }
    cfg->n_surfaces = 0;
    groups = g_key_file_get_groups(kf, NULL);
    for (g = groups; g && *g; g++) {
        if (g_strcmp0(*g, "property") == 0)
            continue;
        if (g_str_has_prefix(*g, "surface")) {
            const gchar *rest = *g + 7;
            gchar *end = NULL;
            guint64 idx = g_ascii_strtoull(rest, &end, 10);
            DewarpSurface surf;
            if (end == rest) {
                g_warning("%s: Unknown group '%s'", path, *g);
                continue;
            }
            if (cfg->n_surfaces >= DEWARP_MAX_SURFACES) {
                g_warning("%s: ignoring extra surface group [%s] (max %d)", path, *g,
                          DEWARP_MAX_SURFACES);
                continue;
            }
            if (!parse_surface(kf, *g, path, (guint)idx, &surf)) {
                g_strfreev(groups);
                g_key_file_free(kf);
                return FALSE;
            }
            cfg->surfaces[cfg->n_surfaces] = surf;
            cfg->n_surfaces++;
        }
        else {
            g_warning("%s: Unknown group '%s'", path, *g);
        }
    }
    g_strfreev(groups);
    ok = TRUE;
    g_key_file_free(kf);
    return ok;
}

gboolean gst_nv_dewarper_cfg_parse(const gchar *path, DewarpConfig *cfg)
{
    DewarpConfig tmp;
    if (!cfg)
        return FALSE;
    /* Commit only a fully valid file. A bad projection must not leave a perspective config. */
    gst_nv_dewarper_cfg_init(&tmp);
    if (!cfg_parse_into(path, &tmp))
        return FALSE;
    *cfg = tmp;
    return TRUE;
}
