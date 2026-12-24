#include "platform/ForeignToplevelWayland.h"

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "hyprland-toplevel-mapping-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

struct FtEntry {
    struct FtWayland* owner;
    struct zwlr_foreign_toplevel_handle_v1* handle;
    struct hyprland_toplevel_window_mapping_handle_v1* mapping;
    struct wl_surface* rect_surface;
    uint64_t address;
    int mapped;
    struct FtEntry* next;
};

struct FtWayland {
    struct wl_display* display;
    struct wl_registry* registry;
    struct zwlr_foreign_toplevel_manager_v1* toplevel_manager;
    struct hyprland_toplevel_mapping_manager_v1* mapping_manager;
    uint32_t toplevel_manager_name;
    uint32_t mapping_manager_name;
    struct FtEntry* entries;
    FtWaylandCallback cb;
    void* userdata;
};

static void destroy_entry(struct FtEntry* entry) {
    if (!entry) return;
    if (entry->mapping) {
        hyprland_toplevel_window_mapping_handle_v1_destroy(entry->mapping);
        entry->mapping = NULL;
    }
    if (entry->handle) {
        zwlr_foreign_toplevel_handle_v1_destroy(entry->handle);
        entry->handle = NULL;
    }
    free(entry);
}

static void destroy_all_entries(struct FtWayland* ctx) {
    struct FtEntry* cur = ctx->entries;
    ctx->entries = NULL;
    while (cur) {
        struct FtEntry* next = cur->next;
        destroy_entry(cur);
        cur = next;
    }
}

static void on_mapping_window_address(void* data,
                                      struct hyprland_toplevel_window_mapping_handle_v1* handle,
                                      uint32_t address_hi,
                                      uint32_t address_lo) {
    struct FtEntry* entry = (struct FtEntry*)data;
    if (!entry) {
        if (handle) hyprland_toplevel_window_mapping_handle_v1_destroy(handle);
        return;
    }
    if (entry->mapping == handle) {
        entry->mapping = NULL;
    }
    if (handle) {
        hyprland_toplevel_window_mapping_handle_v1_destroy(handle);
    }

    const uint64_t addr = (((uint64_t)address_hi) << 32) | (uint64_t)address_lo;
    entry->address = addr;
    entry->mapped = (addr != 0) ? 1 : 0;

    if (entry->mapped && entry->owner && entry->owner->cb) {
        entry->owner->cb(entry->owner->userdata, addr, 1);
    }
}

static void on_mapping_failed(void* data,
                              struct hyprland_toplevel_window_mapping_handle_v1* handle) {
    struct FtEntry* entry = (struct FtEntry*)data;
    if (entry && entry->mapping == handle) {
        entry->mapping = NULL;
    }
    if (handle) {
        hyprland_toplevel_window_mapping_handle_v1_destroy(handle);
    }
}

static const struct hyprland_toplevel_window_mapping_handle_v1_listener kMappingListener = {
    .window_address = on_mapping_window_address,
    .failed = on_mapping_failed,
};

static void request_mapping(struct FtWayland* ctx, struct FtEntry* entry) {
    if (!ctx || !ctx->mapping_manager || !entry || !entry->handle || entry->mapped || entry->mapping) {
        return;
    }
    entry->mapping = hyprland_toplevel_mapping_manager_v1_get_window_for_toplevel_wlr(
        ctx->mapping_manager, entry->handle);
    if (entry->mapping) {
        hyprland_toplevel_window_mapping_handle_v1_add_listener(
            entry->mapping, &kMappingListener, entry);
    }
}

static void on_toplevel_title(void* data,
                              struct zwlr_foreign_toplevel_handle_v1* handle,
                              const char* title) {
    (void)data;
    (void)handle;
    (void)title;
}

static void on_toplevel_app_id(void* data,
                               struct zwlr_foreign_toplevel_handle_v1* handle,
                               const char* app_id) {
    (void)data;
    (void)handle;
    (void)app_id;
}

static void on_toplevel_output_enter(void* data,
                                     struct zwlr_foreign_toplevel_handle_v1* handle,
                                     struct wl_output* output) {
    (void)data;
    (void)handle;
    (void)output;
}

static void on_toplevel_output_leave(void* data,
                                     struct zwlr_foreign_toplevel_handle_v1* handle,
                                     struct wl_output* output) {
    (void)data;
    (void)handle;
    (void)output;
}

static void on_toplevel_state(void* data,
                              struct zwlr_foreign_toplevel_handle_v1* handle,
                              struct wl_array* state) {
    (void)data;
    (void)handle;
    (void)state;
}

static void on_toplevel_done(void* data, struct zwlr_foreign_toplevel_handle_v1* handle) {
    (void)data;
    (void)handle;
}

static void on_toplevel_closed(void* data, struct zwlr_foreign_toplevel_handle_v1* handle) {
    struct FtEntry* entry = (struct FtEntry*)data;
    if (!entry) {
        if (handle) zwlr_foreign_toplevel_handle_v1_destroy(handle);
        return;
    }

    struct FtWayland* ctx = entry->owner;
    const int was_mapped = entry->mapped;
    const uint64_t addr = entry->address;

    if (ctx) {
        struct FtEntry** link = &ctx->entries;
        while (*link) {
            if (*link == entry) {
                *link = entry->next;
                break;
            }
            link = &(*link)->next;
        }
    }

    destroy_entry(entry);

    if (ctx && was_mapped && addr != 0 && ctx->cb) {
        ctx->cb(ctx->userdata, addr, 0);
    }
}

static void on_toplevel_parent(void* data,
                               struct zwlr_foreign_toplevel_handle_v1* handle,
                               struct zwlr_foreign_toplevel_handle_v1* parent) {
    (void)data;
    (void)handle;
    (void)parent;
}

static const struct zwlr_foreign_toplevel_handle_v1_listener kToplevelHandleListener = {
    .title = on_toplevel_title,
    .app_id = on_toplevel_app_id,
    .output_enter = on_toplevel_output_enter,
    .output_leave = on_toplevel_output_leave,
    .state = on_toplevel_state,
    .done = on_toplevel_done,
    .closed = on_toplevel_closed,
    .parent = on_toplevel_parent,
};

static void on_manager_toplevel(void* data,
                                struct zwlr_foreign_toplevel_manager_v1* manager,
                                struct zwlr_foreign_toplevel_handle_v1* handle) {
    struct FtWayland* ctx = (struct FtWayland*)data;
    (void)manager;
    if (!ctx || !handle) {
        if (handle) zwlr_foreign_toplevel_handle_v1_destroy(handle);
        return;
    }

    struct FtEntry* entry = (struct FtEntry*)calloc(1, sizeof(*entry));
    if (!entry) {
        zwlr_foreign_toplevel_handle_v1_destroy(handle);
        return;
    }

    entry->owner = ctx;
    entry->handle = handle;
    entry->next = ctx->entries;
    ctx->entries = entry;

    zwlr_foreign_toplevel_handle_v1_add_listener(handle, &kToplevelHandleListener, entry);
    request_mapping(ctx, entry);
}

static void on_manager_finished(void* data,
                                struct zwlr_foreign_toplevel_manager_v1* manager) {
    struct FtWayland* ctx = (struct FtWayland*)data;
    if (ctx && ctx->toplevel_manager == manager) {
        ctx->toplevel_manager = NULL;
        ctx->toplevel_manager_name = 0;
    }
    if (manager) {
        zwlr_foreign_toplevel_manager_v1_destroy(manager);
    }
}

static const struct zwlr_foreign_toplevel_manager_v1_listener kToplevelManagerListener = {
    .toplevel = on_manager_toplevel,
    .finished = on_manager_finished,
};

static void on_global(void* data,
                      struct wl_registry* reg,
                      uint32_t name,
                      const char* iface,
                      uint32_t version) {
    struct FtWayland* ctx = (struct FtWayland*)data;
    if (!ctx || !iface) return;

    if (strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name) == 0 && !ctx->toplevel_manager) {
        const uint32_t bind_ver = version < 3u ? version : 3u;
        ctx->toplevel_manager = (struct zwlr_foreign_toplevel_manager_v1*)wl_registry_bind(
            reg, name, &zwlr_foreign_toplevel_manager_v1_interface, bind_ver);
        if (ctx->toplevel_manager) {
            ctx->toplevel_manager_name = name;
            zwlr_foreign_toplevel_manager_v1_add_listener(
                ctx->toplevel_manager, &kToplevelManagerListener, ctx);
        }
    } else if (strcmp(iface, hyprland_toplevel_mapping_manager_v1_interface.name) == 0
               && !ctx->mapping_manager) {
        ctx->mapping_manager = (struct hyprland_toplevel_mapping_manager_v1*)wl_registry_bind(
            reg, name, &hyprland_toplevel_mapping_manager_v1_interface, 1u);
        if (ctx->mapping_manager) {
            ctx->mapping_manager_name = name;
            for (struct FtEntry* cur = ctx->entries; cur; cur = cur->next) {
                request_mapping(ctx, cur);
            }
        }
    }
}

static void on_global_remove(void* data, struct wl_registry* reg, uint32_t name) {
    struct FtWayland* ctx = (struct FtWayland*)data;
    (void)reg;
    if (!ctx) return;

    if (name == ctx->toplevel_manager_name && ctx->toplevel_manager) {
        destroy_all_entries(ctx);
        zwlr_foreign_toplevel_manager_v1_stop(ctx->toplevel_manager);
        zwlr_foreign_toplevel_manager_v1_destroy(ctx->toplevel_manager);
        ctx->toplevel_manager = NULL;
        ctx->toplevel_manager_name = 0;
    }
    if (name == ctx->mapping_manager_name && ctx->mapping_manager) {
        for (struct FtEntry* cur = ctx->entries; cur; cur = cur->next) {
            if (cur->mapping) {
                hyprland_toplevel_window_mapping_handle_v1_destroy(cur->mapping);
                cur->mapping = NULL;
            }
        }
        hyprland_toplevel_mapping_manager_v1_destroy(ctx->mapping_manager);
        ctx->mapping_manager = NULL;
        ctx->mapping_manager_name = 0;
    }
}

static const struct wl_registry_listener kRegistryListener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

static int has_pending_mappings(const struct FtWayland* ctx) {
    for (const struct FtEntry* cur = ctx ? ctx->entries : NULL; cur; cur = cur->next) {
        if (cur->mapping != NULL) return 1;
    }
    return 0;
}

static struct FtEntry* find_entry_by_address(struct FtWayland* ctx, uint64_t address) {
    if (!ctx || address == 0) return NULL;
    for (struct FtEntry* cur = ctx->entries; cur; cur = cur->next) {
        if (cur->mapped && cur->address == address && cur->handle) {
            return cur;
        }
    }
    return NULL;
}

struct FtWayland* ft_wl_create(struct wl_display* display,
                               FtWaylandCallback cb,
                               void* userdata) {
    if (!display) return NULL;
    struct FtWayland* ctx = (struct FtWayland*)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->display = display;
    ctx->cb = cb;
    ctx->userdata = userdata;
    ctx->registry = wl_display_get_registry(display);
    if (!ctx->registry) {
        free(ctx);
        return NULL;
    }
    wl_registry_add_listener(ctx->registry, &kRegistryListener, ctx);
    wl_display_roundtrip(display);
    if (ctx->toplevel_manager && ctx->mapping_manager) {
        /* Receive initial toplevel list and request their Hyprland addresses. */
        wl_display_roundtrip(display);
        if (has_pending_mappings(ctx)) {
            wl_display_roundtrip(display);
        }
    }
    return ctx;
}

void ft_wl_destroy(struct FtWayland* ctx) {
    if (!ctx) return;
    destroy_all_entries(ctx);
    if (ctx->mapping_manager) {
        hyprland_toplevel_mapping_manager_v1_destroy(ctx->mapping_manager);
        ctx->mapping_manager = NULL;
    }
    if (ctx->toplevel_manager) {
        zwlr_foreign_toplevel_manager_v1_stop(ctx->toplevel_manager);
        zwlr_foreign_toplevel_manager_v1_destroy(ctx->toplevel_manager);
        ctx->toplevel_manager = NULL;
    }
    if (ctx->registry) {
        wl_registry_destroy(ctx->registry);
        ctx->registry = NULL;
    }
    if (ctx->display) {
        wl_display_flush(ctx->display);
    }
    free(ctx);
}

int ft_wl_is_available(const struct FtWayland* ctx) {
    return (ctx && ctx->toplevel_manager && ctx->mapping_manager) ? 1 : 0;
}

int ft_wl_has_address(const struct FtWayland* ctx, uint64_t address) {
    if (!ctx || address == 0) return 0;
    for (const struct FtEntry* cur = ctx->entries; cur; cur = cur->next) {
        if (cur->mapped && cur->address == address && cur->handle) {
            return 1;
        }
    }
    return 0;
}

int ft_wl_set_rectangle(struct FtWayland* ctx,
                        uint64_t address,
                        struct wl_surface* surface,
                        int x,
                        int y,
                        int width,
                        int height) {
    if (!ctx || address == 0 || !surface || width <= 0 || height <= 0) return 0;
    struct FtEntry* entry = find_entry_by_address(ctx, address);
    if (!entry) return 0;

    zwlr_foreign_toplevel_handle_v1_set_rectangle(entry->handle, surface, x, y, width, height);
    entry->rect_surface = surface;
    if (ctx->display) {
        wl_display_flush(ctx->display);
    }
    return 1;
}

int ft_wl_clear_rectangle(struct FtWayland* ctx,
                          uint64_t address,
                          struct wl_surface* surface) {
    if (!ctx || address == 0 || !surface) return 0;
    struct FtEntry* entry = find_entry_by_address(ctx, address);
    if (!entry) return 0;
    if (entry->rect_surface && entry->rect_surface != surface) {
        return 0;
    }

    zwlr_foreign_toplevel_handle_v1_set_rectangle(entry->handle, surface, 0, 0, 0, 0);
    entry->rect_surface = NULL;
    if (ctx->display) {
        wl_display_flush(ctx->display);
    }
    return 1;
}
