#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct wl_display;
struct GsWayland;

typedef void (*GsWaylandCallback)(void* userdata,
                                  const char* app_id,
                                  const char* id,
                                  int pressed);

struct GsWayland* gs_wl_create(struct wl_display* display,
                               GsWaylandCallback cb,
                               void* userdata);
void gs_wl_destroy(struct GsWayland* ctx);
int gs_wl_is_available(const struct GsWayland* ctx);
int gs_wl_register(struct GsWayland* ctx,
                   const char* app_id,
                   const char* id,
                   const char* description,
                   const char* trigger_desc);
void gs_wl_unregister(struct GsWayland* ctx,
                      const char* app_id,
                      const char* id);
void gs_wl_unregister_app(struct GsWayland* ctx,
                          const char* app_id);

#ifdef __cplusplus
}
#endif
