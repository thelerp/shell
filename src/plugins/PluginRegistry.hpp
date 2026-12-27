#pragma once

#include "plugins/PluginTypes.hpp"

#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>

namespace lerp::shell::plugin {

inline constexpr int kHostApiVersion = 1;
inline constexpr int kCircuitBreakerThreshold = 5;
inline constexpr qint64 kCircuitBreakerWindowMs = 60'000;
inline constexpr int kMaxErrorHistory = 10;

// Pure manifest/schema/token/placement utilities (zero QtQuick, directly unit-testable).
[[nodiscard]] QString kindToString(PluginKind kind);
[[nodiscard]] std::optional<PluginKind> stringToKind(QStringView raw);
[[nodiscard]] QString entryPointKeyForKind(PluginKind kind);
[[nodiscard]] bool isKnownCapability(QStringView capability) noexcept;
[[nodiscard]] bool isReservedIpcTarget(QStringView target) noexcept;
[[nodiscard]] QString normalizeBarSection(QStringView raw);
[[nodiscard]] bool isValidPluginId(QStringView id) noexcept;
[[nodiscard]] bool isValidSemver(QStringView version) noexcept;
[[nodiscard]] bool isSafeRelativePath(QStringView path) noexcept;
[[nodiscard]] QString detectSystemLocaleCode();

struct ManifestValidationResult {
    bool ok = false;
    PluginManifest manifest;
    PluginRuntime runtime = PluginRuntime::Invalid;
    QString error;
};

[[nodiscard]] ManifestValidationResult validateManifest(const QJsonObject& json,
                                                        bool builtin,
                                                        const QString& pluginDir = {});

struct SettingCoercionResult {
    bool ok = false;
    QVariant value;
    QString error;
};

[[nodiscard]] SettingCoercionResult coerceSettingValue(const SettingFieldSpec& spec,
                                                       const QVariant& rawValue);

[[nodiscard]] ThemeTokenPatch normalizeThemeTokens(const QVariantMap& raw);

// Per-plugin user config store (~/.config/lerp/plugins/<id>/config.json).
// Lazy activation, 0700 dir, 300ms debounced atomic save, live file watch.
class PluginSettingsStore final : public QObject {
    Q_OBJECT

public:
    PluginSettingsStore(QString pluginId,
                        QString configRoot,
                        QVector<SettingFieldSpec> schema,
                        QVariantMap defaults,
                        QObject* parent = nullptr);
    ~PluginSettingsStore() override;

    [[nodiscard]] QString filePath() const;
    [[nodiscard]] QVariant value(const QString& key) const;
    [[nodiscard]] QVariantMap allValues() const;
    bool setValue(const QString& key, const QVariant& rawValue, QString* errorOut = nullptr);
    void updateSchema(QVector<SettingFieldSpec> schema, QVariantMap defaults);
    void reset();
    void flushNow();

signals:
    void changed(const QString& key);

private:
    enum class DiskState { Missing, Valid, Corrupt };

    void ensureLoaded() const;
    void loadFromDisk() const;
    void scheduleSave();
    void saveToDisk();
    void watchFile() const;

    QString m_pluginId;
    QString m_configRoot;
    QVector<SettingFieldSpec> m_schema;
    QVariantMap m_defaults;
    mutable QVariantMap m_overrides;
    QVariantMap m_pendingWrites;
    mutable bool m_loaded = false;
    mutable DiskState m_diskState = DiskState::Missing;
    mutable QString m_diskError;
    bool m_resetPending = false;
    QTimer m_saveTimer;
    mutable QFileSystemWatcher m_watcher;
};

// Per-plugin ephemeral runtime state ($XDG_STATE_HOME/lerp/plugins/<id>/state.json).
// Lazy activation, 0700 dir, 400ms debounced atomic save.
class PluginStateStore final : public QObject {
    Q_OBJECT

public:
    PluginStateStore(QString pluginId, QString stateRoot, QObject* parent = nullptr);
    ~PluginStateStore() override;

    [[nodiscard]] QString filePath() const;
    [[nodiscard]] QVariant value(const QString& key, const QVariant& fallback = {}) const;
    void setValue(const QString& key, const QVariant& val);
    void clear();
    void flushNow();

private:
    void ensureLoaded() const;
    void saveToDisk();

    QString m_pluginId;
    QString m_stateRoot;
    mutable QVariantMap m_data;
    mutable bool m_loaded = false;
    QTimer m_saveTimer;
};

// Lazy localization catalog loader (translations/en.json + translations/<lang>.json).
class PluginTranslations {
public:
    void configure(QString pluginDir, QString localeCode);
    [[nodiscard]] QString translate(const QString& key, const QVariantMap& vars = {}) const;

private:
    void ensureLoaded() const;

    QString m_pluginDir;
    QString m_localeCode;
    mutable bool m_loaded = false;
    mutable QJsonObject m_fallbackCatalog;
    mutable QJsonObject m_localeCatalog;
};

// Headless registry managing plugin descriptors, enablement, placements, stores, and error circuit breakers.
class PluginRegistry final : public QObject {
    Q_OBJECT

public:
    explicit PluginRegistry(QObject* parent = nullptr);
    ~PluginRegistry() override;

    void setPaths(QString userPluginRoot, QString stateRoot);
    [[nodiscard]] const QString& userPluginRoot() const noexcept { return m_userPluginRoot; }
    [[nodiscard]] const QString& stateRoot() const noexcept { return m_stateRoot; }

    void setSafeMode(bool safeMode);
    [[nodiscard]] bool safeMode() const noexcept { return m_safeMode; }
    void setSessionMode(QString mode);
    [[nodiscard]] const QString& sessionMode() const noexcept { return m_sessionMode; }

    void beginUpdate();
    void endUpdate();

    void registerBuiltinManifest(const PluginManifest& manifest);
    void setPolicyState(const QStringList& enabledIds,
                        const QStringList& disabledIds,
                        const QStringList& trustedClones,
                        const QVector<BarPlacement>& placements);
    void setEnabledLists(const QStringList& enabledIds, const QStringList& disabledIds);
    void setPlacements(const QVector<BarPlacement>& placements);
    void ingestScannedRows(const QVariantList& rows);

    [[nodiscard]] const QVector<PluginDescriptor>& allDescriptors() const noexcept { return m_descriptors; }
    [[nodiscard]] const QStringList& enabledIds() const noexcept { return m_enabledIds; }
    [[nodiscard]] const QStringList& disabledIds() const noexcept { return m_disabledIds; }
    [[nodiscard]] const QVector<BarPlacement>& placements() const noexcept { return m_placements; }
    [[nodiscard]] const PluginDescriptor* find(QStringView id) const noexcept;
    [[nodiscard]] QVector<const PluginDescriptor*> enabledForKind(PluginKind kind) const;
    [[nodiscard]] QVector<const PluginDescriptor*> barWidgetsFor(QStringView section,
                                                                 bool includeErrored = false) const;
    [[nodiscard]] QVector<BarPlacement> effectivePlacements() const;
    [[nodiscard]] QString activeThemePluginId(QStringView configuredThemeId) const;

    // Circuit breaker & hot-reload revision tracking
    // Returns true if this error tripped the circuit breaker (plugin became unhealthy).
    bool recordError(const QString& pluginId,
                     const QString& detail,
                     bool isLoadError = false,
                     qint64 nowMs = -1);
    void clearErrorsAndBumpRevision(const QString& pluginId);
    void clearLoadErrors();

    // Per-plugin stores (owned by registry, created lazily, flushed on cleanup)
    PluginSettingsStore* settingsStore(const QString& pluginId);
    PluginStateStore* stateStore(const QString& pluginId);
    PluginTranslations* translations(const QString& pluginId);
    void flushAllStores();

    // Cross-surface in-memory shared store
    [[nodiscard]] QVariant getShared(const QString& pluginId, const QString& key, const QVariant& fallback = {}) const;
    void setShared(const QString& pluginId, const QString& key, const QVariant& value);
    void clearShared(const QString& pluginId);

signals:
    void registryChanged();
    void pluginTrippedUnhealthy(const QString& pluginId, const QString& reason);
    void pluginSettingChanged(const QString& pluginId, const QString& key);

private:
    struct ErrorTracker {
        QVector<qint64> timestampsMs;
        QStringList history;
        bool unhealthy = false;
        bool isLoadError = false;
        QString runtimeError;
        int revision = 1;
    };

    struct ParsedScanRow {
        QString id;
        QString dir;
        bool builtin = false;
        PluginRuntime runtime = PluginRuntime::Invalid;
        PluginManifest manifest;
        QString error;
    };

    void requestRebuild();
    void rebuildDescriptors();
    [[nodiscard]] bool isEnabledByPolicy(const PluginDescriptor& desc) const;
    [[nodiscard]] bool resolveTrust(const PluginDescriptor& desc) const;
    [[nodiscard]] bool checkStartupBinaries(const PluginManifest& m, QString* missingOut) const;

    QString m_userPluginRoot;
    QString m_stateRoot;
    bool m_safeMode = false;
    QString m_sessionMode = QStringLiteral("user");
    int m_updateDepth = 0;
    bool m_rebuildPending = false;

    QVector<PluginManifest> m_builtins;
    QVector<ParsedScanRow> m_parsedRows;
    QStringList m_enabledIds;
    QStringList m_disabledIds;
    QStringList m_trustedClones;
    QVector<BarPlacement> m_placements;

    QVector<PluginDescriptor> m_descriptors;
    std::unordered_map<QString, qsizetype> m_descriptorIndex;
    QVector<BarPlacement> m_cachedPlacements;
    std::unordered_map<QString, ErrorTracker> m_errorTrackers;
    std::unordered_map<QString, std::unique_ptr<PluginSettingsStore>> m_settingsStores;
    std::unordered_map<QString, std::unique_ptr<PluginStateStore>> m_stateStores;
    std::unordered_map<QString, std::unique_ptr<PluginTranslations>> m_translations;
    std::unordered_map<QString, QVariantMap> m_sharedData;
};

} // namespace lerp::shell::plugin
