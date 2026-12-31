#pragma once

#include <QObject>
#include <QString>

#include <memory>

namespace lerp::shell {

struct PolkitAgentImpl;

// Native PolicyKit authentication agent backed by libpolkit-agent-1.
// Registers against the active logind graphical session (including under systemd --user)
// and bridges PolkitAgentSession prompts to the shell's native LerpKit dialog.
class PolkitAgent final : public QObject {
    Q_OBJECT

public:
    explicit PolkitAgent(QObject* parent = nullptr);
    ~PolkitAgent() override;

    bool start();
    void stop();

    void submitResponse(QString response);
    void cancelActive();

    [[nodiscard]] bool hasActiveRequest() const noexcept;

signals:
    void promptRequested(const QString& title,
                         const QString& message,
                         const QString& identityLabel,
                         const QString& promptText,
                         bool echoOn);
    void promptError(const QString& message);
    void promptFinished();

private:
    std::unique_ptr<PolkitAgentImpl> m_impl;
};

} // namespace lerp::shell
