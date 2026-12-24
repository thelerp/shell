#include "platform/GlobalShortcutsWayland.h"

#include "hyprland-global-shortcuts-v1-client-protocol.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

struct GsEntry {
    struct GsWayland* owner;
    struct hyprland_global_shortcut_v1* proxy;
    char* app_id;
    char* id;
    struct GsEntry* next;
};

struct GsWayland {
    struct wl_display* display;
    struct wl_registry* registry;
    struct hyprland_global_shortcuts_manager_v1* manager;
    uint32_t manager_name;
    struct GsEntry* entries;
    GsWaylandCallback cb;
    void* userdata;
};

static char* gs_strdup(const char* src) {
    if (!src) return NULL;
    size_t len = strlen(src) + 1;
    char* copy = (char*)malloc(len);
    if (copy) memcpy(copy, src, len);
    return copy;
}

static void destroy_entry(struct GsEntry* entry) {
    if (!entry) return;
    if (entry->proxy) {
        hyprland_global_shortcut_v1_destroy(entry->proxy);
        entry->proxy = NULL;
    }
    free(entry->app_id);
    free(entry->id);
    free(entry);
}

static void destroy_all_entries(struct GsWayland* ctx) {
    struct GsEntry* cur = ctx->entries;
    ctx->entries = NULL;
    while (cur) {
        struct GsEntry* next = cur->next;
        destroy_entry(cur);
        cur = next;
    }
}

static void on_pressed(void* data,
                       struct hyprland_global_shortcut_v1* shortcut,
                       uint32_t tv_sec_hi,
                       uint32_t tv_sec_lo,
                       uint32_t tv_nsec) {
    struct GsEntry* entry = (struct GsEntry*)data;
    (void)shortcut;
    (void)tv_sec_hi;
    (void)tv_sec_lo;
    (void)tv_nsec;
    if (!entry || !entry->owner || !entry->owner->cb) return;
    entry->owner->cb(entry->owner->userdata, entry->app_id, entry->id, 1);
}

static void on_released(void* data,
                        struct hyprland_global_shortcut_v1* shortcut,
                        uint32_t tv_sec_hi,
                        uint32_t tv_sec_lo,
                        uint32_t tv_nsec) {
    struct GsEntry* entry = (struct GsEntry*)data;
    (void)shortcut;
    (void)tv_sec_hi;
    (void)tv_sec_lo;
    (void)tv_nsec;
    if (!entry || !entry->owner || !entry->owner->cb) return;
    entry->owner->cb(entry->owner->userdata, entry->app_id, entry->id, 0);
}

static const struct hyprland_global_shortcut_v1_listener kShortcutListener = {
    .pressed = on_pressed,
    .released = on_released,
};

static void on_global(void* data,
                      struct wl_registry* reg,
                      uint32_t name,
                      const char* iface,
                      uint32_t version) {
    struct GsWayland* ctx = (struct GsWayland*)data;
    (void)version;
    if (strcmp(iface, hyprland_global_shortcuts_manager_v1_interface.name) == 0 && !ctx->manager) {
        ctx->manager = (struct hyprland_global_shortcuts_manager_v1*)wl_registry_bind(
            reg, name, &hyprland_global_shortcuts_manager_v1_interface, 1);
        ctx->manager_name = name;
    }
}

static void on_global_remove(void* data, struct wl_registry* reg, uint32_t name) {
    struct GsWayland* ctx = (struct GsWayland*)data;
    (void)reg;
    if (name == ctx->manager_name && ctx->manager) {
        destroy_all_entries(ctx);
        hyprland_global_shortcuts_manager_v1_destroy(ctx->manager);
        ctx->manager = NULL;
        ctx->manager_name = 0;
    }
}

static const struct wl_registry_listener kRegistryListener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

struct GsWayland* gs_wl_create(struct wl_display* display,
                               GsWaylandCallback cb,
                               void* userdata) {
    if (!display) return NULL;
    struct GsWayland* ctx = (struct GsWayland*)calloc(1, sizeof(*ctx));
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
    return ctx;
}

void gs_wl_destroy(struct GsWayland* ctx) {
    if (!ctx) return;
    destroy_all_entries(ctx);
    if (ctx->manager) {
        hyprland_global_shortcuts_manager_v1_destroy(ctx->manager);
        ctx->manager = NULL;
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

int gs_wl_is_available(const struct GsWayland* ctx) {
    return (ctx && ctx->manager) ? 1 : 0;
}

int gs_wl_register(struct GsWayland* ctx,
                   const char* app_id,
                   const char* id,
                   const char* description,
                   const char* trigger_desc) {
    if (!ctx || !ctx->manager || !app_id || !*app_id || !id || !*id) return 0;

    for (struct GsEntry* cur = ctx->entries; cur; cur = cur->next) {
        if (strcmp(cur->app_id, app_id) == 0 && strcmp(cur->id, id) == 0) {
            return 1;
        }
    }

    struct GsEntry* entry = (struct GsEntry*)calloc(1, sizeof(*entry));
    if (!entry) return 0;

    entry->app_id = gs_strdup(app_id);
    entry->id = gs_strdup(id);
    if (!entry->app_id || !entry->id) {
        destroy_entry(entry);
        return 0;
    }

    const char* desc = description ? description : "";
    const char* trig = trigger_desc ? trigger_desc : "";
    entry->proxy = hyprland_global_shortcuts_manager_v1_register_shortcut(
        ctx->manager, id, app_id, desc, trig);
    if (!entry->proxy) {
        destroy_entry(entry);
        return 0;
    }

    entry->owner = ctx;
    hyprland_global_shortcut_v1_add_listener(entry->proxy, &kShortcutListener, entry);
    entry->next = ctx->entries;
    ctx->entries = entry;

    if (ctx->display) wl_display_flush(ctx->display);
    return 1;
}

void gs_wl_unregister(struct GsWayland* ctx, const char* app_id, const char* id) {
    if (!ctx || !app_id || !id) return;
    struct GsEntry** link = &ctx->entries;
    int removed = 0;
    while (*link) {
        struct GsEntry* cur = *link;
        if (strcmp(cur->app_id, app_id) == 0 && strcmp(cur->id, id) == 0) {
            *link = cur->next;
            destroy_entry(cur);
            removed = 1;
            break;
        }
        link = &cur->next;
    }
    if (removed && ctx->display) {
        wl_display_flush(ctx->display);
    }
}

void gs_wl_unregister_app(struct GsWayland* ctx, const char* app_id) {
    if (!ctx || !app_id) return;
    struct GsEntry** link = &ctx->entries;
    int removed = 0;
    while (*link) {
        struct GsEntry* cur = *link;
        if (strcmp(cur->app_id, app_id) == 0) {
            *link = cur->next;
            destroy_entry(cur);
            removed = 1;
        } else {
            link = &cur->next;
        }
    }
    if (removed && ctx->display) {
        wl_display_flush(ctx->display);
    }
}
