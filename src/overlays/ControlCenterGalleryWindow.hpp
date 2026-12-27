#pragma once

#include "overlays/ControlCenterLayout.hpp"
#include "ui/ShellWindow.hpp"

#include <QPointF>
#include <QRect>
#include <QSet>
#include <QString>
#include <QVector>

#include <memory>

class QResizeEvent;
class QScreen;

namespace lerp::shell {

// A separate surface keeps the gallery's Kawase blur independent of Control Center tiles.
class ControlCenterGalleryWindow final : public OverlayWindowBase {
    Q_OBJECT

public:
    explicit ControlCenterGalleryWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~ControlCenterGalleryWindow() override;

    void openOn(QScreen* screen, int barHeight, const QVector<ControlSpec>& catalog,
                const QSet<QString>& placedIds);
    void closeGallery();
    void closeImmediately();

    void setCatalogAndPlaced(const QVector<ControlSpec>& catalog, const QSet<QString>& placedIds);

signals:
    void controlAdded(const QString& controlId);
    void dragStarted(const ControlSpec& spec, const QPointF& ccLocalPos);
    void dragMoved(const QPointF& ccLocalPos);
    void dragEnded(const QString& controlId, const QPointF& ccLocalPos);
    void dragCanceled();
    void resetClicked();
    void doneClicked();

protected:
    void onAppearanceChanged() override;
    bool handleEscape() override;
    void onFinishClose() override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct Ui;

    void buildScene();
    void computeCardGeometry();
    void applyLayerConfig();
    void updateInputRegion();
    void rebuildSidebar();
    void rebuildSections();
    void syncTheme();
    void applyOpenT(qreal t);

    void beginTileDrag(const ControlSpec& spec, const QPointF& canvasPos);
    void moveTileDrag(const QPointF& canvasPos);
    void endTileDrag(const QString& controlId, const QPointF& canvasPos);
    void cancelTileDrag();

    [[nodiscard]] QPointF toCcLocal(const QPointF& canvasPos) const noexcept;
    [[nodiscard]] bool isBlurActive() const;

    std::unique_ptr<Ui> m_ui;
    int m_barHeight = 0;
    QRect m_cardRect;

    QVector<ControlSpec> m_catalog;
    QSet<QString> m_placedIds;
    QString m_selectedCategory = QStringLiteral("all");
    QString m_query;
    QString m_draggingId;
};

} // namespace lerp::shell
