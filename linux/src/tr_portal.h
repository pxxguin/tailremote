#pragma once

/*
 * xdg-desktop-portal RemoteDesktop + ScreenCast session (GNOME, KDE and other
 * non-wlroots Wayland desktops such as Ubuntu). One process-wide session is
 * shared by capture (PipeWire streams) and input (Notify* calls) so pointer
 * coordinates always map onto the captured stream.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_PORTAL_MAX_STREAMS 8

typedef struct {
    uint32_t node_id;   /* PipeWire node id */
    int32_t  x;         /* logical position in the compositor layout */
    int32_t  y;
    int32_t  width;     /* logical size (pointer coordinate space) */
    int32_t  height;
} tr_portal_stream_t;

/* Cursor modes (org.freedesktop.portal.ScreenCast AvailableCursorModes bits). */
enum {
    TR_PORTAL_CURSOR_HIDDEN   = 1,
    TR_PORTAL_CURSOR_EMBEDDED = 2,
    TR_PORTAL_CURSOR_METADATA = 4,
};

/* True when the portal backend was compiled in (libsystemd + PipeWire). */
bool tr_portal_compiled(void);

/*
 * True when capture/input should use the portal instead of wlroots protocols.
 * Defaults to the portal on any non-Hyprland session whose compositor lacks
 * zwlr_screencopy_manager_v1; TAILREMOTE_BACKEND=portal|wlr overrides.
 */
bool tr_portal_backend_enabled(void);

/*
 * Start (or join) the shared session. Blocks until the user answers the portal
 * dialog on first use; later sessions are restored silently with the persisted
 * restore token. Returns 0 on success. Each successful call needs a matching
 * tr_portal_release().
 */
int tr_portal_acquire(void);
void tr_portal_release(void);

/* True while a started session is usable for capture and input. */
bool tr_portal_ready(void);

/* Cursor mode negotiated for the active session (TR_PORTAL_CURSOR_*). */
uint32_t tr_portal_cursor_mode(void);

/* Copy the active session's streams. Returns the number written. */
int tr_portal_streams(tr_portal_stream_t *out, int max_out);

/*
 * Pick the stream for a display: match by logical position (x, y) when
 * have_pos is true, else the first stream. Returns 0 and fills *out on success.
 */
int tr_portal_pick_stream(bool have_pos, int32_t x, int32_t y, tr_portal_stream_t *out);

/* OpenPipeWireRemote: returns a new CLOEXEC fd owned by the caller, or -1. */
int tr_portal_open_pipewire_remote(void);

/* RemoteDesktop input injection (no-ops while the session is not ready). */
void tr_portal_pointer_motion_absolute(uint32_t node_id, double x, double y);
void tr_portal_pointer_button(int32_t evdev_button, bool pressed);
void tr_portal_pointer_axis(double dx, double dy);
void tr_portal_keyboard_keycode(int32_t evdev_keycode, bool pressed);

/* Short human-readable state for `tailremote status`. */
const char *tr_portal_describe(void);

#ifdef __cplusplus
}
#endif
