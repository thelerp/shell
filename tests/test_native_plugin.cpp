#include "plugins/PluginApi.hpp"

#include <QColor>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <algorithm>

namespace {

using namespace lerp::shell::plugin;
using namespace Qt::StringLiterals;

class SampleNativePlugin final : public PluginBase {
public:
    void onShutdown() override { m_serviceRunning = false; }

    void startService() override {
        m_serviceRunning = true;
        notifyChanged(PluginChange::Service);
    }

    void stopService() override {
        m_serviceRunning = false;
        notifyChanged(PluginChange::Service);
    }

    [[nodiscard]] bool isServiceRunning() const override {
        return m_serviceRunning;
    }

    [[nodiscard]] QJsonObject serviceStatus() const override {
        return QJsonObject{
            {u"running"_s, m_serviceRunning},
            {u"active"_s, m_active},
            {u"pings"_s, m_pings},
        };
    }

    [[nodiscard]] BarWidgetState barWidgetState() const override {
        BarWidgetState state;
        state.text = u"Sample"_s;
        state.icon = u"bolt"_s;
        state.tooltip = m_active ? u"Sample active"_s : u"Sample idle"_s;
        state.active = m_active;
        return state;
    }

    void onBarWidgetClicked(int, const SurfaceAnchor&) override {
        toggleControlTile();
    }

    [[nodiscard]] ControlTileState controlTileState() const override {
        ControlTileState state;
        state.pluginId = resolvedPluginId();
        state.title = u"Sample Toggle"_s;
        state.subtitle = m_active ? u"On"_s : u"Off"_s;
        state.icon = u"bolt"_s;
        state.active = m_active;
        state.value = m_value;
        return state;
    }

    void toggleControlTile() override {
        m_active = !m_active;
        notifyChanged(PluginChange::BarWidget | PluginChange::ControlTile | PluginChange::Menu);
    }

    void setControlTileValue(double value) override {
        m_value = std::clamp(value, 0.0, 1.0);
        notifyChanged(PluginChange::ControlTile);
    }

    [[nodiscard]] QVector<PluginCommandItem> commands() const override {
        PluginCommandItem ping;
        ping.pluginId = resolvedPluginId();
        ping.id = u"ping"_s;
        ping.title = u"Ping Sample"_s;
        ping.subtitle = u"Increment the sample ping counter"_s;
        ping.icon = u"bolt"_s;
        return {ping};
    }

    bool runCommand(const QString& commandId) override {
        if (commandId != u"ping") return false;
        ++m_pings;
        if (hasCtx()) ctx()->setShared(u"pings"_s, m_pings);
        notifyChanged(PluginChange::Commands | PluginChange::Menu);
        return true;
    }

    [[nodiscard]] QVector<PluginSearchResult> searchQuery(const QString& text) const override {
        if (!text.contains(u"sample"_s, Qt::CaseInsensitive)) return {};
        PluginSearchResult result;
        result.pluginId = resolvedPluginId();
        result.id = u"sample-result"_s;
        result.title = u"Sample Native Result"_s;
        result.subtitle = u"Matched query from SampleNativePlugin"_s;
        result.icon = u"bolt"_s;
        result.kind = u"plugin"_s;
        result.score = 1.0;
        return {result};
    }

    bool activateSearchResult(const QString& itemId, const QString&) override {
        if (itemId != u"sample-result") return false;
        if (hasCtx()) ctx()->setShared(u"lastSearchResult"_s, itemId);
        return true;
    }

    [[nodiscard]] QVector<PluginMenuItem> menuItems() const override {
        PluginMenuItem toggleItem;
        toggleItem.id = u"toggle"_s;
        toggleItem.label = u"Toggle Sample"_s;
        toggleItem.subtitle = m_active ? u"On"_s : u"Off"_s;
        toggleItem.icon = u"bolt"_s;
        toggleItem.checked = m_active;

        PluginMenuItem sep;
        sep.id = u"sep"_s;
        sep.separator = true;

        PluginMenuItem pingItem;
        pingItem.id = u"ping"_s;
        pingItem.label = u"Ping"_s;
        pingItem.subtitle = u"Count: %1"_s.arg(m_pings);
        pingItem.icon = u"bolt"_s;

        return {toggleItem, sep, pingItem};
    }

    bool runMenuItem(const QString& itemId) override {
        if (itemId == u"toggle") {
            toggleControlTile();
            return true;
        }
        if (itemId == u"ping") {
            return runCommand(u"ping"_s);
        }
        return false;
    }

    [[nodiscard]] ThemeTokenPatch themeTokens() const override {
        ThemeTokenPatch patch;
        patch.valid = true;
        patch.accent = QColor(u"#8B5CF6"_s);
        return patch;
    }

private:
    [[nodiscard]] QString resolvedPluginId() const {
        return hasCtx() ? ctx()->pluginId() : u"test.sample-native"_s;
    }

    bool m_active = false;
    bool m_serviceRunning = false;
    double m_value = 0.0;
    int m_pings = 0;
};

} // namespace

LERP_DECLARE_PLUGIN(SampleNativePlugin)
