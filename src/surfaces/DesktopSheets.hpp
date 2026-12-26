#pragma once

#include "surfaces/DesktopLayout.hpp"
#include "ui/ShellGlass.hpp"
#include "ui/ShellMotion.hpp"

#include <lerp/kit/LerpKit.hpp>

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <functional>
#include <memory>

class QQuickItem;

namespace lerp::shell::desktop {

[[nodiscard]] lerp::kit::IconId mapSymbolToIconId(const QString& symKind) noexcept;

struct SheetItemInfo {
    QString path;
    QString fileName;
    QString displayName;
    QString folderColor;
    QString folderGlyph;
    bool isDir = false;
    bool isApp = false;
    bool isLink = false;
    bool isImage = false;
    QImage iconImage;
};

struct SheetCallbacks {
    std::function<void()> onClose;
    std::function<void(const QString& path)> onOpenPath;
    std::function<void(const QString& path)> onFallbackPreview;
    std::function<void(const QStringList& paths, const QString& colorName)> onSetFolderColor;
    std::function<void(const QStringList& paths, const QString& glyphValue)> onSetFolderGlyph;
    std::function<void(const QString& path)> onLinkFolder;
    std::function<void()> onPickFolder;
    std::function<desktop::PlaceResult(qreal w, qreal h, qreal px, qreal py)> placeNear;
    std::function<qreal(qreal x0, qreal x1)> freeBottom;
    std::function<qreal()> barBottom;
    std::function<QImage(const QString& colorName, const QString& glyphValue, int physPx)> renderFolderPreview;
};

enum class ActiveSheetKind : std::uint8_t {
    None,
    Preview,
    Picture,
    Customize,
    Link,
};

// Pure LerpKit frosted-glass overlay sheet host inside DesktopWindow.
// Implements Preview/Info, Picture Quick Look, Customize Folder, and Add Folder Link sheets.
class DesktopSheetHost final : public QObject {
    Q_OBJECT

public:
    explicit DesktopSheetHost(QQuickItem* parentLayer, SheetCallbacks callbacks, QObject* parent = nullptr);
    ~DesktopSheetHost() override;

    [[nodiscard]] bool isOpen() const noexcept { return m_open; }
    [[nodiscard]] bool isVisible() const noexcept { return m_stage && m_stage->isVisible(); }
    [[nodiscard]] ActiveSheetKind kind() const noexcept { return m_kind; }
    [[nodiscard]] bool needsExclusiveKeyboard() const noexcept { return m_open && m_kind == ActiveSheetKind::Link; }
    [[nodiscard]] bool needsLayerFocus() const noexcept {
        return m_open && (m_kind == ActiveSheetKind::Preview || m_kind == ActiveSheetKind::Picture
                          || m_kind == ActiveSheetKind::Customize);
    }

    void syncAppearance(bool dark, bool glassEnabled, bool reduceTransparency,
                        bool reduceMotion, const OverlayPalette& pal,
                        const QSizeF& surfaceSize);

    void openPreview(const SheetItemInfo& item,
                     const QString& desktopDir,
                     const QVariantMap& statMap,
                     const QString& mimeType,
                     const QSize& imageDims);

    void openPicture(const SheetItemInfo& item, const QImage& fullImage);

    void openCustomize(const QStringList& dirPaths,
                       const QString& displayLabel,
                       const QString& currentColor,
                       const QString& currentGlyph,
                       const QRectF& anchorTileRect);

    void openLink();
    void setLinkPath(const QString& path);
    void setLinkError(const QString& message);
    void handleLinkFinished(bool ok);

    void refreshCustomizeState(const QString& currentColor, const QString& currentGlyph);
    void close(bool immediate = false);
    void handleEscape();
    void handleAccepted();
    void handleScrimClick();

private:
    void beginShow(ActiveSheetKind kind, qreal w, qreal h, const QRectF& anchorRect, bool customizePlacement);
    void rebuildContent();
    void buildPreviewContent();
    void buildPictureContent();
    void buildCustomizeContent();
    void buildLinkContent();
    void applyProgress(qreal t);
    void syncGlass();
    void clearBody();

    QQuickItem* m_parentLayer = nullptr;
    SheetCallbacks m_cb;

    lerp::kit::FlexItem* m_scrim = nullptr;
    QQuickItem* m_stage = nullptr;
    GlassSurface m_glass;
    QQuickItem* m_body = nullptr;

    motion::SmoothScalar m_progress{0.0, 0.0, 20.0, 0.002};
    QTimer* m_animTimer = nullptr;
    QElapsedTimer m_animClock;

    ActiveSheetKind m_kind = ActiveSheetKind::None;
    bool m_open = false;
    bool m_dark = true;
    bool m_glassEnabled = true;
    bool m_reduceTransparency = false;
    bool m_reduceMotion = false;
    OverlayPalette m_pal;
    QSizeF m_surfaceSize{1920.0, 1080.0};
    qreal m_sheetW = 320.0;
    qreal m_sheetH = 200.0;

    // Preview state
    SheetItemInfo m_previewItem;
    QString m_desktopDir;
    QVariantMap m_previewStat;
    QString m_previewMime;
    QSize m_previewImageDims;

    // Picture state
    SheetItemInfo m_pictureItem;
    QImage m_pictureImage;

    // Customize state
    QStringList m_customizePaths;
    QString m_customizeLabel;
    QString m_customizeColor;
    QString m_customizeGlyph;
    bool m_customizeEmojiMode = false;
    bool m_customizeExtraColors = false;
    QString m_customizeHoverLabel;
    QPointer<lerp::kit::Label> m_customizeHoverLbl;

    // Link state
    QString m_linkPath;
    QString m_linkError;
    QPointer<lerp::kit::TextField> m_linkInput;
    QPointer<lerp::kit::Label> m_linkErrorLbl;
};

} // namespace lerp::shell::desktop
