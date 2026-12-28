#pragma once

#include <lerp/core/SchemaKeys.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace lerp::shell::cli {

inline constexpr QLatin1StringView kCliVersion{"1.0.0"};
inline constexpr int kDefaultTimeoutMs = 3000;
inline constexpr int kMinTimeoutMs = 100;
inline constexpr int kMaxTimeoutMs = 60000;
inline constexpr int kRestartPollBudgetMs = 3000;
inline constexpr int kRestartPollIntervalMs = 50;

namespace schema = lerp::core::schema;
inline constexpr std::array<QLatin1StringView, 14> kConfigSections{{
    schema::Appearance::Section,
    schema::Glass::Section,
    schema::Bar::Section,
    schema::Dock::Section,
    schema::Widgets::Section,
    schema::Tokens::Section,
    schema::Plugins::Section,
    schema::Titlebars::Section,
    schema::Input::Section,
    schema::Power::Section,
    schema::Notifications::Section,
    schema::Spotlight::Section,
    schema::System::Section,
    schema::Accessibility::Section,
}};
static_assert(kConfigSections.size() == static_cast<std::size_t>(schema::kSectionCount));

enum class OutputMode {
    Auto,
    Json,
    Pretty,
    Raw,
};

struct CliOptions {
    QString socketPath;
    int timeoutMs = kDefaultTimeoutMs;
    OutputMode outputMode = OutputMode::Auto;
    bool showHelp = false;
    bool showVersion = false;
};

inline constexpr const char* kAnsiReset = "\x1b[0m";
inline constexpr const char* kAnsiBold = "\x1b[1m";
inline constexpr const char* kAnsiDim = "\x1b[2m";
inline constexpr const char* kAnsiRed = "\x1b[31m";
inline constexpr const char* kAnsiGreen = "\x1b[32m";
inline constexpr const char* kAnsiYellow = "\x1b[33m";
inline constexpr const char* kAnsiCyan = "\x1b[36m";

struct Cell {
    QString text;
    const char* ansi = nullptr;
};

struct IpcCallResult {
    bool transportOk = false;
    bool ok = false;
    QString payload;
    QString error;
    int exitCode = 0;
};

// Formatting & output helpers (CliFormat.cpp)
void writeOut(FILE* stream, const QString& text);
void writeLine(FILE* stream, const QString& text);
[[nodiscard]] bool stdoutIsTty() noexcept;
[[nodiscard]] bool useAnsiColor();
[[nodiscard]] QString styled(const QString& text, const char* ansi, bool color);
[[nodiscard]] QString encodeJsonString(const QString& s);
[[nodiscard]] QString formatJsonPretty(const QJsonValue& value);
[[nodiscard]] QString formatJsonPretty(const QJsonDocument& doc);
[[nodiscard]] QString formatJsonCompact(const QJsonDocument& doc);
[[nodiscard]] QString formatJsonCompact(const QJsonObject& obj);
[[nodiscard]] std::optional<QJsonDocument> tryParseJsonDocument(const QString& text);
void emitError(OutputMode mode, const QString& message, bool prefixCli = false);

void renderTable(const QStringList& headers,
                 const std::vector<std::vector<Cell>>& rows,
                 bool color);
[[nodiscard]] QString formatJsonValueCompact(const QJsonValue& val, qsizetype maxLen = 48);
[[nodiscard]] QString formatDurationSeconds(qint64 totalSec);
[[nodiscard]] QString formatKiB(double kib);
void renderKeyValueSummary(const std::vector<std::pair<QString, Cell>>& rows, bool color);
bool renderStatusTty(const QJsonDocument& doc, bool color);
bool renderTargetsTty(const QJsonDocument& doc, bool color);
bool renderPluginsListTty(const QJsonDocument& doc, bool color);
bool renderConfigSectionsTty(const QJsonDocument& doc, bool color);
bool renderConfigSchemaTty(const QJsonDocument& doc, bool color);
bool renderConfigDiffTty(const QJsonDocument& doc, bool color);
void emitIpcSuccess(OutputMode mode, const QStringList& cmdArgs, const QString& payload);

// Help text & topic reference (CliHelp.cpp)
void printMainHelp();
[[nodiscard]] std::optional<QString> helpForTopic(const QString& rawTopic);
int handleHelp(const CliOptions& opts, const QStringList& args);

// Shell completions (CliCompletions.cpp)
[[nodiscard]] QString generateBashCompletions();
[[nodiscard]] QString generateZshCompletions();
[[nodiscard]] QString generateFishCompletions();
int handleCompletions(const CliOptions& opts, const QStringList& args);

// Offline / local plugin dev commands (CliPluginCmds.cpp)
int handlePluginsInspect(const CliOptions& opts, const QStringList& args);
int handlePluginsNew(const CliOptions& opts, const QStringList& args);
int handlePluginsInstall(const CliOptions& opts, const QStringList& args);
int handlePluginsAdd(const CliOptions& opts, const QStringList& args);
int handlePluginsUpdate(const CliOptions& opts, const QStringList& args);
int handlePluginsRemove(const CliOptions& opts, const QStringList& args);

// IPC transport (lerp_shell_ctl.cpp)
[[nodiscard]] QString defaultSocketPath();
[[nodiscard]] QString quoteArg(const QString& arg);
[[nodiscard]] IpcCallResult sendIpcCommand(const QString& socketPath,
                                           const QStringList& rawArgs,
                                           int timeoutMs);

} // namespace lerp::shell::cli
