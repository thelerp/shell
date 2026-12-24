#include "platform/IdleWayland.h"

#include "ext-idle-notify-v1-client-protocol.h"

#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

struct IdleWayland {
    struct wl_display* display;
    struct wl_registry* registry;
    struct wl_seat* seat;
    struct ext_idle_notifier_v1* notifier;
    struct ext_idle_notification_v1* notifs[3];
    uint32_t notifier_name;
    uint32_t seat_name;
    int owns_seat;
    IdleWaylandCallback cb;
    void* userdata;
};

static void destroy_notifs(struct IdleWayland* ctx) {
    for (int i = 0; i < 3; ++i) {
        if (ctx->notifs[i]) {
            ext_idle_notification_v1_destroy(ctx->notifs[i]);
            ctx->notifs[i] = NULL;
        }
    }
}

static void on_idled(void* data, struct ext_idle_notification_v1* notif) {
    struct IdleWayland* ctx = (struct IdleWayland*)data;
    if (!ctx || !ctx->cb) return;
    for (int i = 0; i < 3; ++i) {
        if (ctx->notifs[i] == notif) {
            ctx->cb(ctx->userdata, i, 0);
            return;
        }
    }
}

static void on_resumed(void* data, struct ext_idle_notification_v1* notif) {
    struct IdleWayland* ctx = (struct IdleWayland*)data;
    if (!ctx || !ctx->cb) return;
    for (int i = 0; i < 3; ++i) {
        if (ctx->notifs[i] == notif) {
            ctx->cb(ctx->userdata, i, 1);
            return;
        }
    }
}

static const struct ext_idle_notification_v1_listener kNotifListener = {
    .idled = on_idled,
    .resumed = on_resumed,
};

static void on_global(void* data, struct wl_registry* reg, uint32_t name,
                      const char* iface, uint32_t version) {
    struct IdleWayland* ctx = (struct IdleWayland*)data;
    (void)version;
    if (strcmp(iface, ext_idle_notifier_v1_interface.name) == 0 && !ctx->notifier) {
        ctx->notifier = (struct ext_idle_notifier_v1*)wl_registry_bind(
            reg, name, &ext_idle_notifier_v1_interface, 1);
        ctx->notifier_name = name;
    } else if (strcmp(iface, wl_seat_interface.name) == 0 && !ctx->seat) {
        ctx->seat = (struct wl_seat*)wl_registry_bind(reg, name, &wl_seat_interface, 1);
        ctx->seat_name = name;
        ctx->owns_seat = 1;
    }
}

static void on_global_remove(void* data, struct wl_registry* reg, uint32_t name) {
    struct IdleWayland* ctx = (struct IdleWayland*)data;
    (void)reg;
    if (name == ctx->notifier_name && ctx->notifier) {
        destroy_notifs(ctx);
        ext_idle_notifier_v1_destroy(ctx->notifier);
        ctx->notifier = NULL;
        ctx->notifier_name = 0;
    } else if (ctx->owns_seat && name == ctx->seat_name && ctx->seat) {
        destroy_notifs(ctx);
        wl_seat_destroy(ctx->seat);
        ctx->seat = NULL;
        ctx->seat_name = 0;
        ctx->owns_seat = 0;
    }
}

static const struct wl_registry_listener kRegistryListener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

struct IdleWayland* idle_wl_create(struct wl_display* display,
                                   struct wl_seat* seat,
                                   IdleWaylandCallback cb,
                                   void* userdata) {
    if (!display) return NULL;
    struct IdleWayland* ctx = (struct IdleWayland*)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->display = display;
    ctx->seat = seat;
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

void idle_wl_destroy(struct IdleWayland* ctx) {
    if (!ctx) return;
    destroy_notifs(ctx);
    if (ctx->notifier) ext_idle_notifier_v1_destroy(ctx->notifier);
    if (ctx->owns_seat && ctx->seat) wl_seat_destroy(ctx->seat);
    if (ctx->registry) wl_registry_destroy(ctx->registry);
    if (ctx->display) wl_display_flush(ctx->display);
    free(ctx);
}

int idle_wl_is_available(const struct IdleWayland* ctx) {
    return (ctx && ctx->notifier && ctx->seat) ? 1 : 0;
}

void idle_wl_set_timeouts(struct IdleWayland* ctx,
                          uint32_t blank_ms,
                          uint32_t lock_ms,
                          uint32_t suspend_ms) {
    if (!ctx) return;
    destroy_notifs(ctx);
    if (!ctx->notifier || !ctx->seat) return;
    const uint32_t ms[3] = {blank_ms, lock_ms, suspend_ms};
    for (int i = 0; i < 3; ++i) {
        if (ms[i] == 0) continue;
        ctx->notifs[i] = ext_idle_notifier_v1_get_idle_notification(ctx->notifier, ms[i], ctx->seat);
        if (ctx->notifs[i]) {
            ext_idle_notification_v1_add_listener(ctx->notifs[i], &kNotifListener, ctx);
        }
    }
    wl_display_flush(ctx->display);
}
