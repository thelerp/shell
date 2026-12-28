#pragma once

#include <QScreen>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lerp::shell {

// Single source of truth for shell actions, aliases, prefix handlers, and shortcut mappings.
class ShellActionRegistry final {
public:
    using ActionHandler = std::function<void(QScreen* screen)>;
    using PrefixHandler = std::function<void(const QString& arg, QScreen* screen)>;

    void registerAction(const QString& id,
                        ActionHandler handler,
                        std::initializer_list<QString> aliases = {}) {
        m_exact[id] = handler;
        for (const QString& alias : aliases) {
            m_exact[alias] = handler;
        }
    }

    void registerPrefix(const QString& prefixWithColon, PrefixHandler handler) {
        m_prefixes.emplace_back(prefixWithColon, std::move(handler));
    }

    void bindShortcut(const QString& shortcutId, const QString& action) {
        m_shortcutMap[shortcutId] = action;
    }

    [[nodiscard]] std::optional<QString> actionForShortcut(const QString& shortcutId) const {
        if (const auto it = m_shortcutMap.find(shortcutId); it != m_shortcutMap.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    [[nodiscard]] bool hasAction(const QString& action) const {
        if (m_exact.contains(action)) return true;
        for (const auto& [prefix, _] : m_prefixes) {
            if (action.startsWith(prefix)) return true;
        }
        return false;
    }

    bool dispatch(const QString& action, QScreen* screen) const {
        if (const auto it = m_exact.find(action); it != m_exact.end()) {
            it->second(screen);
            return true;
        }
        for (const auto& [prefix, fn] : m_prefixes) {
            if (action.startsWith(prefix)) {
                fn(action.sliced(prefix.size()), screen);
                return true;
            }
        }
        return false;
    }

private:
    std::unordered_map<QString, ActionHandler> m_exact;
    std::vector<std::pair<QString, PrefixHandler>> m_prefixes;
    std::unordered_map<QString, QString> m_shortcutMap;
};

} // namespace lerp::shell
