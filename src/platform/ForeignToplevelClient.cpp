#include "platform/ForeignToplevelClient.hpp"

#include "platform/ForeignToplevelWayland.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QtGui/qguiapplication_platform.h>

namespace lerp::shell {

ForeignToplevelClient::ForeignToplevelClient(QObject* parent)
    : QObject(parent) {}

ForeignToplevelClient::~ForeignToplevelClient() { stop(); }

bool ForeignToplevelClient::start() {
    stop();
#if QT_CONFIG(wayland)
    auto* guiApp = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (!guiApp) return false;
    auto* waylandApp = guiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!waylandApp || !waylandApp->display()) return false;

    m_wl = ft_wl_create(waylandApp->display(), &ForeignToplevelClient::onWaylandEvent, this);
    if (ft_wl_is_available(m_wl) == 0) {
        stop();
        return false;
    }

    m_available = true;
    emit availableChanged(true);
    emit toplevelsChanged();
    return true;
#else
    return false;
#endif
}

void ForeignToplevelClient::stop() {
    if (m_wl) {
        ft_wl_destroy(m_wl);
        m_wl = nullptr;
    }
    m_changeQueued = false;
    if (m_available) {
        m_available = false;
        emit availableChanged(false);
    }
}

std::uint64_t ForeignToplevelClient::parseWindowAddress(QStringView raw) noexcept {
    QStringView s = raw.trimmed();
    if (s.startsWith(u"0x", Qt::CaseInsensitive)) {
        s = s.sliced(2);
    }
    if (s.isEmpty() || s.size() > 16) return 0;

    std::uint64_t value = 0;
    for (const QChar ch : s) {
        const char16_t u = ch.unicode();
        std::uint64_t digit = 0;
        if (u >= u'0' && u <= u'9') {
            digit = static_cast<std::uint64_t>(u - u'0');
        } else if (u >= u'a' && u <= u'f') {
            digit = static_cast<std::uint64_t>(10 + (u - u'a'));
        } else if (u >= u'A' && u <= u'F') {
            digit = static_cast<std::uint64_t>(10 + (u - u'A'));
        } else {
            return 0;
        }
        value = (value << 4) | digit;
    }
    return value;
}

bool ForeignToplevelClient::hasWindow(std::uint64_t address) const noexcept {
    return m_wl && m_available && address != 0 && ft_wl_has_address(m_wl, address) != 0;
}

bool ForeignToplevelClient::hasWindow(QStringView address) const noexcept {
    return hasWindow(parseWindowAddress(address));
}

bool ForeignToplevelClient::setMinimizeRect(std::uint64_t address,
                                            wl_surface* surface,
                                            const QRect& rect) {
    if (!m_wl || !m_available || address == 0 || !surface
        || rect.width() <= 0 || rect.height() <= 0) {
        return false;
    }
    return ft_wl_set_rectangle(
               m_wl, address, surface, rect.x(), rect.y(), rect.width(), rect.height()) != 0;
}

bool ForeignToplevelClient::setMinimizeRect(QStringView address,
                                            wl_surface* surface,
                                            const QRect& rect) {
    return setMinimizeRect(parseWindowAddress(address), surface, rect);
}

bool ForeignToplevelClient::clearMinimizeRect(std::uint64_t address, wl_surface* surface) {
    if (!m_wl || !m_available || address == 0 || !surface) return false;
    return ft_wl_clear_rectangle(m_wl, address, surface) != 0;
}

bool ForeignToplevelClient::clearMinimizeRect(QStringView address, wl_surface* surface) {
    return clearMinimizeRect(parseWindowAddress(address), surface);
}

void ForeignToplevelClient::onWaylandEvent(void* userdata, std::uint64_t, int) {
    auto* self = static_cast<ForeignToplevelClient*>(userdata);
    if (!self || self->m_changeQueued) return;
    self->m_changeQueued = true;
    QMetaObject::invokeMethod(
        self,
        [self]() {
            self->m_changeQueued = false;
            emit self->toplevelsChanged();
        },
        Qt::QueuedConnection);
}

} // namespace lerp::shell
