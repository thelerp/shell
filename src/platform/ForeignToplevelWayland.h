#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct wl_display;
struct wl_surface;
struct FtWayland;

typedef void (*FtWaylandCallback)(void* userdata, uint64_t address, int added);

struct FtWayland* ft_wl_create(struct wl_display* display,
                               FtWaylandCallback cb,
                               void* userdata);
void ft_wl_destroy(struct FtWayland* ctx);
int ft_wl_is_available(const struct FtWayland* ctx);
int ft_wl_has_address(const struct FtWayland* ctx, uint64_t address);
int ft_wl_set_rectangle(struct FtWayland* ctx,
                        uint64_t address,
                        struct wl_surface* surface,
                        int x,
                        int y,
                        int width,
                        int height);
int ft_wl_clear_rectangle(struct FtWayland* ctx,
                          uint64_t address,
                          struct wl_surface* surface);

#ifdef __cplusplus
}
#endif
