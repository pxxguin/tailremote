#include "tr_portal.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#if defined(TAILREMOTE_HAS_PORTAL)
#include <systemd/sd-bus.h>
#endif

/* ------------------------------------------------------------------------- */
/* Backend selection (compiled in either way)                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool screencopy;
    bool virtual_pointer;
} wlr_probe_t;

static void probe_global(void *data, struct wl_registry *reg, uint32_t name,
                         const char *iface, uint32_t version) {
    (void)reg;
    (void)name;
    (void)version;
    wlr_probe_t *p = (wlr_probe_t *)data;
    if (strcmp(iface, "zwlr_screencopy_manager_v1") == 0) {
        p->screencopy = true;
    } else if (strcmp(iface, "zwlr_virtual_pointer_manager_v1") == 0) {
        p->virtual_pointer = true;
    }
}

static void probe_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener k_probe_listener = {
    .global = probe_global,
    .global_remove = probe_global_remove,
};

static bool compositor_has_wlr_capture(void) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        return false;
    }
    wlr_probe_t p = {0};
    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (reg) {
        wl_registry_add_listener(reg, &k_probe_listener, &p);
        wl_display_roundtrip(dpy);
        wl_registry_destroy(reg);
    }
    wl_display_disconnect(dpy);
    return p.screencopy && p.virtual_pointer;
}

static pthread_once_t g_backend_once = PTHREAD_ONCE_INIT;
static bool g_backend_portal = false;

static void decide_backend(void) {
    if (!tr_portal_compiled()) {
        g_backend_portal = false;
        return;
    }
    const char *forced = getenv("TAILREMOTE_BACKEND");
    if (forced && strcmp(forced, "portal") == 0) {
        g_backend_portal = true;
        return;
    }
    if (forced && strcmp(forced, "wlr") == 0) {
        g_backend_portal = false;
        return;
    }
    const char *hypr = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (hypr && hypr[0]) {
        g_backend_portal = false;
        return;
    }
    g_backend_portal = !compositor_has_wlr_capture();
}

bool tr_portal_backend_enabled(void) {
    pthread_once(&g_backend_once, decide_backend);
    return g_backend_portal;
}

#if !defined(TAILREMOTE_HAS_PORTAL)

bool tr_portal_compiled(void) { return false; }
int tr_portal_acquire(void) { return -1; }
void tr_portal_release(void) {}
bool tr_portal_ready(void) { return false; }
uint32_t tr_portal_cursor_mode(void) { return 0; }
int tr_portal_streams(tr_portal_stream_t *out, int max_out) {
    (void)out;
    (void)max_out;
    return 0;
}
int tr_portal_pick_stream(bool have_pos, int32_t x, int32_t y, tr_portal_stream_t *out) {
    (void)have_pos;
    (void)x;
    (void)y;
    (void)out;
    return -1;
}
int tr_portal_open_pipewire_remote(void) { return -1; }
void tr_portal_pointer_motion_absolute(uint32_t node_id, double x, double y) {
    (void)node_id;
    (void)x;
    (void)y;
}
void tr_portal_pointer_button(int32_t evdev_button, bool pressed) {
    (void)evdev_button;
    (void)pressed;
}
void tr_portal_pointer_axis(double dx, double dy) {
    (void)dx;
    (void)dy;
}
void tr_portal_keyboard_keycode(int32_t evdev_keycode, bool pressed) {
    (void)evdev_keycode;
    (void)pressed;
}
const char *tr_portal_describe(void) { return "unavailable (built without libsystemd/PipeWire)"; }

#else /* TAILREMOTE_HAS_PORTAL */

#define PORTAL_BUS_NAME   "org.freedesktop.portal.Desktop"
#define PORTAL_OBJ_PATH   "/org/freedesktop/portal/desktop"
#define PORTAL_IFACE_RD   "org.freedesktop.portal.RemoteDesktop"
#define PORTAL_IFACE_SC   "org.freedesktop.portal.ScreenCast"
#define PORTAL_IFACE_REQ  "org.freedesktop.portal.Request"
#define PORTAL_IFACE_SESS "org.freedesktop.portal.Session"

/* RemoteDesktop device types */
#define PORTAL_DEVICE_KEYBOARD 1u
#define PORTAL_DEVICE_POINTER  2u
/* ScreenCast source types */
#define PORTAL_SOURCE_MONITOR  1u
/* persist_mode: until explicitly revoked */
#define PORTAL_PERSIST_PERSISTENT 2u

#define PORTAL_CALL_TIMEOUT_US     (10ull * 1000000ull)
#define PORTAL_DIALOG_TIMEOUT_US   (180ull * 1000000ull)

typedef struct {
    pthread_mutex_t mu;
    sd_bus *bus;
    char sender[128];        /* unique name, ':' dropped and '.' -> '_' */
    char session[256];       /* session object path */
    sd_bus_slot *closed_slot;
    atomic_bool ready;
    int refs;
    uint32_t token_seq;
    uint32_t cursor_mode;
    uint32_t rd_version;
    tr_portal_stream_t streams[TR_PORTAL_MAX_STREAMS];
    int stream_count;
    char last_error[160];
} portal_state_t;

static portal_state_t g = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
};

bool tr_portal_compiled(void) { return true; }

static void set_error(const char *fmt, const char *detail) {
    snprintf(g.last_error, sizeof(g.last_error), fmt, detail ? detail : "");
    fprintf(stderr, "[portal] %s\n", g.last_error);
}

/* ---- restore token persistence ----------------------------------------- */

static bool token_path(char *out, size_t cap, bool create_dirs) {
    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char base[512];
    if (state && state[0] == '/') {
        snprintf(base, sizeof(base), "%s", state);
    } else if (home && home[0]) {
        snprintf(base, sizeof(base), "%s/.local/state", home);
        if (create_dirs) {
            char local[512];
            snprintf(local, sizeof(local), "%s/.local", home);
            (void)mkdir(local, 0755);
        }
    } else {
        return false;
    }
    if (create_dirs) {
        (void)mkdir(base, 0755);
    }
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/tailremote", base);
    if (create_dirs) {
        (void)mkdir(dir, 0700);
    }
    int n = snprintf(out, cap, "%s/portal-restore-token", dir);
    return n > 0 && (size_t)n < cap;
}

static void load_restore_token(char *out, size_t cap) {
    out[0] = '\0';
    char path[700];
    if (!token_path(path, sizeof(path), false)) {
        return;
    }
    FILE *f = fopen(path, "re");
    if (!f) {
        return;
    }
    if (fgets(out, (int)cap, f)) {
        out[strcspn(out, "\r\n")] = '\0';
    } else {
        out[0] = '\0';
    }
    fclose(f);
}

static void save_restore_token(const char *token) {
    char path[700];
    if (!token_path(path, sizeof(path), true)) {
        return;
    }
    if (!token || !token[0]) {
        (void)unlink(path);
        return;
    }
    char tmp[720];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return;
    }
    size_t len = strlen(token);
    bool ok = write(fd, token, len) == (ssize_t)len && write(fd, "\n", 1) == 1;
    close(fd);
    if (!ok || rename(tmp, path) != 0) {
        (void)unlink(tmp);
    }
}

/* ---- bus helpers ----------------------------------------------------------- */

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static int bus_open_locked(void) {
    if (g.bus) {
        return 0;
    }
    int r = sd_bus_open_user(&g.bus);
    if (r < 0) {
        g.bus = NULL;
        set_error("cannot connect to the session bus%s", "");
        return r;
    }
    const char *unique = NULL;
    r = sd_bus_get_unique_name(g.bus, &unique);
    if (r < 0 || !unique) {
        sd_bus_flush_close_unref(g.bus);
        g.bus = NULL;
        return r < 0 ? r : -EIO;
    }
    size_t j = 0;
    for (const char *p = unique + (unique[0] == ':' ? 1 : 0); *p && j + 1 < sizeof(g.sender); ++p) {
        g.sender[j++] = (*p == '.') ? '_' : *p;
    }
    g.sender[j] = '\0';

    uint32_t ver = 0;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (sd_bus_get_property_trivial(g.bus, PORTAL_BUS_NAME, PORTAL_OBJ_PATH, PORTAL_IFACE_RD,
                                    "version", &err, 'u', &ver) >= 0) {
        g.rd_version = ver;
    }
    sd_bus_error_free(&err);
    return 0;
}

static void next_token(char *out, size_t cap) {
    snprintf(out, cap, "tailremote%u_%u", (unsigned)getpid(), ++g.token_seq);
}

typedef struct {
    bool done;
    uint32_t response;
    sd_bus_message *results; /* ref'd, positioned at the a{sv} */
} request_wait_t;

static int on_request_response(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    request_wait_t *w = (request_wait_t *)userdata;
    uint32_t response = 2;
    if (sd_bus_message_read(m, "u", &response) < 0) {
        response = 2;
    }
    w->response = response;
    w->results = sd_bus_message_ref(m);
    w->done = true;
    return 0;
}

/*
 * Call a portal method that returns a Request handle and wait for its
 * Response signal. `m` must already carry every argument except the trailing
 * options dict is expected to include handle_token == token. On success
 * *out_results holds the signal (positioned at the results dict) and the
 * caller unrefs it.
 */
static int portal_request_locked(sd_bus_message *m, const char *token, uint64_t timeout_us,
                                 sd_bus_message **out_results) {
    char req_path[512];
    snprintf(req_path, sizeof(req_path), PORTAL_OBJ_PATH "/request/%s/%s", g.sender, token);

    request_wait_t w = {0};
    sd_bus_slot *slot = NULL;
    int r = sd_bus_match_signal(g.bus, &slot, PORTAL_BUS_NAME, req_path, PORTAL_IFACE_REQ,
                                "Response", on_request_response, &w);
    if (r < 0) {
        return r;
    }

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    r = sd_bus_call(g.bus, m, PORTAL_CALL_TIMEOUT_US, &err, &reply);
    if (r < 0) {
        set_error("portal call failed: %s", err.message ? err.message : strerror(-r));
        sd_bus_error_free(&err);
        sd_bus_slot_unref(slot);
        return r;
    }
    sd_bus_message_unref(reply);
    sd_bus_error_free(&err);

    const uint64_t deadline = mono_us() + timeout_us;
    while (!w.done) {
        r = sd_bus_process(g.bus, NULL);
        if (r < 0) {
            break;
        }
        if (r > 0) {
            continue;
        }
        uint64_t now = mono_us();
        if (now >= deadline) {
            r = -ETIMEDOUT;
            break;
        }
        r = sd_bus_wait(g.bus, deadline - now);
        if (r < 0 && r != -EINTR) {
            break;
        }
    }
    sd_bus_slot_unref(slot);

    if (!w.done) {
        set_error("portal request timed out%s", "");
        return r < 0 ? r : -ETIMEDOUT;
    }
    if (w.response != 0) {
        sd_bus_message_unref(w.results);
        set_error("%s", w.response == 1 ? "portal request cancelled by the user"
                                        : "portal request failed");
        return -EACCES;
    }
    *out_results = w.results;
    return 0;
}

/* Iterate an a{sv}; for each key call cb, which must consume the variant. */
typedef int (*dict_entry_cb)(sd_bus_message *m, const char *key, void *userdata);

static int read_dict(sd_bus_message *m, dict_entry_cb cb, void *userdata) {
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) {
        return r;
    }
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key = NULL;
        r = sd_bus_message_read(m, "s", &key);
        if (r < 0) {
            return r;
        }
        r = cb(m, key, userdata);
        if (r == 0) {
            r = sd_bus_message_skip(m, "v");
        }
        if (r < 0) {
            return r;
        }
        r = sd_bus_message_exit_container(m);
        if (r < 0) {
            return r;
        }
    }
    if (r < 0) {
        return r;
    }
    return sd_bus_message_exit_container(m);
}

/* Returns 1 if consumed, 0 if the caller should skip it. */
static int read_variant_string(sd_bus_message *m, char *out, size_t cap) {
    const char *contents = NULL;
    char type = 0;
    if (sd_bus_message_peek_type(m, &type, &contents) < 0 || type != 'v' || !contents ||
        (strcmp(contents, "s") != 0 && strcmp(contents, "o") != 0)) {
        return 0;
    }
    const char *s = NULL;
    int r = sd_bus_message_read(m, "v", contents, &s);
    if (r < 0) {
        return r;
    }
    snprintf(out, cap, "%s", s ? s : "");
    return 1;
}

static int session_result_cb(sd_bus_message *m, const char *key, void *userdata) {
    if (strcmp(key, "session_handle") == 0) {
        return read_variant_string(m, (char *)userdata, sizeof(g.session));
    }
    return 0;
}

static int stream_props_cb(sd_bus_message *m, const char *key, void *userdata) {
    tr_portal_stream_t *s = (tr_portal_stream_t *)userdata;
    if (strcmp(key, "position") == 0 || strcmp(key, "size") == 0) {
        int32_t a = 0, b = 0;
        int r = sd_bus_message_read(m, "v", "(ii)", &a, &b);
        if (r < 0) {
            return r;
        }
        if (key[0] == 'p') {
            s->x = a;
            s->y = b;
        } else {
            s->width = a;
            s->height = b;
        }
        return 1;
    }
    return 0;
}

typedef struct {
    char restore_token[512];
    uint32_t devices;
} start_result_t;

static int start_result_cb(sd_bus_message *m, const char *key, void *userdata) {
    start_result_t *res = (start_result_t *)userdata;
    if (strcmp(key, "restore_token") == 0) {
        return read_variant_string(m, res->restore_token, sizeof(res->restore_token));
    }
    if (strcmp(key, "devices") == 0) {
        int r = sd_bus_message_read(m, "v", "u", &res->devices);
        return r < 0 ? r : 1;
    }
    if (strcmp(key, "streams") == 0) {
        int r = sd_bus_message_enter_container(m, 'v', "a(ua{sv})");
        if (r < 0) return r;
        r = sd_bus_message_enter_container(m, 'a', "(ua{sv})");
        if (r < 0) return r;
        g.stream_count = 0;
        while ((r = sd_bus_message_enter_container(m, 'r', "ua{sv}")) > 0) {
            tr_portal_stream_t s;
            memset(&s, 0, sizeof(s));
            r = sd_bus_message_read(m, "u", &s.node_id);
            if (r < 0) return r;
            r = read_dict(m, stream_props_cb, &s);
            if (r < 0) return r;
            r = sd_bus_message_exit_container(m);
            if (r < 0) return r;
            if (g.stream_count < TR_PORTAL_MAX_STREAMS) {
                g.streams[g.stream_count++] = s;
            }
        }
        if (r < 0) return r;
        r = sd_bus_message_exit_container(m);
        if (r < 0) return r;
        r = sd_bus_message_exit_container(m);
        return r < 0 ? r : 1;
    }
    return 0;
}

static int on_session_closed(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)m;
    (void)userdata;
    (void)ret_error;
    fprintf(stderr, "[portal] session closed by the desktop\n");
    atomic_store(&g.ready, false);
    g.session[0] = '\0';
    g.stream_count = 0;
    return 0;
}

static void close_session_locked(void) {
    atomic_store(&g.ready, false);
    if (g.closed_slot) {
        sd_bus_slot_unref(g.closed_slot);
        g.closed_slot = NULL;
    }
    if (g.bus && g.session[0]) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        (void)sd_bus_call_method(g.bus, PORTAL_BUS_NAME, g.session, PORTAL_IFACE_SESS, "Close",
                                 &err, NULL, "");
        sd_bus_error_free(&err);
    }
    g.session[0] = '\0';
    g.stream_count = 0;
}

static uint32_t choose_cursor_mode_locked(void) {
    uint32_t avail = 0;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (sd_bus_get_property_trivial(g.bus, PORTAL_BUS_NAME, PORTAL_OBJ_PATH, PORTAL_IFACE_SC,
                                    "AvailableCursorModes", &err, 'u', &avail) < 0) {
        avail = 0;
    }
    sd_bus_error_free(&err);
    if (avail & TR_PORTAL_CURSOR_METADATA) return TR_PORTAL_CURSOR_METADATA;
    if (avail & TR_PORTAL_CURSOR_HIDDEN) return TR_PORTAL_CURSOR_HIDDEN;
    if (avail & TR_PORTAL_CURSOR_EMBEDDED) return TR_PORTAL_CURSOR_EMBEDDED;
    return 0;
}

static int start_session_locked(void) {
    int r = bus_open_locked();
    if (r < 0) {
        return r;
    }

    char token[64];
    char session_token[64];
    sd_bus_message *m = NULL;
    sd_bus_message *res = NULL;

    /* CreateSession */
    next_token(token, sizeof(token));
    next_token(session_token, sizeof(session_token));
    r = sd_bus_message_new_method_call(g.bus, &m, PORTAL_BUS_NAME, PORTAL_OBJ_PATH,
                                       PORTAL_IFACE_RD, "CreateSession");
    if (r >= 0) {
        r = sd_bus_message_append(m, "a{sv}", 2, "handle_token", "s", token,
                                  "session_handle_token", "s", session_token);
    }
    if (r >= 0) {
        r = portal_request_locked(m, token, PORTAL_CALL_TIMEOUT_US, &res);
    }
    m = sd_bus_message_unref(m);
    if (r < 0) {
        return r;
    }
    g.session[0] = '\0';
    r = read_dict(res, session_result_cb, g.session);
    res = sd_bus_message_unref(res);
    if (r < 0 || !g.session[0]) {
        set_error("portal returned no session handle%s", "");
        return r < 0 ? r : -EIO;
    }

    (void)sd_bus_match_signal(g.bus, &g.closed_slot, PORTAL_BUS_NAME, g.session,
                              PORTAL_IFACE_SESS, "Closed", on_session_closed, NULL);

    /* SelectDevices (keyboard + pointer), persisted across restarts. */
    char restore[512];
    load_restore_token(restore, sizeof(restore));
    next_token(token, sizeof(token));
    r = sd_bus_message_new_method_call(g.bus, &m, PORTAL_BUS_NAME, PORTAL_OBJ_PATH,
                                       PORTAL_IFACE_RD, "SelectDevices");
    if (r >= 0) {
        r = sd_bus_message_append(m, "o", g.session);
    }
    if (r >= 0) {
        if (g.rd_version >= 2) {
            if (restore[0]) {
                r = sd_bus_message_append(m, "a{sv}", 4, "handle_token", "s", token,
                                          "types", "u", PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER,
                                          "persist_mode", "u", PORTAL_PERSIST_PERSISTENT,
                                          "restore_token", "s", restore);
            } else {
                r = sd_bus_message_append(m, "a{sv}", 3, "handle_token", "s", token,
                                          "types", "u", PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER,
                                          "persist_mode", "u", PORTAL_PERSIST_PERSISTENT);
            }
        } else {
            r = sd_bus_message_append(m, "a{sv}", 2, "handle_token", "s", token,
                                      "types", "u", PORTAL_DEVICE_KEYBOARD | PORTAL_DEVICE_POINTER);
        }
    }
    if (r >= 0) {
        r = portal_request_locked(m, token, PORTAL_CALL_TIMEOUT_US, &res);
    }
    m = sd_bus_message_unref(m);
    res = sd_bus_message_unref(res);
    if (r < 0) {
        close_session_locked();
        return r;
    }

    /* SelectSources (monitors) on the same session. */
    g.cursor_mode = choose_cursor_mode_locked();
    next_token(token, sizeof(token));
    r = sd_bus_message_new_method_call(g.bus, &m, PORTAL_BUS_NAME, PORTAL_OBJ_PATH,
                                       PORTAL_IFACE_SC, "SelectSources");
    if (r >= 0) {
        r = sd_bus_message_append(m, "o", g.session);
    }
    if (r >= 0) {
        if (g.cursor_mode) {
            r = sd_bus_message_append(m, "a{sv}", 4, "handle_token", "s", token,
                                      "types", "u", PORTAL_SOURCE_MONITOR,
                                      "multiple", "b", 1,
                                      "cursor_mode", "u", g.cursor_mode);
        } else {
            r = sd_bus_message_append(m, "a{sv}", 3, "handle_token", "s", token,
                                      "types", "u", PORTAL_SOURCE_MONITOR,
                                      "multiple", "b", 1);
        }
    }
    if (r >= 0) {
        r = portal_request_locked(m, token, PORTAL_CALL_TIMEOUT_US, &res);
    }
    m = sd_bus_message_unref(m);
    res = sd_bus_message_unref(res);
    if (r < 0) {
        close_session_locked();
        return r;
    }

    /* Start: shows the share dialog unless the restore token is accepted. */
    next_token(token, sizeof(token));
    r = sd_bus_message_new_method_call(g.bus, &m, PORTAL_BUS_NAME, PORTAL_OBJ_PATH,
                                       PORTAL_IFACE_RD, "Start");
    if (r >= 0) {
        r = sd_bus_message_append(m, "os", g.session, "");
    }
    if (r >= 0) {
        r = sd_bus_message_append(m, "a{sv}", 1, "handle_token", "s", token);
    }
    if (r >= 0) {
        r = portal_request_locked(m, token, PORTAL_DIALOG_TIMEOUT_US, &res);
    }
    m = sd_bus_message_unref(m);
    if (r < 0) {
        if (r == -EACCES && restore[0]) {
            /* A stale token must not keep failing silently: next run asks again. */
            save_restore_token(NULL);
        }
        close_session_locked();
        return r;
    }
    start_result_t sr;
    memset(&sr, 0, sizeof(sr));
    g.stream_count = 0;
    r = read_dict(res, start_result_cb, &sr);
    res = sd_bus_message_unref(res);
    if (r < 0 || g.stream_count == 0) {
        set_error("portal session started without any screen stream%s", "");
        close_session_locked();
        return r < 0 ? r : -ENODEV;
    }
    if (sr.restore_token[0]) {
        save_restore_token(sr.restore_token);
    }
    if ((sr.devices & PORTAL_DEVICE_POINTER) == 0 || (sr.devices & PORTAL_DEVICE_KEYBOARD) == 0) {
        fprintf(stderr, "[portal] warning: remote input limited (devices=0x%x)\n", sr.devices);
    }
    fprintf(stderr, "[portal] session ready: %d stream(s), cursor_mode=%u\n",
            g.stream_count, g.cursor_mode);
    g.last_error[0] = '\0';
    atomic_store(&g.ready, true);
    return 0;
}

/* Drain replies to fire-and-forget calls and pick up Closed signals. */
static void pump_locked(void) {
    if (!g.bus) {
        return;
    }
    for (int i = 0; i < 64; ++i) {
        if (sd_bus_process(g.bus, NULL) <= 0) {
            break;
        }
    }
}

int tr_portal_acquire(void) {
    pthread_mutex_lock(&g.mu);
    pump_locked();
    int r = 0;
    if (!atomic_load(&g.ready)) {
        if (g.session[0]) {
            close_session_locked();
        }
        r = start_session_locked();
    }
    if (r == 0) {
        g.refs++;
    }
    pthread_mutex_unlock(&g.mu);
    return r;
}

void tr_portal_release(void) {
    pthread_mutex_lock(&g.mu);
    if (g.refs > 0 && --g.refs == 0) {
        close_session_locked();
        pump_locked();
    }
    pthread_mutex_unlock(&g.mu);
}

bool tr_portal_ready(void) {
    return atomic_load(&g.ready);
}

uint32_t tr_portal_cursor_mode(void) {
    pthread_mutex_lock(&g.mu);
    uint32_t mode = g.cursor_mode;
    pthread_mutex_unlock(&g.mu);
    return mode;
}

int tr_portal_streams(tr_portal_stream_t *out, int max_out) {
    if (!out || max_out <= 0) {
        return 0;
    }
    pthread_mutex_lock(&g.mu);
    int n = g.stream_count < max_out ? g.stream_count : max_out;
    memcpy(out, g.streams, (size_t)n * sizeof(*out));
    pthread_mutex_unlock(&g.mu);
    return n;
}

int tr_portal_pick_stream(bool have_pos, int32_t x, int32_t y, tr_portal_stream_t *out) {
    if (!out) {
        return -1;
    }
    pthread_mutex_lock(&g.mu);
    int idx = -1;
    if (have_pos) {
        for (int i = 0; i < g.stream_count; ++i) {
            if (g.streams[i].x == x && g.streams[i].y == y) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0 && g.stream_count > 0) {
        idx = 0;
    }
    if (idx >= 0) {
        *out = g.streams[idx];
    }
    pthread_mutex_unlock(&g.mu);
    return idx >= 0 ? 0 : -1;
}

int tr_portal_open_pipewire_remote(void) {
    int fd = -1;
    pthread_mutex_lock(&g.mu);
    if (g.bus && g.session[0] && atomic_load(&g.ready)) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_message *reply = NULL;
        int r = sd_bus_call_method(g.bus, PORTAL_BUS_NAME, PORTAL_OBJ_PATH, PORTAL_IFACE_SC,
                                   "OpenPipeWireRemote", &err, &reply, "oa{sv}", g.session, 0);
        if (r >= 0) {
            int bus_fd = -1;
            if (sd_bus_message_read(reply, "h", &bus_fd) >= 0 && bus_fd >= 0) {
                fd = fcntl(bus_fd, F_DUPFD_CLOEXEC, 3);
            }
        } else {
            set_error("OpenPipeWireRemote failed: %s", err.message ? err.message : strerror(-r));
        }
        sd_bus_message_unref(reply);
        sd_bus_error_free(&err);
    }
    pthread_mutex_unlock(&g.mu);
    return fd;
}

/*
 * Input notifications are sent without waiting for a reply so pointer motion
 * never stalls on a D-Bus round trip; replies are drained on the next call.
 */
static void notify_send_locked(sd_bus_message *m) {
    (void)sd_bus_message_set_expect_reply(m, 0);
    (void)sd_bus_send(g.bus, m, NULL);
    (void)sd_bus_flush(g.bus);
    pump_locked();
}

#define NOTIFY_BEGIN(method)                                                              \
    if (!atomic_load(&g.ready)) return;                                                   \
    pthread_mutex_lock(&g.mu);                                                            \
    sd_bus_message *m = NULL;                                                             \
    if (g.bus && g.session[0] &&                                                          \
        sd_bus_message_new_method_call(g.bus, &m, PORTAL_BUS_NAME, PORTAL_OBJ_PATH,       \
                                       PORTAL_IFACE_RD, method) >= 0) {

#define NOTIFY_END()                                                                      \
    }                                                                                     \
    sd_bus_message_unref(m);                                                              \
    pthread_mutex_unlock(&g.mu);

void tr_portal_pointer_motion_absolute(uint32_t node_id, double x, double y) {
    NOTIFY_BEGIN("NotifyPointerMotionAbsolute")
    if (sd_bus_message_append(m, "oa{sv}udd", g.session, 0, node_id, x, y) >= 0) {
        notify_send_locked(m);
    }
    NOTIFY_END()
}

void tr_portal_pointer_button(int32_t evdev_button, bool pressed) {
    NOTIFY_BEGIN("NotifyPointerButton")
    if (sd_bus_message_append(m, "oa{sv}iu", g.session, 0, evdev_button,
                              pressed ? 1u : 0u) >= 0) {
        notify_send_locked(m);
    }
    NOTIFY_END()
}

void tr_portal_pointer_axis(double dx, double dy) {
    NOTIFY_BEGIN("NotifyPointerAxis")
    if (sd_bus_message_append(m, "oa{sv}dd", g.session, 1, "finish", "b", 1, dx, dy) >= 0) {
        notify_send_locked(m);
    }
    NOTIFY_END()
}

void tr_portal_keyboard_keycode(int32_t evdev_keycode, bool pressed) {
    NOTIFY_BEGIN("NotifyKeyboardKeycode")
    if (sd_bus_message_append(m, "oa{sv}iu", g.session, 0, evdev_keycode,
                              pressed ? 1u : 0u) >= 0) {
        notify_send_locked(m);
    }
    NOTIFY_END()
}

const char *tr_portal_describe(void) {
    static char buf[256];
    if (pthread_mutex_trylock(&g.mu) != 0) {
        /* Session setup holds the lock while the share dialog is open. */
        return "starting (waiting for the screen share dialog)";
    }
    if (atomic_load(&g.ready)) {
        snprintf(buf, sizeof(buf), "active (%d stream%s)", g.stream_count,
                 g.stream_count == 1 ? "" : "s");
    } else if (g.last_error[0]) {
        snprintf(buf, sizeof(buf), "idle (last error: %s)", g.last_error);
    } else {
        char path[700];
        bool have_token = false;
        if (token_path(path, sizeof(path), false)) {
            have_token = access(path, R_OK) == 0;
        }
        snprintf(buf, sizeof(buf), "idle (%s)",
                 have_token ? "share permission remembered"
                            : "share dialog will appear on first connection");
    }
    pthread_mutex_unlock(&g.mu);
    return buf;
}

#endif /* TAILREMOTE_HAS_PORTAL */
