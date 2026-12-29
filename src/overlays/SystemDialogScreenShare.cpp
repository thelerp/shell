#include "overlays/SystemDialogs.hpp"
#include "overlays/SystemDialogInternal.hpp"

#include "platform/HyprClient.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "ui/ShellWidgets.hpp"

#include <QGuiApplication>
#include <QScreen>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lerp::shell {

namespace {

using namespace lerp::kit;
using namespace dialog_detail;

[[nodiscard]] int refreshRateForMonitor(const QString& monitorName) {
    if (QGuiApplication::instance()) {
        for (QScreen* s : QGuiApplication::screens()) {
            if (s && s->name() == monitorName) {
                const int hz = static_cast<int>(std::lround(s->refreshRate()));
                if (hz > 0) return hz;
            }
        }
    }
    return 60;
}

// Wallpaper preview with top-left monitor badge.
class DisplayPreviewItem final : public QQuickItem {
public:
    DisplayPreviewItem(const QString& monitorName,
                       const QImage& wallpaper,
                       qreal heightPx,
                       const ModalPalette& pal,
                       QQuickItem* parent = nullptr)
        : QQuickItem(parent) {
        setClip(true);
        setImplicitHeight(heightPx);
        setHeight(heightPx);

        m_bg = new FlexItem(FlexDirection::Row, this);
        m_bg->setCustomBackground(pal.previewBg, kPreviewRadius);
        m_bg->setZ(0.0);

        if (!wallpaper.isNull()) {
            m_img = new ImageView(this);
            m_img->setImage(wallpaper);
            m_img->setFit(ImageFit::Cover);
            m_img->setRadius(kPreviewRadius);
            m_img->setZ(1.0);
        }

        m_border = new FlexItem(FlexDirection::Row, this);
        m_border->setBackground(ColorRole::Transparent, kPreviewRadius);
        m_border->setCustomBorder(pal.previewBorder, Tokens::Border::Hairline);
        m_border->setZ(2.0);

        m_tag = new FlexItem(FlexDirection::Row, this);
        m_tag->setFixedHeight(22.0);
        m_tag->setPadding(0.0, 9.0);
        m_tag->setAlign(FlexAlign::Center);
        m_tag->setJustify(FlexJustify::Center);
        m_tag->setCornerCurve(CornerCurve::Circular);
        m_tag->setCustomBackground(pal.tagBg, 11.0);
        m_tag->setZ(3.0);

        auto* tagLbl = makeCustomLabel(monitorName, Tokens::Type::Caption, QFont::DemiBold, pal.tagFg, TextElide::None);
        m_tag->addChild(tagLbl, 0.0);
        m_tag->relayout(true);
        ui::place(m_tag, 10.0, 10.0, m_tag->implicitWidth(), 22.0);
    }

protected:
    void geometryChange(const QRectF& newGeo, const QRectF& oldGeo) override {
        QQuickItem::geometryChange(newGeo, oldGeo);
        if (m_bg) m_bg->setSize(newGeo.size());
        if (m_img) m_img->setSize(newGeo.size());
        if (m_border) m_border->setSize(newGeo.size());
        if (m_tag) {
            m_tag->relayout(true);
            ui::place(m_tag, 10.0, 10.0, std::max<qreal>(36.0, m_tag->implicitWidth()), 22.0);
        }
    }

private:
    FlexItem* m_bg = nullptr;
    ImageView* m_img = nullptr;
    FlexItem* m_border = nullptr;
    FlexItem* m_tag = nullptr;
};

} // namespace

void SystemDialogWindow::openScreenShare(QScreen* screen,
                                         std::function<void(const QString& selection)> onResult,
                                         const QString& requesterApp) {
    m_shareTab = 0;
    m_shareSelectedDisplay.clear();
    m_shareSelectedWindow.clear();
    m_shareWindowQuery.clear();
    m_shareAllowRestore = false;
    m_shareScreen = resolveTargetScreen(screen);
    if (m_ctx.hypr) m_ctx.hypr->scheduleRefresh();

    prepareOpen(screen, DialogKind::ScreenShare, kScreenShareW, kScreenShareH);
    m_onScreenShareResult = std::move(onResult);

    const ModalPalette pal = resolveModalPalette(m_ctx);

    auto* topSection = new FlexItem(FlexDirection::Column);
    topSection->setPadding(0.0, Tokens::Space::Xl);
    topSection->setSpacing(14.0);
    topSection->addChild(makeSpacerBand(6.0), 0.0);

    const QString appLabel = requesterApp.trimmed();
    const QString subtitle = appLabel.isEmpty()
        ? QStringLiteral("Select a display, window, or region to stream.")
        : QStringLiteral("%1 wants to share your screen. Select a display, window, or region.").arg(appLabel);
    topSection->addChild(
        makeBadgeHeader(IconId::Monitor, pal.accent,
                        QStringLiteral("Screen Share"),
                        subtitle,
                        pal),
        0.0);

    topSection->addChild(
        buildSegmentedBar({QStringLiteral("Displays"), QStringLiteral("Windows"), QStringLiteral("Region")},
                          [this](int) { rebuildScreenShareBody(); }),
        0.0);

    m_root->addChild(topSection, 0.0);

    auto* body = new FlexItem(FlexDirection::Column);
    body->setPadding(Tokens::Space::Lg, Tokens::Space::Xl);
    body->setSpacing(10.0);
    m_shareBody = body;
    m_root->addChild(body, 1.0);

    m_root->addChild(makeModalHairline(pal.sep), 0.0);

    auto* restoreCb = buildCheckBox(QStringLiteral("Allow restoring session"),
                                    m_shareAllowRestore,
                                    m_shareCheckRefs,
                                    [this](bool checked) { m_shareAllowRestore = checked; });
    m_root->addChild(
        buildFooter(restoreCb, QStringLiteral("Cancel"), QStringLiteral("Share"), false,
                    [this]() { acceptScreenShare(); }, false),
        0.0);

    rebuildScreenShareBody();
    finishOpen();
}

void SystemDialogWindow::rebuildScreenShareBody() {
    auto* shareBody = m_shareBody.data();
    if (!shareBody) return;
    m_rows.clear();
    m_listScroll = nullptr;
    m_inputField = nullptr;
    shareBody->clearChildren();

    const ModalPalette pal = resolveModalPalette(m_ctx);

    if (m_shareTab == 0) {
        QVector<MonitorState> monitors = m_ctx.hypr ? m_ctx.hypr->monitors() : QVector<MonitorState>{};
        if (monitors.isEmpty() && QGuiApplication::instance()) {
            const QList<QScreen*> screens = QGuiApplication::screens();
            for (qsizetype i = 0; i < screens.size(); ++i) {
                if (!screens[i]) continue;
                MonitorState m;
                m.id = static_cast<int>(i);
                m.name = screens[i]->name();
                const qreal dpr = std::max<qreal>(1.0, screens[i]->devicePixelRatio());
                m.width = static_cast<int>(std::lround(screens[i]->size().width() * dpr));
                m.height = static_cast<int>(std::lround(screens[i]->size().height() * dpr));
                m.scale = dpr;
                m.focused = (i == 0);
                monitors.push_back(m);
            }
        }

        const bool kept = std::any_of(monitors.begin(), monitors.end(), [this](const MonitorState& m) {
            return !m.name.isEmpty() && m.name == m_shareSelectedDisplay;
        });
        // Never preselect a display by default so an accidental Enter while typing
        // in another app cannot share the screen without explicit user selection.
        if (!kept) {
            m_shareSelectedDisplay.clear();
        }

        if (monitors.isEmpty()) {
            shareBody->addChild(makeEmptyPlaceholder(QStringLiteral("No displays available"), pal), 1.0);
        } else {
            const QImage wpThumb = loadWallpaperThumbnail();
            const bool single = (monitors.size() == 1);
            const qreal cardH = 146.0;
            const qreal previewH = single ? 148.0 : 86.0;

            auto buildDisplayCard = [&](const MonitorState& m) -> FlexItem* {
                const QString name = m.name;
                const bool selected = (name == m_shareSelectedDisplay);
                const int hz = refreshRateForMonitor(name);
                const QString meta = QStringLiteral("%1\u00D7%2 \u00B7 %3 Hz")
                                         .arg(m.width)
                                         .arg(m.height)
                                         .arg(hz);

                auto* card = new FlexItem(FlexDirection::Column);
                if (!single) card->setFixedHeight(cardH);
                card->setPadding(12.0, 12.0);
                card->setSpacing(10.0);
                styleSelectableItem(card, selected, true, pal);

                auto* preview = new DisplayPreviewItem(name, wpThumb, previewH, pal);
                card->addChild(preview, single ? 1.0 : 0.0);

                auto* metaRow = new FlexItem(FlexDirection::Row);
                metaRow->setAlign(FlexAlign::Center);
                metaRow->setSpacing(Tokens::Space::Sm);
                metaRow->addChild(makeCustomLabel(name, Tokens::Type::Body, QFont::DemiBold, pal.fg), 1.0);
                auto* metaLbl = makeCustomLabel(meta, Tokens::Type::BodySm, QFont::Normal, pal.fg2, TextElide::None);
                metaLbl->setTextAlign(TextAlign::End);
                metaRow->addChild(metaLbl, 0.0);
                card->addChild(metaRow, 0.0);

                card->setOnClick([this, name]() {
                    m_shareSelectedDisplay = name;
                    updateRowSelection(name);
                    if (auto* btn = m_primaryBtn.data()) btn->setEnabled(!m_shareSelectedDisplay.isEmpty());
                });
                card->setOnDoubleClick([this, name]() {
                    m_shareSelectedDisplay = name;
                    acceptScreenShare();
                });

                m_rows.push_back(SelectableRow{card, name, true});
                return card;
            };

            if (single) {
                shareBody->addChild(buildDisplayCard(monitors.first()), 1.0);
            } else {
                auto* scroll = new ScrollView();
                scroll->setContentPadding(0.0, 0.0);
                scroll->setContentSpacing(10.0);
                m_listScroll = scroll;
                for (qsizetype i = 0; i < monitors.size(); i += 2) {
                    auto* row = new FlexItem(FlexDirection::Row);
                    row->setSpacing(10.0);
                    row->setFixedHeight(cardH);
                    row->addChild(buildDisplayCard(monitors[i]), 1.0);
                    if (i + 1 < monitors.size()) {
                        row->addChild(buildDisplayCard(monitors[i + 1]), 1.0);
                    } else {
                        row->addChild(new Spacer(), 1.0);
                    }
                    scroll->content()->addChild(row, 0.0);
                }
                shareBody->addChild(scroll, 1.0);
            }
        }
        if (auto* btn = m_primaryBtn.data()) btn->setEnabled(!m_shareSelectedDisplay.isEmpty());
    } else if (m_shareTab == 1) {
        auto* search = makeFilterSearchField(
            QStringLiteral("Filter open windows..."),
            [this](const QString& q) {
                m_shareWindowQuery = q;
                populateScreenShareWindows();
            },
            [this]() { acceptScreenShare(); });
        search->setText(m_shareWindowQuery);
        m_inputField = search;
        shareBody->addChild(search, 0.0);

        auto* scroll = new ScrollView();
        scroll->setContentPadding(2.0, 0.0);
        scroll->setContentSpacing(Tokens::Space::Xs);
        m_listScroll = scroll;
        shareBody->addChild(scroll, 1.0);

        populateScreenShareWindows();
    } else {
        auto* card = new FlexItem(FlexDirection::Column);
        card->setPadding(Tokens::Space::Xl, Tokens::Space::Xl);
        card->setSpacing(10.0);
        card->setAlign(FlexAlign::Center);
        card->setJustify(FlexJustify::Center);
        card->setCustomBackground(pal.cardBg, kCardRadius);
        card->setCustomBorder(pal.cardBorder, Tokens::Border::Hairline);

        auto* heading = makeCustomLabel(QStringLiteral("Select a custom region"),
                                        Tokens::Type::Body, QFont::DemiBold, pal.fg, TextElide::None);
        heading->setTextAlign(TextAlign::Center);
        card->addChild(heading, 0.0);

        auto* desc = makeCustomLabel(QStringLiteral("This dialog hides while you drag a rectangle on screen."),
                                     Tokens::Type::BodySm, QFont::Normal, pal.fg2, TextElide::None);
        desc->setTextAlign(TextAlign::Center);
        desc->setWrap(true);
        desc->setMaxLines(2);
        card->addChild(desc, 0.0);

        auto* pickBtn = makePillButton(QStringLiteral("Select Region on Screen\u2026"),
                                       PillRole::Primary, pal, [this]() { startRegionPick(); });
        card->addChild(pickBtn, 0.0);

        shareBody->addChild(card, 1.0);
        if (auto* btn = m_primaryBtn.data()) btn->setEnabled(false);
    }

    if (m_root) m_root->relayout(true);
    if (auto* scroll = m_listScroll.data()) scroll->syncContentGeometry();
}

void SystemDialogWindow::populateScreenShareWindows() {
    auto* scroll = m_listScroll.data();
    if (!scroll) return;
    m_rows.clear();

    const ModalPalette pal = resolveModalPalette(m_ctx);
    const QString needle = m_shareWindowQuery.trimmed().toLower();
    QVector<WindowState> wins;
    if (m_ctx.hypr) {
        for (const WindowState& w : m_ctx.hypr->windows()) {
            if (w.address.isEmpty()) continue;
            if (!needle.isEmpty() && !w.title.toLower().contains(needle)
                && !w.appClass.toLower().contains(needle)) {
                continue;
            }
            wins.push_back(w);
        }
    }
    const bool kept = std::any_of(wins.begin(), wins.end(), [this](const WindowState& w) {
        return w.address == m_shareSelectedWindow;
    });
    // Never auto-preselect a window so pressing Enter in the filter field cannot share accidentally.
    if (!kept) m_shareSelectedWindow.clear();

    auto* content = scroll->content();
    content->clearChildren();
    const int iconPx = rowIconPhysPx(displayDpr());

    if (wins.isEmpty()) {
        content->addChild(makeEmptyPlaceholder(QStringLiteral("No matching windows"), pal), 0.0);
    } else {
        for (const WindowState& w : wins) {
            const QString addr = w.address;
            const QImage img = resolveAppIcon(w.appClass, w.appClass, iconPx, m_ctx.iconCache);
            addListRow(content, kListRowH, makeAppIconItem(img, IconId::Window, kRowIconSz, pal),
                       addr, !w.title.isEmpty() ? w.title : w.appClass, w.appClass, QString(),
                       addr == m_shareSelectedWindow,
                       [this, addr]() { m_shareSelectedWindow = addr; },
                       [this, addr]() {
                           m_shareSelectedWindow = addr;
                           acceptScreenShare();
                       });
        }
    }
    if (auto* btn = m_primaryBtn.data()) btn->setEnabled(!m_shareSelectedWindow.isEmpty());
    scroll->scrollToTop();
    scroll->syncContentGeometry();
}

void SystemDialogWindow::startRegionPick() {
    if (!m_slurpProc) return;
    const QString slurpExe = QStandardPaths::findExecutable(QStringLiteral("slurp"));
    if (slurpExe.isEmpty()) return;

    stopSlurpProcess();
    m_sharePickingRegion = true;
    m_open = false;
    m_transition->stop();
    closeDismissLayer();
    if (isVisible()) hideAndTrim();

    m_slurpProc->run(
        slurpExe,
        {QStringLiteral("-f"), QStringLiteral("%o@%x,%y,%w,%h")},
        [this](int exitCode, const QByteArray& out) {
            const QString geom = QString::fromUtf8(out).trimmed();
            const bool picking = m_sharePickingRegion;
            m_sharePickingRegion = false;
            if (!picking || m_kind != DialogKind::ScreenShare) return;

            if (exitCode == 0 && !geom.isEmpty()) {
                const QString selection = QStringLiteral("region:%1").arg(geom);
                auto cb = std::exchange(m_onScreenShareResult, {});
                closeOverlay();
                if (cb) cb(selection);
            } else {
                reopenAfterRegionPick();
            }
        });
}

void SystemDialogWindow::acceptScreenShare() {
    QString selection;
    if (m_shareTab == 0 && !m_shareSelectedDisplay.isEmpty()) {
        selection = QStringLiteral("screen:%1").arg(m_shareSelectedDisplay);
    } else if (m_shareTab == 1 && !m_shareSelectedWindow.isEmpty()) {
        selection = QStringLiteral("window:%1").arg(m_shareSelectedWindow);
    }
    if (selection.isEmpty()) return;

    auto cb = std::exchange(m_onScreenShareResult, {});
    closeOverlay();
    if (cb) cb(selection);
}

} // namespace lerp::shell
