#include "tr_capture_portal.h"
#include "tr_portal.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

/* ------------------------------------------------------------------------- */
/* wl_output enumeration (works on every Wayland compositor)                 */
/* ------------------------------------------------------------------------- */

#define TR_PORTAL_MAX_OUTPUTS 16

typedef struct {
    struct wl_output *output;
    uint32_t version;
    tr_display_t d;
} out_entry_t;

typedef struct {
    out_entry_t outs[TR_PORTAL_MAX_OUTPUTS];
    int count;
} out_list_t;

static void o_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t pw,
                       int32_t ph, int32_t subpixel, const char *make, const char *model,
                       int32_t transform) {
    (void)o; (void)pw; (void)ph; (void)subpixel; (void)transform;
    out_entry_t *e = (out_entry_t *)data;
    e->d.x = x;
    e->d.y = y;
    if (!e->d.name[0] && (make || model)) {
        snprintf(e->d.name, sizeof(e->d.name), "%s %s", make ? make : "", model ? model : "");
    }
}

static void o_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h,
                   int32_t refresh_mhz) {
    (void)o;
    out_entry_t *e = (out_entry_t *)data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        e->d.width = w;
        e->d.height = h;
        e->d.refresh_hz = (refresh_mhz + 500) / 1000;
    }
}

static void o_done(void *data, struct wl_output *o) {
    (void)data;
    (void)o;
}

static void o_scale(void *data, struct wl_output *o, int32_t factor) {
    (void)o;
    ((out_entry_t *)data)->d.scale = (float)factor;
}

static void o_name(void *data, struct wl_output *o, const char *name) {
    (void)o;
    out_entry_t *e = (out_entry_t *)data;
    snprintf(e->d.id, sizeof(e->d.id), "%s", name ? name : "");
}

static void o_description(void *data, struct wl_output *o, const char *desc) {
    (void)o;
    out_entry_t *e = (out_entry_t *)data;
    if (desc && desc[0]) {
        snprintf(e->d.name, sizeof(e->d.name), "%s", desc);
    }
}

static const struct wl_output_listener k_out_listener = {
    .geometry = o_geometry,
    .mode = o_mode,
    .done = o_done,
    .scale = o_scale,
    .name = o_name,
    .description = o_description,
};

static void r_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface,
                     uint32_t version) {
    out_list_t *l = (out_list_t *)data;
    if (strcmp(iface, wl_output_interface.name) != 0 || l->count >= TR_PORTAL_MAX_OUTPUTS) {
        return;
    }
    out_entry_t *e = &l->outs[l->count++];
    memset(e, 0, sizeof(*e));
    e->version = version < 4 ? version : 4;
    e->d.scale = 1.0f;
    e->output = wl_registry_bind(reg, name, &wl_output_interface, e->version);
    if (e->output) {
        wl_output_add_listener(e->output, &k_out_listener, e);
    }
    if (!e->d.id[0]) {
        snprintf(e->d.id, sizeof(e->d.id), "wl-output-%u", name);
    }
}

static void r_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener k_reg_listener = {
    .global = r_global,
    .global_remove = r_global_remove,
};

int tr_portal_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) {
        return -1;
    }
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        return -1;
    }
    out_list_t *l = (out_list_t *)calloc(1, sizeof(*l));
    if (!l) {
        wl_display_disconnect(dpy);
        return -1;
    }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &k_reg_listener, l);
    wl_display_roundtrip(dpy); /* globals */
    wl_display_roundtrip(dpy); /* output properties */

    int n = 0;
    for (int i = 0; i < l->count && n < max_out; ++i) {
        out_entry_t *e = &l->outs[i];
        if (e->d.width <= 0 || e->d.height <= 0) {
            continue;
        }
        if (!e->d.name[0]) {
            _Static_assert(sizeof(e->d.name) >= sizeof(e->d.id), "name must fit id");
            memcpy(e->d.name, e->d.id, sizeof(e->d.id));
            e->d.name[sizeof(e->d.id) - 1] = '\0';
        }
        out[n] = e->d;
        out[n].primary = (n == 0);
        out[n].headless = false;
        ++n;
    }
    for (int i = 0; i < l->count; ++i) {
        if (l->outs[i].output) {
            if (l->outs[i].version >= 3) {
                wl_output_release(l->outs[i].output);
            } else {
                wl_output_destroy(l->outs[i].output);
            }
        }
    }
    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);
    free(l);
    return n;
}

#if !defined(TAILREMOTE_HAS_PORTAL)

tr_portal_capture_t *tr_portal_capture_create(const char *display_id, int target_fps,
                                              tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                              void *userdata) {
    (void)display_id; (void)target_fps; (void)on_frame; (void)on_cursor; (void)userdata;
    return NULL;
}
int tr_portal_capture_start(tr_portal_capture_t *cap) { (void)cap; return -1; }
void tr_portal_capture_stop(tr_portal_capture_t *cap) { (void)cap; }
void tr_portal_capture_set_show_cursor(tr_portal_capture_t *cap, bool show) { (void)cap; (void)show; }
void tr_portal_capture_request_settle(tr_portal_capture_t *cap) { (void)cap; }
void tr_portal_capture_destroy(tr_portal_capture_t *cap) { (void)cap; }

#else /* TAILREMOTE_HAS_PORTAL */

#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>

#define TR_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_FORMAT_XRGB8888 TR_FOURCC('X', 'R', '2', '4')
#define TR_DRM_FORMAT_ARGB8888 TR_FOURCC('A', 'R', '2', '4')

#define TR_CURSOR_MAX_DIM 384

struct tr_portal_capture {
    char display_id[64];
    int target_fps;
    tr_frame_cb on_frame;
    tr_cursor_cb on_cursor;
    void *userdata;

    pthread_t thread;
    bool started;
    atomic_bool stop_req;
    atomic_bool settle_req;
    atomic_bool show_cursor;
    atomic_bool cursor_dirty;

    /* PipeWire objects, owned by the capture thread */
    struct pw_loop *loop;
    struct pw_context *context;
    struct pw_core *core;
    struct pw_stream *stream;
    struct spa_hook stream_listener;
    struct spa_hook core_listener;
    bool stream_failed;

    struct spa_video_info_raw format;
    bool have_format;

    /* last clean frame (no cursor) and composed output */
    uint8_t *frame;
    size_t frame_cap;
    uint8_t *composed;
    size_t composed_cap;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t drm_format;
    bool have_frame;

    /* cursor metadata (TR_PORTAL_CURSOR_METADATA) */
    bool cursor_visible;
    int32_t cursor_x;
    int32_t cursor_y;
    int32_t cursor_hot_x;
    int32_t cursor_hot_y;
    uint32_t cursor_w;
    uint32_t cursor_h;
    bool cursor_bgra;
    uint8_t *cursor_px;  /* premultiplied 4 bytes per pixel, tightly packed */
    uint64_t cursor_seq;
};

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static pthread_once_t g_pw_once = PTHREAD_ONCE_INIT;
static void pw_init_once(void) { pw_init(NULL, NULL); }

static bool ensure_buf(uint8_t **buf, size_t *cap, size_t need) {
    if (*cap >= need) {
        return true;
    }
    uint8_t *n = (uint8_t *)realloc(*buf, need);
    if (!n) {
        return false;
    }
    *buf = n;
    *cap = need;
    return true;
}

static void blend_cursor(struct tr_portal_capture *c, uint8_t *dst) {
    if (!c->cursor_visible || !c->cursor_px || c->cursor_w == 0 || c->cursor_h == 0) {
        return;
    }
    const int32_t ox = c->cursor_x - c->cursor_hot_x;
    const int32_t oy = c->cursor_y - c->cursor_hot_y;
    for (uint32_t cy = 0; cy < c->cursor_h; ++cy) {
        const int32_t y = oy + (int32_t)cy;
        if (y < 0 || y >= (int32_t)c->height) continue;
        const uint8_t *src = c->cursor_px + (size_t)cy * c->cursor_w * 4u;
        uint8_t *row = dst + (size_t)y * c->stride;
        for (uint32_t cx = 0; cx < c->cursor_w; ++cx, src += 4) {
            const int32_t x = ox + (int32_t)cx;
            const uint32_t a = src[3];
            if (x < 0 || x >= (int32_t)c->width || a == 0) continue;
            uint8_t *p = row + (size_t)x * 4u;
            /* frame is BGRx/BGRA; cursor is RGBA or BGRA, premultiplied */
            const uint32_t sb = c->cursor_bgra ? src[0] : src[2];
            const uint32_t sg = src[1];
            const uint32_t sr = c->cursor_bgra ? src[2] : src[0];
            const uint32_t inv = 255u - a;
            p[0] = (uint8_t)(sb + (p[0] * inv + 127u) / 255u);
            p[1] = (uint8_t)(sg + (p[1] * inv + 127u) / 255u);
            p[2] = (uint8_t)(sr + (p[2] * inv + 127u) / 255u);
        }
    }
}

static void emit_frame(struct tr_portal_capture *c, bool is_settle) {
    if (!c->have_frame || !c->on_frame) {
        return;
    }
    const size_t size = (size_t)c->stride * c->height;
    const uint8_t *pixels = c->frame;
    if (atomic_load(&c->show_cursor) && c->cursor_visible && c->cursor_px) {
        if (!ensure_buf(&c->composed, &c->composed_cap, size)) {
            return;
        }
        memcpy(c->composed, c->frame, size);
        blend_cursor(c, c->composed);
        pixels = c->composed;
    }

    tr_frame_t f;
    memset(&f, 0, sizeof(f));
    f.width = c->width;
    f.height = c->height;
    f.stride = c->stride;
    f.drm_format = c->drm_format;
    f.dmabuf_fd = -1;
    f.shm_data = pixels;
    f.shm_size = size;
    f.pts_us = mono_us();
    f.is_dmabuf = false;
    f.is_settle = is_settle;
    c->on_frame(&f, c->userdata);
}

static void update_cursor_meta(struct tr_portal_capture *c, struct spa_buffer *buf, bool *changed) {
    struct spa_meta_cursor *mc = spa_buffer_find_meta_data(buf, SPA_META_Cursor, sizeof(*mc));
    if (!mc) {
        return;
    }
    if (!spa_meta_cursor_is_valid(mc)) {
        if (c->cursor_visible) {
            c->cursor_visible = false;
            *changed = true;
        }
        return;
    }
    if (mc->bitmap_offset >= sizeof(*mc)) {
        struct spa_meta_bitmap *bm = SPA_PTROFF(mc, mc->bitmap_offset, struct spa_meta_bitmap);
        if (bm->format != 0) {
            const uint32_t w = bm->size.width;
            const uint32_t h = bm->size.height;
            if (bm->offset >= sizeof(*bm) && w > 0 && h > 0 && w <= TR_CURSOR_MAX_DIM &&
                h <= TR_CURSOR_MAX_DIM &&
                (bm->format == SPA_VIDEO_FORMAT_RGBA || bm->format == SPA_VIDEO_FORMAT_BGRA)) {
                uint8_t *px = (uint8_t *)realloc(c->cursor_px, (size_t)w * h * 4u);
                if (px) {
                    const uint8_t *src = SPA_PTROFF(bm, bm->offset, const uint8_t);
                    const size_t sstride = bm->stride > 0 ? (size_t)bm->stride : (size_t)w * 4u;
                    for (uint32_t y = 0; y < h; ++y) {
                        memcpy(px + (size_t)y * w * 4u, src + (size_t)y * sstride, (size_t)w * 4u);
                    }
                    c->cursor_px = px;
                    c->cursor_w = w;
                    c->cursor_h = h;
                    c->cursor_bgra = (bm->format == SPA_VIDEO_FORMAT_BGRA);
                    c->cursor_hot_x = mc->hotspot.x;
                    c->cursor_hot_y = mc->hotspot.y;
                    c->cursor_seq++;
                }
            } else if (bm->offset == 0) {
                c->cursor_w = 0; /* invisible cursor image */
                c->cursor_h = 0;
            }
            *changed = true;
        }
    }
    if (!c->cursor_visible || c->cursor_x != mc->position.x || c->cursor_y != mc->position.y) {
        *changed = true;
    }
    c->cursor_visible = true;
    c->cursor_x = mc->position.x;
    c->cursor_y = mc->position.y;
}

static void on_process(void *data) {
    struct tr_portal_capture *c = (struct tr_portal_capture *)data;
    struct pw_buffer *b = NULL;
    struct pw_buffer *next;
    while ((next = pw_stream_dequeue_buffer(c->stream)) != NULL) {
        if (b) {
            pw_stream_queue_buffer(c->stream, b);
        }
        b = next;
    }
    if (!b) {
        return;
    }

    struct spa_buffer *buf = b->buffer;
    bool new_frame = false;
    bool cursor_changed = false;

    struct spa_meta_header *hdr = spa_buffer_find_meta_data(buf, SPA_META_Header, sizeof(*hdr));
    const bool corrupted = hdr && (hdr->flags & SPA_META_HEADER_FLAG_CORRUPTED);

    update_cursor_meta(c, buf, &cursor_changed);

    if (!corrupted && c->have_format && buf->n_datas > 0) {
        struct spa_data *d = &buf->datas[0];
        if (d->data && d->chunk && d->chunk->size > 0 &&
            !(d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)) {
            const uint32_t w = c->format.size.width;
            const uint32_t h = c->format.size.height;
            const uint32_t src_stride = d->chunk->stride > 0 ? (uint32_t)d->chunk->stride : w * 4u;
            const uint32_t dst_stride = w * 4u;
            const size_t need = (size_t)dst_stride * h;
            const uint8_t *src = SPA_PTROFF(d->data, d->chunk->offset, const uint8_t);
            if (w > 0 && h > 0 && src_stride >= dst_stride &&
                (size_t)d->chunk->offset + (size_t)src_stride * (h - 1) + dst_stride <= d->maxsize &&
                ensure_buf(&c->frame, &c->frame_cap, need)) {
                for (uint32_t y = 0; y < h; ++y) {
                    memcpy(c->frame + (size_t)y * dst_stride, src + (size_t)y * src_stride,
                           dst_stride);
                }
                c->width = w;
                c->height = h;
                c->stride = dst_stride;
                c->drm_format = (c->format.format == SPA_VIDEO_FORMAT_BGRA)
                                    ? TR_DRM_FORMAT_ARGB8888
                                    : TR_DRM_FORMAT_XRGB8888;
                c->have_frame = true;
                new_frame = true;
            }
        }
    }
    pw_stream_queue_buffer(c->stream, b);

    if (new_frame || (cursor_changed && atomic_load(&c->show_cursor))) {
        emit_frame(c, false);
    }
}

static void on_param_changed(void *data, uint32_t id, const struct spa_pod *param) {
    struct tr_portal_capture *c = (struct tr_portal_capture *)data;
    if (!param || id != SPA_PARAM_Format) {
        return;
    }
    struct spa_video_info_raw info;
    memset(&info, 0, sizeof(info));
    uint32_t media_type = 0, media_subtype = 0;
    if (spa_format_parse(param, &media_type, &media_subtype) < 0 ||
        media_type != SPA_MEDIA_TYPE_video || media_subtype != SPA_MEDIA_SUBTYPE_raw ||
        spa_format_video_raw_parse(param, &info) < 0) {
        return;
    }
    c->format = info;
    c->have_format = true;
    fprintf(stderr, "[capture] portal stream %ux%u format=%u\n", info.size.width,
            info.size.height, info.format);

    uint8_t pbuf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const struct spa_pod *params[3];
    params[0] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_dataType,
        SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd)));
    params[1] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_header)));
    const int cursor_meta_size = (int)(sizeof(struct spa_meta_cursor) +
                                       sizeof(struct spa_meta_bitmap) +
                                       TR_CURSOR_MAX_DIM * TR_CURSOR_MAX_DIM * 4);
    params[2] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size,
        SPA_POD_CHOICE_RANGE_Int(cursor_meta_size,
                                 (int)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 64 * 64 * 4),
                                 cursor_meta_size));
    pw_stream_update_params(c->stream, params, 3);
}

static void on_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state,
                             const char *error) {
    (void)old;
    struct tr_portal_capture *c = (struct tr_portal_capture *)data;
    if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED) {
        fprintf(stderr, "[capture] portal stream %s%s%s\n", pw_stream_state_as_string(state),
                error ? ": " : "", error ? error : "");
        c->stream_failed = true;
    }
}

static const struct pw_stream_events k_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .param_changed = on_param_changed,
    .process = on_process,
};

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message) {
    (void)seq;
    struct tr_portal_capture *c = (struct tr_portal_capture *)data;
    fprintf(stderr, "[capture] pipewire core error id=%u: %s (%s)\n", id,
            message ? message : "", spa_strerror(res));
    if (id == PW_ID_CORE) {
        c->stream_failed = true;
    }
}

static const struct pw_core_events k_core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

static bool find_display_pos(const char *display_id, int32_t *x, int32_t *y) {
    if (!display_id || !display_id[0]) {
        return false;
    }
    tr_display_t displays[TR_PORTAL_MAX_OUTPUTS];
    int n = tr_portal_list_displays(displays, TR_PORTAL_MAX_OUTPUTS);
    for (int i = 0; i < n; ++i) {
        if (strcmp(displays[i].id, display_id) == 0) {
            *x = displays[i].x;
            *y = displays[i].y;
            return true;
        }
    }
    return false;
}

static void teardown_pw(struct tr_portal_capture *c) {
    if (c->stream) {
        pw_stream_disconnect(c->stream);
        pw_stream_destroy(c->stream);
        c->stream = NULL;
    }
    if (c->core) {
        pw_core_disconnect(c->core);
        c->core = NULL;
    }
    if (c->context) {
        pw_context_destroy(c->context);
        c->context = NULL;
    }
    if (c->loop) {
        pw_loop_destroy(c->loop);
        c->loop = NULL;
    }
}

/* Connect one PipeWire stream and pump it. Returns true if it failed on its own. */
static bool run_stream(struct tr_portal_capture *c, const tr_portal_stream_t *st, int fd) {
    c->stream_failed = false;
    c->have_format = false;
    c->loop = pw_loop_new(NULL);
    c->context = c->loop ? pw_context_new(c->loop, NULL, 0) : NULL;
    if (!c->context) {
        close(fd);
        teardown_pw(c);
        return true;
    }
    /* pw_context_connect_fd takes ownership of fd from here on. */
    c->core = pw_context_connect_fd(c->context, fd, NULL, 0);
    if (!c->core) {
        fprintf(stderr, "[capture] cannot connect to the portal PipeWire remote\n");
        teardown_pw(c);
        return true;
    }
    pw_core_add_listener(c->core, &c->core_listener, &k_core_events, c);

    c->stream = pw_stream_new(c->core, "tailremote-screen",
                              pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
                                                PW_KEY_MEDIA_CATEGORY, "Capture",
                                                PW_KEY_MEDIA_ROLE, "Screen", NULL));
    if (!c->stream) {
        teardown_pw(c);
        return true;
    }
    pw_stream_add_listener(c->stream, &c->stream_listener, &k_stream_events, c);

    uint8_t pbuf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const int fps = c->target_fps > 0 ? c->target_fps : 60;
    const struct spa_pod *params[1];
    params[0] = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format,
        SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                               SPA_VIDEO_FORMAT_BGRA),
        SPA_FORMAT_VIDEO_size,
        SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1),
                                       &SPA_RECTANGLE(8192, 8192)),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(0, 1)),
        SPA_FORMAT_VIDEO_maxFramerate,
        SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION((uint32_t)fps, 1), &SPA_FRACTION(1, 1),
                                      &SPA_FRACTION((uint32_t)fps, 1)));

    if (pw_stream_connect(c->stream, PW_DIRECTION_INPUT, st->node_id,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params,
                          1) < 0) {
        fprintf(stderr, "[capture] pw_stream_connect(node %u) failed\n", st->node_id);
        teardown_pw(c);
        return true;
    }
    fprintf(stderr, "[capture] portal capture on node %u (%dx%d at %d,%d)\n", st->node_id,
            st->width, st->height, st->x, st->y);

    pw_loop_enter(c->loop);
    while (!atomic_load(&c->stop_req) && !c->stream_failed && tr_portal_ready()) {
        pw_loop_iterate(c->loop, 20);
        if (atomic_exchange(&c->cursor_dirty, false)) {
            emit_frame(c, false);
        }
        if (atomic_exchange(&c->settle_req, false)) {
            emit_frame(c, true);
        }
    }
    pw_loop_leave(c->loop);
    const bool failed = c->stream_failed;
    teardown_pw(c);
    return failed;
}

#define TR_PORTAL_STREAM_RETRIES 5

static void *capture_thread_main(void *arg) {
    struct tr_portal_capture *c = (struct tr_portal_capture *)arg;
    pthread_once(&g_pw_once, pw_init_once);

    if (tr_portal_acquire() != 0) {
        fprintf(stderr, "[capture] screen sharing was not granted through xdg-desktop-portal\n");
        return NULL;
    }

    int32_t px = 0, py = 0;
    const bool have_pos = find_display_pos(c->display_id, &px, &py);
    for (int attempt = 0; attempt <= TR_PORTAL_STREAM_RETRIES; ++attempt) {
        if (attempt > 0) {
            /* Stream dropped while the session is alive: reconnect after a short backoff. */
            for (int i = 0; i < 10 * attempt && !atomic_load(&c->stop_req); ++i) {
                usleep(50000);
            }
            fprintf(stderr, "[capture] reconnecting portal stream (attempt %d)\n", attempt);
        }
        if (atomic_load(&c->stop_req) || !tr_portal_ready()) {
            break;
        }
        tr_portal_stream_t st;
        int fd = -1;
        if (tr_portal_pick_stream(have_pos, px, py, &st) != 0 ||
            (fd = tr_portal_open_pipewire_remote()) < 0) {
            fprintf(stderr, "[capture] no portal stream for display '%s'\n", c->display_id);
            break;
        }
        if (!run_stream(c, &st, fd)) {
            break;
        }
    }

    tr_portal_release();
    return NULL;
}

tr_portal_capture_t *tr_portal_capture_create(const char *display_id, int target_fps,
                                              tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                              void *userdata) {
    if (!on_frame) {
        return NULL;
    }
    struct tr_portal_capture *c = (struct tr_portal_capture *)calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    if (display_id) {
        snprintf(c->display_id, sizeof(c->display_id), "%s", display_id);
    }
    c->target_fps = target_fps;
    c->on_frame = on_frame;
    c->on_cursor = on_cursor;
    c->userdata = userdata;
    atomic_init(&c->stop_req, false);
    atomic_init(&c->settle_req, false);
    atomic_init(&c->show_cursor, false);
    atomic_init(&c->cursor_dirty, false);
    return c;
}

int tr_portal_capture_start(tr_portal_capture_t *c) {
    if (!c || c->started) {
        return -1;
    }
    atomic_store(&c->stop_req, false);
    if (pthread_create(&c->thread, NULL, capture_thread_main, c) != 0) {
        return -1;
    }
    c->started = true;
    return 0;
}

void tr_portal_capture_stop(tr_portal_capture_t *c) {
    if (!c || !c->started) {
        return;
    }
    atomic_store(&c->stop_req, true);
    pthread_join(c->thread, NULL);
    c->started = false;
}

void tr_portal_capture_set_show_cursor(tr_portal_capture_t *c, bool show) {
    if (c && atomic_exchange(&c->show_cursor, show) != show) {
        atomic_store(&c->cursor_dirty, true);
    }
}

void tr_portal_capture_request_settle(tr_portal_capture_t *c) {
    if (c) {
        atomic_store(&c->settle_req, true);
    }
}

void tr_portal_capture_destroy(tr_portal_capture_t *c) {
    if (!c) {
        return;
    }
    tr_portal_capture_stop(c);
    free(c->frame);
    free(c->composed);
    free(c->cursor_px);
    free(c);
}

#endif /* TAILREMOTE_HAS_PORTAL */
