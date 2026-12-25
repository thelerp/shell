#pragma once

#include "panels/PanelConfig.hpp"

#include <QObject>
#include <QPointer>
#include <QScreen>
#include <QString>
#include <QVector>

namespace lerp::shell {

class HyprClient;

class ScreenPool final : public QObject {
    Q_OBJECT

public:
    explicit ScreenPool(HyprClient* hypr = nullptr, QObject* parent = nullptr);

    void rebuild();
    [[nodiscard]] QVector<QScreen*> screens() const;
    [[nodiscard]] QVector<QScreen*> resolveTargets(const OutputSelector& sel) const;

signals:
    void screensChanged();
    void focusedScreenChanged();

private:
    void checkFocusChange();

    HyprClient* m_hypr = nullptr;
    QVector<QPointer<QScreen>> m_ordered;
    QString m_focusedMonitor;
};

} // namespace lerp::shell
