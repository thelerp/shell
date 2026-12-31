#include "overlays/SystemDialogs.hpp"
#include "overlays/SystemDialogInternal.hpp"

#include "platform/HyprClient.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "ui/ShellMotion.hpp"
#include "ui/ShellWidgets.hpp"

#include <lerp/core/UDisks2Bridge.h>
#include <lerp/kit/ShellSurface.hpp>

#include <QEasingCurve>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QScreen>
#include <QSize>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace lerp::shell {

namespace {

using namespace lerp::kit;

constexpr int kOpenAnimMs = 220;
constexpr int kCloseAnimMs = 130;
constexpr qreal kStageMinScale = 0.95;

constexpr qreal kSheetRadius = Tokens::Radius::WindowCompact;
constexpr qreal kBadgeSz = 42.0;
constexpr qreal kBadgeRadius = 11.0;
constexpr qreal kBadgeIconSz = 24.0;
constexpr qreal kSegBarH = Tokens::ControlSize::Md;
constexpr qreal kSearchH = 34.0;
constexpr qreal kCheckBoxSz = 16.0;
constexpr qreal kCheckBoxRadius = 4.5;
constexpr int kWpThumbMaxW = 640;

} // namespace

namespace dialog_detail {

using namespace lerp::kit;

ModalPalette resolveModalPalette(const ShellContext& ctx) {
    const bool dark = policy::isDark(ctx);
    const lerp::kit::Palette base = policy::themePalette(dark, policy::accentColor(ctx));
    const QColor accent = base.accent;
    const QColor fg = base.text;

    ModalPalette p;
    p.dark = dark;
    p.accent = accent;
    p.accentBorder = accent;
    p.accentTint = withAlpha(accent, dark ? 41 : 31);
    p.danger = base.danger;
    p.sheetBg = withAlpha(dark ? base.surface : base.windowBg, dark ? 247 : 248);
    p.sheetRim = withAlpha(fg, dark ? 31 : 26);
    p.fg = fg;
    p.fg2 = withAlpha(fg, dark ? 158 : 143);
    p.fg3 = withAlpha(fg, dark ? 108 : 96);
    p.sep = withAlpha(fg, dark ? 23 : 20);
    p.secondaryFill = withAlpha(fg, dark ? 36 : 20);
    p.cardBg = withAlpha(fg, dark ? 15 : 10);
    p.cardBorder = withAlpha(fg, dark ? 26 : 20);
    p.previewBg = withAlpha(QColor(Qt::black), dark ? 82 : 20);
    p.previewBorder = withAlpha(fg, dark ? 31 : 26);
    p.segTrack = withAlpha(fg, dark ? 26 : 15);
    p.segTrackBorder = withAlpha(fg, 20);
    p.segPill = dark ? base.surfaceHighest : base.controlThumb;
    p.segDivider = withAlpha(fg, dark ? 36 : 31);
    p.segInactiveFg = withAlpha(fg, dark ? 199 : 184);
    p.checkOffBg = withAlpha(fg, dark ? 20 : 16);
    p.checkOffBorder = withAlpha(fg, dark ? 36 : 34);
    p.tagBg = withAlpha(accent, dark ? 66 : 46);
    p.tagFg = dark ? accent.lighter(130) : accent;
    return p;
}

int rowIconPhysPx(qreal dpr) noexcept {
    return std::max(32, static_cast<int>(std::lround(kRowIconSz * dpr)));
}

Label* makeCustomLabel(const QString& text,
                       int fontSize,
                       QFont::Weight weight,
                       const QColor& color,
                       TextElide elide) {
    auto* lbl = new Label();
    lbl->setText(text);
    lbl->setFontSize(fontSize);
    lbl->setFontWeight(weight);
    lbl->setCustomColor(color);
    lbl->setElide(elide);
    return lbl;
}

FlexItem* makeModalHairline(const QColor& color) {
    auto* line = new FlexItem(FlexDirection::Row);
    line->setFixedHeight(Tokens::Border::Hairline);
    line->setCustomBackground(color, 0.0);
    return line;
}

FlexItem* makeSpacerBand(qreal heightPx) {
    auto* spacer = new FlexItem(FlexDirection::Row);
    spacer->setFixedHeight(heightPx);
    return spacer;
}

TextField* makeFilterSearchField(const QString& placeholder,
                                 std::function<void(const QString&)> onTextChanged,
                                 std::function<void()> onAccepted) {
    auto* search = new TextField();
    search->setLeadingIcon(IconId::Search);
    search->setPlaceholder(placeholder);
    search->setControlHeight(kSearchH);
    search->setCornerCurve(CornerCurve::Circular);
    search->setRadius(kSearchH * 0.5);
    search->setOnTextChanged(std::move(onTextChanged));
    search->setOnAccepted(std::move(onAccepted));
    return search;
}

FlexItem* makeHeaderBadge(IconId iconId, const QColor& bgColor) {
    auto* box = new FlexItem(FlexDirection::Row);
    box->setFixedWidth(kBadgeSz);
    box->setFixedHeight(kBadgeSz);
    box->setAlign(FlexAlign::Center);
    box->setJustify(FlexJustify::Center);
    box->setCustomBackground(bgColor, kBadgeRadius);

    auto* ic = new Icon();
    ic->setIcon(iconId);
    ic->setSize(kBadgeIconSz);
    ic->setStrokeWidth(2.0);
    ic->setCustomColor(kWhite);
    box->addChild(ic, 0.0);
    return box;
}

QQuickItem* makeAppIconItem(const QImage& img, IconId fallbackIcon, qreal sizePx, const ModalPalette& pal) {
    if (!img.isNull()) {
        auto* iv = new ImageView();
        iv->setImage(img);
        iv->setFit(ImageFit::Contain);
        iv->setRadius(7.0);
        iv->setFixedSize(sizePx, sizePx);
        return iv;
    }
    auto* box = new FlexItem(FlexDirection::Row);
    box->setFixedWidth(sizePx);
    box->setFixedHeight(sizePx);
    box->setAlign(FlexAlign::Center);
    box->setJustify(FlexJustify::Center);
    box->setCustomBackground(pal.cardBg, 7.0);
    auto* ic = new Icon();
    ic->setIcon(fallbackIcon);
    ic->setSize(std::round(sizePx * 0.56));
    ic->setCustomColor(pal.fg2);
    box->addChild(ic, 0.0);
    return box;
}

FlexItem* makeBadgeHeader(IconId iconId,
                          const QColor& badgeColor,
                          const QString& title,
                          const QString& subtitle,
                          const ModalPalette& pal) {
    auto* row = new FlexItem(FlexDirection::Row);
    row->setSpacing(14.0);
    row->setAlign(FlexAlign::Center);
    row->addChild(makeHeaderBadge(iconId, badgeColor), 0.0);

    auto* col = new FlexItem(FlexDirection::Column);
    col->setSpacing(Tokens::Space::Xxs);
    col->addChild(makeCustomLabel(title, Tokens::Type::Title, QFont::DemiBold, pal.fg), 0.0);
    if (!subtitle.isEmpty()) {
        col->addChild(makeCustomLabel(subtitle, Tokens::Type::BodySm, QFont::Normal, pal.fg2), 0.0);
    }
    row->addChild(col, 1.0);
    return row;
}

FlexItem* makeEmptyPlaceholder(const QString& text, const ModalPalette& pal) {
    auto* box = new FlexItem(FlexDirection::Column);
    box->setPadding(Tokens::Space::Hero, Tokens::Space::Lg);
    box->setAlign(FlexAlign::Center);
    auto* lbl = makeCustomLabel(text, Tokens::Type::BodySm, QFont::Normal, pal.fg2, TextElide::None);
    lbl->setTextAlign(TextAlign::Center);
    box->addChild(lbl, 0.0);
    return box;
}

Button* makePillButton(const QString& text,
                       PillRole role,
                       const ModalPalette& pal,
                       std::function<void()> onClick) {
    auto* btn = new Button();
    btn->setText(text);
    btn->setFontSize(Tokens::Type::Body);
    btn->setFontWeight(role == PillRole::Secondary ? QFont::Medium : QFont::DemiBold);
    btn->setControlHeight(kButtonH);
    btn->setCircular(true);

    switch (role) {
    case PillRole::Secondary:
        btn->setVariant(ButtonVariant::Secondary);
        btn->setCustomColors(pal.secondaryFill, pal.fg);
        break;
    case PillRole::Primary:
        btn->setVariant(ButtonVariant::Primary);
        btn->setCustomColors(pal.accent, kWhite);
        break;
    case PillRole::Destructive:
        btn->setVariant(ButtonVariant::Danger);
        btn->setCustomColors(pal.danger, kWhite);
        break;
    }

    const qreal minW = std::max<qreal>(82.0, btn->implicitWidth() + 14.0);
    btn->setFixedWidth(minW);
    btn->setOnClick(std::move(onClick));
    return btn;
}

FlexItem* makeGhostTextButton(const QString& text,
                              const ModalPalette& pal,
                              std::function<void()> onClick) {
    auto* btn = new FlexItem(FlexDirection::Row);
    btn->setFixedHeight(kButtonH);
    btn->setPadding(0.0, 14.0);
    btn->setAlign(FlexAlign::Center);
    btn->setJustify(FlexJustify::Center);
    btn->setBackground(ColorRole::Transparent, kButtonH * 0.5);
    btn->setCornerCurve(CornerCurve::Circular);
    btn->setHoverRole(ColorRole::HoverOverlay);
    btn->setOnClick(std::move(onClick));

    auto* lbl = makeCustomLabel(text, Tokens::Type::Body, QFont::Medium, pal.fg, TextElide::None);
    btn->addChild(lbl, 0.0);
    return btn;
}

void styleSelectableItem(FlexItem* item, bool selected, bool isCard, const ModalPalette& pal) {
    if (!item) return;
    const qreal r = isCard ? kCardRadius : kRowRadius;
    if (selected) {
        item->setCustomBackground(pal.accentTint, r);
        item->setHoverRole(ColorRole::Transparent);
        item->setCustomBorder(pal.accentBorder, Tokens::Border::Focus);
    } else if (isCard) {
        item->setCustomBackground(pal.cardBg, r);
        item->setHoverRole(ColorRole::HoverOverlay);
        item->setCustomBorder(pal.cardBorder, Tokens::Border::Hairline);
    } else {
        item->setBackground(ColorRole::Transparent, r);
        item->setHoverRole(ColorRole::HoverOverlay);
        item->setCustomBorder(QColor(Qt::transparent), 0.0);
    }
}

} // namespace dialog_detail

using namespace lerp::kit;
using namespace dialog_detail;

SystemDialogWindow::SystemDialogWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, true, parent)
    , m_slurpProc(new CoalescedProcess(this)) {
    m_transition->setOpenTiming(kOpenAnimMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kCloseAnimMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool /*closing*/) {
        applyStageProgress(t);
    };
    // Remain uninitialized and hidden until opened (zero idle windows/swapchains).
}

SystemDialogWindow::~SystemDialogWindow() {
    m_transition->stop();
    stopSlurpProcess();
    if (m_inputField) m_inputField->clear();
    m_onScreenShareResult = {};
    m_onAppChooserResult = {};
    m_onSecretSubmit = {};
    m_onConfirm = {};
    m_onCancel = {};
    closeDismissLayer();
    clearBody();
}

void SystemDialogWindow::onAppearanceChanged() {
    if (m_open) syncSurfaceAndTheme();
}

void SystemDialogWindow::onBeforeClose() {
    closeOverlay();
}

void SystemDialogWindow::onFinishClose() {
    finishClose();
}

void SystemDialogWindow::applyStageProgress(qreal t) {
    if (!m_stage) return;
    const qreal c = motion::clamp01(t);
    m_stage->setOpacity(c);
    m_stage->setScale(motion::lerpVal(kStageMinScale, 1.0, c));
    update();
}

void SystemDialogWindow::ensureInitialized() {
    if (m_initialized) return;
    m_initialized = true;

    m_stage = new QQuickItem(contentItem());
    m_stage->setTransformOrigin(QQuickItem::Center);

    m_sheetBg = new FlexItem(FlexDirection::Column, m_stage);
    m_sheetBg->setZ(0.0);

    m_root = new FlexItem(FlexDirection::Column, m_stage);
    m_root->setZ(1.0);
    m_root->setClip(true);

    bindAppearanceSignals();

    if (m_ctx.hypr) {
        connect(m_ctx.hypr, &HyprClient::windowsChanged, this, [this]() {
            if (!isOpen()) return;
            if (m_kind == DialogKind::ForceQuit) {
                populateForceQuitList();
            } else if (m_kind == DialogKind::ScreenShare && m_shareTab == 1) {
                populateScreenShareWindows();
            }
        });
        connect(m_ctx.hypr, &HyprClient::monitorsChanged, this, [this]() {
            if (isOpen() && m_kind == DialogKind::ScreenShare && m_shareTab == 0) {
                rebuildScreenShareBody();
            }
        });
    }

    if (m_ctx.udisks) {
        connect(m_ctx.udisks, &UDisks2Bridge::operationFinished,
                this, &SystemDialogWindow::onUnlockFinished);
        connect(m_ctx.udisks, &UDisks2Bridge::unlocked, this,
                [this](const QString& objectPath, const QString&) {
                    if (m_kind == DialogKind::VolumeUnlock && objectPath == m_unlockObjectPath) {
                        m_secretBusy = false;
                        closeOverlay();
                    }
                });
    }
}

void SystemDialogWindow::applyDialogLayerConfig(QScreen* screen, const QSize& sz) {
    LayerSurfaceConfig cfg;
    cfg.layer = LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-dialog");
    cfg.screenName = screen ? screen->name() : QString();
    cfg.anchorTop = false;
    cfg.anchorBottom = false;
    cfg.anchorLeft = false;
    cfg.anchorRight = false;
    cfg.exclusiveZone = 0;
    cfg.keyboard = LayerSurfaceConfig::KeyboardMode::Exclusive;
    cfg.explicitSize = sz;
    setLayerConfig(cfg);
}

QImage SystemDialogWindow::loadWallpaperThumbnail() {
    const QString wpPath = policy::resolveCurrentWallpaperPath(m_ctx);
    if (wpPath.isEmpty()) {
        m_cachedWpPath.clear();
        m_cachedWpThumb = {};
        return {};
    }
    if (wpPath == m_cachedWpPath && !m_cachedWpThumb.isNull()) {
        return m_cachedWpThumb;
    }

    QImage thumb;
    if (!ThumbnailPool::instance().tryGet(wpPath, kWpThumbMaxW, thumb) || thumb.isNull()) {
        thumb = loadScaledImage(wpPath, kWpThumbMaxW);
    }
    m_cachedWpPath = wpPath;
    m_cachedWpThumb = thumb;
    return thumb;
}

void SystemDialogWindow::stopSlurpProcess() {
    m_sharePickingRegion = false;
    if (m_slurpProc) {
        m_slurpProc->cancel();
    }
}

void SystemDialogWindow::clearBody() {
    m_rows.clear();
    m_segRefs.clear();
    m_segDividers.clear();
    m_segTrack = nullptr;
    m_listScroll = nullptr;
    m_shareBody = nullptr;
    m_primaryBtn = nullptr;
    m_secondaryBtn = nullptr;
    m_chooserCheckRefs = {};
    m_shareCheckRefs = {};
    m_confirmCheckRefs = {};
    if (m_inputField) m_inputField->clear();
    m_inputField = nullptr;
    m_errorLabel = nullptr;
    if (m_root) m_root->clearChildren();
}

void SystemDialogWindow::syncSurfaceAndTheme() {
    if (!m_initialized) return;
    const ModalPalette pal = resolveModalPalette(m_ctx);
    const QSizeF bounds(static_cast<qreal>(width()), static_cast<qreal>(height()));

    ui::place(m_stage, 0.0, 0.0, bounds.width(), bounds.height());

    if (m_sheetBg) {
        ui::place(m_sheetBg, 0.0, 0.0, bounds.width(), bounds.height());
        m_sheetBg->setCustomBackground(pal.sheetBg, kSheetRadius);
        m_sheetBg->setCustomBorder(pal.sheetRim, Tokens::Border::Hairline);
    }
    if (m_root) {
        ui::place(m_root, 0.0, 0.0, bounds.width(), bounds.height());
        m_root->relayout(true);
    }

    if (m_kind == DialogKind::ForceQuit) {
        const QString key = m_fqSelectedPid > 1 ? QString::number(m_fqSelectedPid) : m_fqSelectedAddress;
        updateRowSelection(key);
    } else if (m_kind == DialogKind::AppChooser) {
        updateRowSelection(m_chooserSelectedId);
        updateCheckBoxVisuals(m_chooserCheckRefs, m_chooserRememberDefault);
    } else if (m_kind == DialogKind::ScreenShare) {
        updateSegmentedVisuals();
        updateRowSelection(m_shareTab == 0 ? m_shareSelectedDisplay : m_shareSelectedWindow);
        updateCheckBoxVisuals(m_shareCheckRefs, m_shareAllowRestore);
    }
}

void SystemDialogWindow::updateRowSelection(const QString& activeKey) {
    const ModalPalette pal = resolveModalPalette(m_ctx);
    for (const SelectableRow& r : m_rows) {
        if (auto* item = r.item.data()) {
            const bool selected = !activeKey.isEmpty() && r.key == activeKey;
            styleSelectableItem(item, selected, r.isCard, pal);
        }
    }
}

void SystemDialogWindow::updateSegmentedVisuals() {
    const ModalPalette pal = resolveModalPalette(m_ctx);
    if (auto* track = m_segTrack.data()) {
        track->setCustomBackground(pal.segTrack, kSegBarH * 0.5);
        track->setCustomBorder(pal.segTrackBorder, Tokens::Border::Hairline);
    }
    const qreal pillRadius = (kSegBarH - 6.0) * 0.5;
    for (std::size_t i = 0; i < m_segRefs.size(); ++i) {
        const bool active = static_cast<int>(i) == m_shareTab;
        if (auto* pill = m_segRefs[i].pill.data()) {
            if (active) {
                pill->setCustomBackground(pal.segPill, pillRadius);
            } else {
                pill->setBackground(ColorRole::Transparent, pillRadius);
            }
        }
        if (auto* lbl = m_segRefs[i].label.data()) {
            lbl->setCustomColor(active ? pal.fg : pal.segInactiveFg);
            lbl->setFontWeight(active ? QFont::DemiBold : QFont::Normal);
        }
    }
    for (std::size_t d = 0; d < m_segDividers.size(); ++d) {
        if (auto* div = m_segDividers[d].data()) {
            const int idx = static_cast<int>(d);
            const bool showDiv = (m_shareTab != idx && m_shareTab != idx + 1);
            div->setCustomBackground(showDiv ? pal.segDivider : QColor(Qt::transparent), 0.0);
        }
    }
}

void SystemDialogWindow::updateCheckBoxVisuals(const CheckBoxRefs& cb, bool checked) const {
    const ModalPalette pal = resolveModalPalette(m_ctx);
    if (auto* box = cb.box.data()) {
        if (checked) {
            box->setCustomBackground(pal.accent, kCheckBoxRadius);
            box->setCustomBorder(QColor(Qt::transparent), 0.0);
        } else {
            box->setCustomBackground(pal.checkOffBg, kCheckBoxRadius);
            box->setCustomBorder(pal.checkOffBorder, Tokens::Border::Hairline);
        }
    }
    if (auto* checkIcon = cb.checkIcon.data()) {
        checkIcon->setVisible(checked);
        checkIcon->setCustomColor(kWhite);
    }
    if (auto* lbl = cb.label.data()) {
        lbl->setCustomColor(pal.fg);
    }
}

FlexItem* SystemDialogWindow::buildCheckBox(const QString& text,
                                            bool initialChecked,
                                            CheckBoxRefs& outRefs,
                                            std::function<void(bool)> onToggled) {
    const ModalPalette pal = resolveModalPalette(m_ctx);
    auto* row = new FlexItem(FlexDirection::Row);
    row->setSpacing(Tokens::Space::Sm);
    row->setAlign(FlexAlign::Center);
    row->setFixedHeight(26.0);

    auto* box = new FlexItem(FlexDirection::Row);
    box->setFixedWidth(kCheckBoxSz);
    box->setFixedHeight(kCheckBoxSz);
    box->setAlign(FlexAlign::Center);
    box->setJustify(FlexJustify::Center);

    auto* check = new Icon();
    check->setIcon(IconId::Check);
    check->setSize(11.0);
    check->setStrokeWidth(2.6);
    check->setCustomColor(kWhite);
    box->addChild(check, 0.0);

    auto* lbl = makeCustomLabel(text, Tokens::Type::BodySm, QFont::Normal, pal.fg, TextElide::None);

    row->addChild(box, 0.0);
    row->addChild(lbl, 0.0);

    outRefs.box = box;
    outRefs.checkIcon = check;
    outRefs.label = lbl;
    updateCheckBoxVisuals(outRefs, initialChecked);

    auto state = std::make_shared<bool>(initialChecked);
    row->setOnClick([this, state, cbRefs = outRefs, fn = std::move(onToggled)]() {
        *state = !(*state);
        updateCheckBoxVisuals(cbRefs, *state);
        if (fn) fn(*state);
    });
    return row;
}

FlexItem* SystemDialogWindow::buildSegmentedBar(const QVector<QString>& labels,
                                                std::function<void(int)> onPicked) {
    m_segRefs.clear();
    m_segDividers.clear();

    auto* track = new FlexItem(FlexDirection::Row);
    track->setFixedHeight(kSegBarH);
    track->setPadding(3.0, 3.0);
    track->setSpacing(0.0);
    track->setAlign(FlexAlign::Center);
    track->setCornerCurve(CornerCurve::Circular);
    m_segTrack = track;

    auto sharedOnPicked = std::make_shared<std::function<void(int)>>(std::move(onPicked));
    const qreal pillH = kSegBarH - 6.0;
    for (qsizetype i = 0; i < labels.size(); ++i) {
        if (i > 0) {
            auto* div = new FlexItem(FlexDirection::Column);
            div->setFixedWidth(1.0);
            div->setFixedHeight(14.0);
            track->addChild(div, 0.0);
            m_segDividers.push_back(div);
        }

        auto* seg = new FlexItem(FlexDirection::Row);
        seg->setFixedHeight(pillH);
        seg->setAlign(FlexAlign::Center);
        seg->setJustify(FlexJustify::Center);
        seg->setCornerCurve(CornerCurve::Circular);

        auto* lbl = makeCustomLabel(labels[i], Tokens::Type::BodySm, QFont::Normal, kWhite, TextElide::None);
        lbl->setTextAlign(TextAlign::Center);
        seg->addChild(lbl, 0.0);

        const int idx = static_cast<int>(i);
        seg->setOnClick([this, idx, sharedOnPicked]() {
            if (m_shareTab == idx) return;
            m_shareTab = idx;
            updateSegmentedVisuals();
            if (*sharedOnPicked) (*sharedOnPicked)(idx);
        });

        track->addChild(seg, 1.0);
        m_segRefs.push_back(SegmentRefs{seg, lbl});
    }

    updateSegmentedVisuals();
    return track;
}

FlexItem* SystemDialogWindow::buildFooter(QQuickItem* leftItem,
                                          const QString& cancelLabel,
                                          const QString& actionLabel,
                                          bool destructive,
                                          std::function<void()> onAction,
                                          bool actionEnabled) {
    const ModalPalette pal = resolveModalPalette(m_ctx);
    auto* footer = new FlexItem(FlexDirection::Row);
    footer->setFixedHeight(kFooterH);
    footer->setPadding(0.0, Tokens::Space::Xl);
    footer->setSpacing(10.0);
    footer->setAlign(FlexAlign::Center);

    if (leftItem) footer->addChild(leftItem, 0.0);
    footer->addChild(new Spacer(), 1.0);

    auto* cancelBtn = makePillButton(cancelLabel, PillRole::Secondary, pal, [this]() { closeOverlay(); });
    m_secondaryBtn = cancelBtn;
    footer->addChild(cancelBtn, 0.0);

    auto* actionBtn = makePillButton(actionLabel,
                                     destructive ? PillRole::Destructive : PillRole::Primary,
                                     pal,
                                     std::move(onAction));
    actionBtn->setEnabled(actionEnabled);
    m_primaryBtn = actionBtn;
    footer->addChild(actionBtn, 0.0);

    return footer;
}

void SystemDialogWindow::addListRow(FlexItem* container,
                                    qreal heightPx,
                                    QQuickItem* leadingItem,
                                    const QString& key,
                                    const QString& title,
                                    const QString& subtitle,
                                    const QString& trailingText,
                                    bool selected,
                                    std::function<void()> onSelect,
                                    std::function<void()> onActivate) {
    if (!container) return;
    const ModalPalette pal = resolveModalPalette(m_ctx);

    auto* row = new FlexItem(FlexDirection::Row);
    row->setFixedHeight(heightPx);
    row->setPadding(Tokens::Space::Xs, Tokens::Space::Md);
    row->setSpacing(Tokens::Space::Md);
    row->setAlign(FlexAlign::Center);
    styleSelectableItem(row, selected, false, pal);

    if (leadingItem) row->addChild(leadingItem, 0.0);

    auto* col = new FlexItem(FlexDirection::Column);
    col->setSpacing(Tokens::Space::Xxs);
    col->addChild(makeCustomLabel(title, Tokens::Type::Body, QFont::Medium, pal.fg), 0.0);
    if (!subtitle.isEmpty()) {
        col->addChild(makeCustomLabel(subtitle, Tokens::Type::Label, QFont::Normal, pal.fg2), 0.0);
    }
    row->addChild(col, 1.0);

    if (!trailingText.isEmpty()) {
        auto* meta = makeCustomLabel(trailingText, Tokens::Type::BodySm, QFont::Normal, pal.fg2, TextElide::None);
        meta->setTextAlign(TextAlign::End);
        row->addChild(meta, 0.0);
    }

    row->setOnClick([this, key, cb = std::move(onSelect)]() {
        if (cb) cb();
        updateRowSelection(key);
        if (auto* btn = m_primaryBtn.data()) btn->setEnabled(!key.isEmpty());
    });
    if (onActivate) row->setOnDoubleClick(std::move(onActivate));

    m_rows.push_back(SelectableRow{row, key, false});
    container->addChild(row, 0.0);
}

void SystemDialogWindow::prepareOpen(QScreen* screen, DialogKind kind, int widthPx, int heightPx) {
    ensureInitialized();
    m_transition->stop();
    stopSlurpProcess();
    if (auto pendingShare = std::exchange(m_onScreenShareResult, {}); pendingShare) {
        pendingShare(QString());
    }
    if (auto pendingChooser = std::exchange(m_onAppChooserResult, {}); pendingChooser) {
        pendingChooser(false, QString(), false);
    }
    if (auto pendingCancel = std::exchange(m_onCancel, {}); pendingCancel) {
        pendingCancel();
    }
    m_onSecretSubmit = {};
    m_onConfirm = {};
    m_secretBusy = false;
    clearBody();
    m_kind = kind;

    QScreen* target = resolveTargetScreen(screen);
    m_screen = target;
    if (target) setScreen(target);
    const QSize sz(widthPx, heightPx);
    setMinimumSize(sz);
    setMaximumSize(sz);
    resize(sz);

    openDismissLayer(target, QStringLiteral("lerp-bar-dismiss"));
    applyDialogLayerConfig(target, sz);
}

void SystemDialogWindow::finishOpen() {
    m_open = true;
    syncSurfaceAndTheme();
    m_transition->open(isReduceMotion(), true);
    show();
    requestActivate();
}

void SystemDialogWindow::closeOverlay() {
    if (!m_open && m_kind == DialogKind::None && !isVisible() && !m_sharePickingRegion) return;
    m_open = false;
    stopSlurpProcess();
    if (m_inputField) m_inputField->clear();

    auto pendingShare = std::exchange(m_onScreenShareResult, {});
    auto pendingChooser = std::exchange(m_onAppChooserResult, {});
    auto pendingCancel = std::exchange(m_onCancel, {});
    m_onSecretSubmit = {};
    m_onConfirm = {};
    m_secretBusy = false;
    m_kind = DialogKind::None;
    closeDismissLayer();

    if (pendingShare) pendingShare(QString());
    if (pendingChooser) pendingChooser(false, QString(), false);
    if (pendingCancel) pendingCancel();

    if (!isVisible()) {
        finishClose();
        return;
    }
    m_transition->close(isReduceMotion());
}

void SystemDialogWindow::finishClose() {
    m_cachedWpPath.clear();
    m_cachedWpThumb = {};
    clearBody();
    closeDismissLayer();
    if (isVisible()) {
        hideAndTrim();
    }
    emit closed();
}

void SystemDialogWindow::reopenAfterRegionPick() {
    QScreen* target = resolveTargetScreen(m_shareScreen.data());
    m_screen = target;
    if (target) setScreen(target);
    openDismissLayer(target, QStringLiteral("lerp-bar-dismiss"));
    applyDialogLayerConfig(target, size());
    m_open = true;
    syncSurfaceAndTheme();
    m_transition->open(isReduceMotion(), false);
    show();
    requestActivate();
}

void SystemDialogWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev) return;
    if (ev->key() == Qt::Key_Escape) {
        ev->accept();
        closeOverlay();
        return;
    }
    auto* input = m_inputField.data();
    if ((ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter)
        && !(input && input->isFocused())) {
        if (m_kind == DialogKind::Confirm && m_confirmAllowEnter) {
            ev->accept();
            m_onCancel = {};
            auto cb = std::exchange(m_onConfirm, {});
            closeOverlay();
            if (cb) cb();
            return;
        }
        if (m_kind == DialogKind::AppChooser && !m_chooserSelectedId.isEmpty()) {
            ev->accept();
            openSelectedApp();
            return;
        }
        if (m_kind == DialogKind::ScreenShare &&
            ((m_shareTab == 0 && !m_shareSelectedDisplay.isEmpty()) ||
             (m_shareTab == 1 && !m_shareSelectedWindow.isEmpty()))) {
            ev->accept();
            acceptScreenShare();
            return;
        }
    }
    // Type-to-filter in AppChooser / ScreenShare Windows tab without requiring initial focus ring.
    if (input && !input->isFocused()
        && (m_kind == DialogKind::AppChooser || (m_kind == DialogKind::ScreenShare && m_shareTab == 1))
        && ev->modifiers().testFlag(Qt::ControlModifier) == false
        && ev->modifiers().testFlag(Qt::AltModifier) == false
        && !ev->text().isEmpty() && ev->text().at(0).isPrint()) {
        input->focusInput();
        const QString next = input->text() + ev->text();
        input->setText(next);
        input->setCursorPosition(static_cast<int>(next.size()));
        ev->accept();
        return;
    }
    OverlayWindowBase::keyPressEvent(ev);
}

void SystemDialogWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    syncSurfaceAndTheme();
}

} // namespace lerp::shell
