#pragma once

/*
 * Screen capture through the xdg-desktop-portal ScreenCast PipeWire stream,
 * used on desktops without wlroots screencopy (GNOME / Ubuntu, KDE, ...).
 * tr_capture_* in tr_capture_hypr.c forwards here when the portal backend is
 * selected (see tr_portal_backend_enabled()).
 */

#include "tr_capture.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_portal_capture tr_portal_capture_t;

/* Enumerate Wayland outputs via wl_output (no hyprctl). */
int tr_portal_list_displays(tr_display_t *out, int max_out);

tr_portal_capture_t *tr_portal_capture_create(const char *display_id, int target_fps,
                                              tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                              void *userdata);
int tr_portal_capture_start(tr_portal_capture_t *cap);
void tr_portal_capture_stop(tr_portal_capture_t *cap);
void tr_portal_capture_set_show_cursor(tr_portal_capture_t *cap, bool show);
void tr_portal_capture_request_settle(tr_portal_capture_t *cap);
void tr_portal_capture_destroy(tr_portal_capture_t *cap);

#ifdef __cplusplus
}
#endif
