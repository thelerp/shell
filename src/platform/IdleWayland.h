#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct wl_display;
struct wl_seat;
struct IdleWayland;

typedef void (*IdleWaylandCallback)(void* userdata, int kind, int resumed);

/* kind: 0 = blank, 1 = lock, 2 = suspend */
struct IdleWayland* idle_wl_create(struct wl_display* display,
                                   struct wl_seat* seat,
                                   IdleWaylandCallback cb,
                                   void* userdata);
void idle_wl_destroy(struct IdleWayland* ctx);
int idle_wl_is_available(const struct IdleWayland* ctx);
void idle_wl_set_timeouts(struct IdleWayland* ctx,
                          uint32_t blank_ms,
                          uint32_t lock_ms,
                          uint32_t suspend_ms);

#ifdef __cplusplus
}
#endif
